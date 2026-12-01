#include "composition_cases.hpp"
#include "read_ring.hpp"

#include <exception>
#include <optional>

using namespace comparison;
namespace ex = stdexec;
using Context = reads::Context<reads::Ring>;

namespace {

// Defer the "started" observation until start, including inside when_all.
auto part(Context& ctx, Work& work, int branch, std::size_t first_count) {
    return ex::just() | ex::let_value([&, branch, first_count]() noexcept {
        work.started(branch);
        return reads::Read{ctx, work.fd[branch], reads::Buffer::borrowed(work.bytes[branch]),
                           work.offset(branch, first_count)};
    }) | ex::then([&, branch](std::size_t count) noexcept {
        work.received(branch, count);
        return count;
    });
}

auto dependent(Context& ctx, Work& work) {
    return part(ctx, work, 0, 0) | ex::let_value([&](std::size_t first) noexcept {
        return part(ctx, work, 1, first);
    });
}

ex::task<std::size_t> sequential(Context& ctx, Work& work) {
    const auto first = co_await part(ctx, work, 0, 0);
    co_return co_await part(ctx, work, 1, first);
}

auto paired(Context& left, Context& right, Work& work) {
    return ex::when_all(part(left, work, 0, 0), part(right, work, 1, work.bytes[0].size()));
}

struct Result {
    ex::inplace_stop_source stop;
    Outcome outcome = Outcome::pending;
    Work& work;

    void finish(Outcome value) {
        check(std::this_thread::get_id() == work.owner && outcome == Outcome::pending);
        outcome = value;
    }
};

struct Receiver {
    using receiver_concept = ex::receiver_t;
    Result& result;
    auto get_env() const noexcept {
        return ex::env{ex::prop{ex::get_stop_token, result.stop.get_token()},
                       ex::prop{ex::get_start_scheduler, ex::inline_scheduler{}}};
    }
    void set_value(std::size_t count) && noexcept {
        check(result.work.values[1] && result.work.counts[1] == count);
        result.finish(Outcome::value);
    }
    void set_value(std::size_t first, std::size_t second) && noexcept {
        check(result.work.counts[0] == first && result.work.counts[1] == second);
        result.finish(Outcome::value);
    }
    void set_error(std::error_code err) && noexcept {
        check(err == std::errc::bad_file_descriptor);
        result.finish(Outcome::error);
    }
    void set_error(std::exception_ptr ptr) && noexcept {
        try { std::rethrow_exception(ptr); }
        catch (const std::system_error& error) { std::move(*this).set_error(error.code()); }
    }
    void set_stopped() && noexcept { result.finish(Outcome::stopped); }
};

template<class Sender>
void drive(Sender sender, Context& left, Context* right, Work& work) {
    Result result{{}, Outcome::pending, work};
    auto op = ex::connect(std::move(sender), Receiver{result});
    ex::start(op);
    if (right) check(left.busy() && right->busy());
    while (left.busy() || (right && right->busy())) {
        work.intervene([&] { result.stop.request_stop(); });
        check(!left.step());
        if (right) check(!right->step());
    }
    work.verify(result.outcome);
}

void run(Case scenario, bool pair, bool use_task) {
    Work work(scenario, pair);
    Context left;
    std::optional<Context> right;
    if (pair) right.emplace();
    const auto before = allocation_calls();
    if (pair) drive(paired(left, *right, work), left, &*right, work);
    else if (use_task) drive(sequential(left, work), left, nullptr, work);
    else drive(dependent(left, work), left, nullptr, work);
    if (scenario == Case::file)
        std::printf("%s: %zu scalar new calls\n", pair ? "when_all" : use_task ? "co_await" : "let_value",
                    allocation_calls() - before);
}

} // namespace

int main() {
    try {
        for (auto scenario : dependent_cases) {
            run(scenario, false, false);
            run(scenario, false, true);
        }
        for (auto scenario : pair_cases) run(scenario, true, false);
    } catch (const std::system_error& error) {
        if (error.code().value() == EPERM || error.code().value() == EACCES ||
            error.code().value() == ENOSYS || error.code().value() == ENOTSUP) {
            std::fprintf(stderr, "%s\n", error.what());
            return 77;
        }
        throw;
    }
}
