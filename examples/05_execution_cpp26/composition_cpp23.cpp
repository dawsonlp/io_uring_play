#include "composition_cases.hpp"

#include <io_uring_async_cpp23/runtime/awaitable.hpp>
#include <io_uring_async_cpp23/runtime/executor.hpp>
#include <liburing.h>

#include <cstring>

using namespace comparison;
using namespace io_uring_async_cpp23;

namespace {

ReadAwaitable part(IoUringExecutor& ctx, Work& work, int branch, std::size_t first_count) {
    work.started(branch);
    return ReadAwaitable(ctx, work.fd[branch], std::as_writable_bytes(std::span{work.bytes[branch]}),
                         work.offset(branch, first_count));
}

Outcome failure(const Error& error) {
    if (error.code() == Error::Code::Cancelled) return Outcome::stopped;
    check(error.code() == Error::Code::IoError && error.message() == std::strerror(EBADF));
    return Outcome::error;
}

Task<void> dependent(IoUringExecutor& ctx, Work& work, Outcome& result) {
    auto first = co_await part(ctx, work, 0, 0);
    if (!first) { result = failure(first.error()); co_return; }
    work.received(0, *first);
    auto second = co_await part(ctx, work, 1, *first);
    if (!second) { result = failure(second.error()); co_return; }
    work.received(1, *second);
    result = Outcome::value;
}

Task<void> child(IoUringExecutor& ctx, Work& work, int branch, Outcome& result) {
    auto count = co_await part(ctx, work, branch, work.bytes[0].size());
    if (!count) {
        result = failure(count.error());
        if (result == Outcome::error) ctx.request_stop();
        co_return;
    }
    work.received(branch, *count);
    result = Outcome::value;
}

void run(Case scenario, bool pair) {
    Work work(scenario, pair);
    auto executor = IoUringExecutor::create(8);
    check(executor.has_value());
    auto& ctx = **executor;
    Outcome left = Outcome::pending, right = Outcome::pending;
    const auto before = allocation_calls();
    if (pair) {
        ctx.spawn(child(ctx, work, 0, left));
        ctx.spawn(child(ctx, work, 1, right));
    } else {
        ctx.spawn(dependent(ctx, work, left));
    }
    // This nonblocking driver lets the owner inject stop or data at an
    // observed suspension point. A fresh executor scopes stop to the group.
    auto progress = ctx.run_once();
    check(progress.has_value());
    if (pair) check(work.starts[0] == 1 && work.starts[1] == 1);
    if (scenario == Case::reverse || scenario == Case::partial_stop || (scenario == Case::stop_first && pair))
        check(left == Outcome::pending && right == Outcome::pending);
    while (*progress) {
        work.intervene([&] { ctx.request_stop(); });
        progress = ctx.run_once();
        check(progress.has_value());
    }
    check(left != Outcome::pending);
    Outcome result = left;
    if (pair) {
        check(right != Outcome::pending);
        if (scenario == Case::sibling_error) check(left == Outcome::stopped && right == Outcome::error);
        if (scenario == Case::partial_stop) check(left == Outcome::stopped && right == Outcome::value);
        if (scenario == Case::stop_first) check(left == Outcome::stopped && right == Outcome::stopped);
        if (left == Outcome::error || right == Outcome::error) result = Outcome::error;
        else if (left == Outcome::stopped || right == Outcome::stopped) result = Outcome::stopped;
    }
    work.verify(result);
    if (scenario == Case::file)
        std::printf("%s: %zu scalar new calls\n", pair ? "two roots" : "dependent task",
                    allocation_calls() - before);
}

} // namespace

int main() {
    io_uring probe{};
    const int rc = io_uring_queue_init(2, &probe, 0);
    if (rc == -EPERM || rc == -EACCES || rc == -ENOSYS || rc == -ENOTSUP) {
        std::fprintf(stderr, "io_uring_queue_init: %s\n", std::strerror(-rc));
        return 77;
    }
    check(rc == 0);
    io_uring_queue_exit(&probe);
    for (auto scenario : dependent_cases) run(scenario, false);
    for (auto scenario : pair_cases) run(scenario, true);
}
