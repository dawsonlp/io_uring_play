#include "batched_ring.hpp"

#include <chrono>
#include <coroutine>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <source_location>
#include <string_view>
#include <thread>

// Fault injection for this test binary only. The real liburing submit publishes
// the SQ tail, then enter fails with EBADF, leaving the SQE unconsumed.
static bool fail_next_enter = false;
static bool split_then_fail = false;
extern "C" int __real_io_uring_submit(io_uring*) noexcept;
extern "C" int __wrap_io_uring_submit(io_uring* ring) noexcept {
    if (std::exchange(split_then_fail, false)) {
        // liburing publishes both entries. Consume exactly one on this
        // non-SQPOLL ring, then fail the retry of the still-published suffix.
        if (io_uring_sq_ready(ring) != 2) std::abort();
        const int fd = std::exchange(ring->enter_ring_fd, -1);
        const int error = __real_io_uring_submit(ring);
        ring->enter_ring_fd = fd;
        if (error != -EBADF) std::abort();
        const int consumed = io_uring_enter(fd, 1, 0, 0, nullptr);
        if (consumed != 1 || io_uring_sq_ready(ring) != 1) std::abort();
        fail_next_enter = true;
        return consumed;
    }
    if (!std::exchange(fail_next_enter, false)) return __real_io_uring_submit(ring);
    const int fd = std::exchange(ring->enter_ring_fd, -1);
    const int result = __real_io_uring_submit(ring);
    ring->enter_ring_fd = fd;
    return result;
}

namespace {
namespace ex = stdexec;
using namespace reads;

void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::fprintf(stderr, "%s:%u: check failed in %s\n",
                     where.file_name(), where.line(), where.function_name());
        std::abort();
    }
}

struct Script {
    int fd = -1;
    int reads = 0;
    int cancels = 0;
    int read_error = 0;
    int cancel_error = 0;
    int wait_error = 0;
    std::deque<Completion> events;

    int submit(std::size_t, Kind, int descriptor, std::span<char>, off_t) {
        ++reads;
        fd = descriptor;
        return std::exchange(read_error, 0);
    }
    int cancel(std::size_t) { ++cancels; return std::exchange(cancel_error, 0); }
    int wait(Completion& out) {
        if (wait_error) return std::exchange(wait_error, 0);
        check(!events.empty());
        out = events.front();
        events.pop_front();
        return 0;
    }
};

enum class Outcome { pending, value, error, stopped };

struct Record {
    ex::inplace_stop_source stop;
    Outcome outcome = Outcome::pending;
    int result = 0;
    std::function<void()> on_finish;
    std::thread::id owner = std::this_thread::get_id();

    void finish(Outcome kind, int value = 0) {
        check(std::this_thread::get_id() == owner && outcome == Outcome::pending);
        outcome = kind;
        result = value;
        if (on_finish) on_finish();
    }
};

struct Receiver {
    using receiver_concept = ex::receiver_t;
    Record& record;
    auto get_env() const noexcept { return ex::prop{ex::get_stop_token, record.stop.get_token()}; }
    void set_stopped() && noexcept { record.finish(Outcome::stopped); }
    void set_value(std::size_t n) && noexcept { record.finish(Outcome::value, static_cast<int>(n)); }
    void set_error(std::error_code ec) && noexcept { record.finish(Outcome::error, ec.value()); }
};

template<class Backend, std::size_t N>
auto connect_read(Context<Backend, N>& ctx, int fd, Buffer buffer, Record& record) {
    return ex::connect(Io{ctx, fd, std::move(buffer), -1}, Receiver{record});
}

struct Pipe {
    int ends[2];
    Pipe() { check(::pipe(ends) == 0); }
    Pipe(const Pipe&) = delete;
    ~Pipe() { ::close(ends[0]); ::close(ends[1]); }
};

using Bytes = std::array<char, 8>;

void cancel_race(bool target_first, int target_result, int cancel_result) {
    Script script;
    Context<Script&> ctx(script);
    Pipe pipe;
    Record record;
    auto storage = std::make_shared<Bytes>();
    std::weak_ptr<Bytes> observed = storage;
    auto read = Read{ctx, pipe.ends[0], Buffer::owned(std::move(storage)), -1};
    using Operation = decltype(ex::connect(std::move(read), Receiver{record}));
    std::unique_ptr<Operation> op(new Operation(ex::connect(std::move(read), Receiver{record})));
    record.on_finish = [&] {
        op.reset();
        check(!observed.expired() && ::fcntl(script.fd, F_GETFD) >= 0);
    };
    ex::start(*op);
    record.stop.request_stop();
    const Completion target{Id::target, target_result}, cancel{Id::cancel, cancel_result};
    script.events = target_first ? std::deque{target, cancel} : std::deque{cancel, target};
    check(!ctx.step() && ctx.busy());
    check(script.cancels == 1);
    const bool delivered_first = target_first && target_result != -ECANCELED;
    check((record.outcome != Outcome::pending) == delivered_first);
    check(observed.expired() == delivered_first);
    check((::fcntl(script.fd, F_GETFD) < 0) == delivered_first);

    Record contender;
    Bytes bytes{};
    auto blocked = connect_read(ctx, pipe.ends[0], Buffer::borrowed(bytes), contender);
    ex::start(blocked);
    check(contender.outcome == Outcome::error && contender.result == EBUSY && script.reads == 1);
    check(!ctx.run() && !ctx.busy() && script.events.empty() && script.cancels == 1);
    if (target_result >= 0)
        check(record.outcome == Outcome::value && record.result == target_result);
    else if (target_result == -ECANCELED && cancel_result == 0)
        check(record.outcome == Outcome::stopped);
    else
        check(record.outcome == Outcome::error && record.result == -target_result);
    check(observed.expired() && !op && ::fcntl(script.fd, F_GETFD) < 0);

    Record next;
    auto reused = connect_read(ctx, pipe.ends[0], Buffer::borrowed(bytes), next);
    ex::start(reused);
    script.events.push_back({Id::target, 0});
    check(!ctx.run() && next.outcome == Outcome::value && next.result == 0);
}

void failures() {
    Script script;
    Context<Script&> ctx(script);
    Pipe pipe;
    Bytes bytes{};
    Record stopped;
    stopped.stop.request_stop();
    auto first = connect_read(ctx, pipe.ends[0], Buffer::borrowed(bytes), stopped);
    ex::start(first);
    check(stopped.outcome == Outcome::stopped && script.reads == 0);

    for (int error : {ENOBUFS, EIO}) {
        Record record;
        script.read_error = -error;
        auto op = connect_read(ctx, pipe.ends[0], Buffer::borrowed(bytes), record);
        ex::start(op);
        check(record.outcome == Outcome::error && record.result == error && !ctx.busy());
        check(::fcntl(script.fd, F_GETFD) < 0);
    }

    Record unsolicited;
    auto separate = connect_read(ctx, pipe.ends[0], Buffer::borrowed(bytes), unsolicited);
    ex::start(separate);
    script.wait_error = -EINTR;
    check(!ctx.step() && ctx.busy());
    script.wait_error = -ETIME;
    check(!ctx.step() && ctx.busy());
    script.events = {{Id::cancel, 0}, {Id::target, -ECANCELED}};
    check(ctx.step() == std::errc::protocol_error && ctx.busy());
    check(!ctx.run() && unsolicited.outcome == Outcome::error && unsolicited.result == ECANCELED);

    Record record;
    auto op = connect_read(ctx, pipe.ends[0], Buffer::borrowed(bytes), record);
    ex::start(op);
    script.cancel_error = -EAGAIN;
    check(ctx.shutdown().value() == EAGAIN && record.outcome == Outcome::pending);
    Record rejected;
    auto later = connect_read(ctx, pipe.ends[0], Buffer::borrowed(bytes), rejected);
    ex::start(later);
    check(rejected.outcome == Outcome::error && rejected.result == ESHUTDOWN);
    script.wait_error = -EIO;
    check(ctx.shutdown().value() == EIO && record.outcome == Outcome::pending);
    script.events.push_back({Id::cancel, -EPERM});
    check(ctx.shutdown().value() == EPERM && record.outcome == Outcome::pending);
    script.events = {{Id::cancel, 0}, {Id::target, -ECANCELED}};
    check(!ctx.shutdown() && record.outcome == Outcome::stopped && script.cancels == 3);
    check(!ctx.shutdown() && !ctx.busy());
}

struct Frame {
    struct promise_type {
        Frame get_return_object() { return Frame{std::coroutine_handle<promise_type>::from_promise(*this)}; }
        std::suspend_never initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        void return_void() {}
        void unhandled_exception() { std::terminate(); }
    };
    using Handle = std::coroutine_handle<promise_type>;
    explicit Frame(Handle h) : handle(h) {}
    Frame(Frame&& other) noexcept : handle(std::exchange(other.handle, {})) {}
    Handle handle;
    ~Frame() { if (handle) handle.destroy(); }
};

struct Suspend {
    Record& record;
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> h) { record.on_finish = [h] { h.resume(); }; }
    void await_resume() noexcept {}
};

template<class Backend>
Frame reading_frame(Context<Backend>& ctx, int fd, Buffer buffer, Record& record, int& resumed) {
    auto op = connect_read(ctx, fd, std::move(buffer), record);
    ex::start(op);
    check(record.outcome == Outcome::pending);
    co_await Suspend{record};
    ++resumed;
}

template<class Backend>
void destroy_pending_frame(Context<Backend>& ctx) {
    Pipe pipe;
    Record record;
    int resumed = 0;
    auto storage = std::make_shared<Bytes>();
    std::weak_ptr<Bytes> observed = storage;
    {
        auto frame = reading_frame(ctx, pipe.ends[0], Buffer::owned(std::move(storage)), record, resumed);
        check(ctx.busy());
    }
    check(!observed.expired());
    check(!ctx.shutdown() && !ctx.busy());
    check(observed.expired() && record.outcome == Outcome::pending && resumed == 0);
}

void frame_completion_and_context_destruction() {
    Script script;
    Pipe pipe;
    Record record;
    int resumed = 0;
    auto storage = std::make_shared<Bytes>();
    std::weak_ptr<Bytes> observed = storage;
    // Keep the frame alive while the context destructor cancels and drains.
    std::optional<Frame> frame;
    {
        Context<Script&> ctx(script);
        frame.emplace(reading_frame(ctx, pipe.ends[0], Buffer::owned(std::move(storage)), record, resumed));
        script.events = {{Id::cancel, 0}, {Id::target, -ECANCELED}};
    }
    check(frame->handle.done() && resumed == 1 && record.outcome == Outcome::stopped);
    check(observed.expired() && script.cancels == 1 && script.events.empty());
}

void interleaved_cancellation(bool cancel_first) {
    Script script;
    Context<Script&, 2> ctx(script);
    Pipe pipe;
    Bytes a{}, b{};
    Record first, sibling, replacement, rejected;
    auto left = connect_read(ctx, pipe.ends[0], Buffer::borrowed(a), first);
    auto right = connect_read(ctx, pipe.ends[0], Buffer::borrowed(b), sibling);
    ex::start(left);
    ex::start(right);
    first.stop.request_stop();
    Completion target{Id::target, cancel_first ? -ECANCELED : 1, 0};
    Completion cancel{Id::cancel, cancel_first ? 0 : -ENOENT, 0};
    script.events = {cancel_first ? cancel : target, {Id::target, 2, 1}};
    check(!ctx.step() && !ctx.step());
    check(sibling.outcome == Outcome::value && sibling.result == 2 && ctx.busy());
    auto reused = connect_read(ctx, pipe.ends[0], Buffer::borrowed(b), replacement);
    ex::start(reused);
    auto third = connect_read(ctx, pipe.ends[0], Buffer::borrowed(b), rejected);
    ex::start(third);
    check(rejected.outcome == Outcome::error && rejected.result == EBUSY);
    script.events = {cancel_first ? target : cancel, {Id::target, 3, 1}};
    check(!ctx.run() && script.cancels == 1 && replacement.result == 3);
    check(first.outcome == (cancel_first ? Outcome::stopped : Outcome::value));
}

void orphaned_accept() {
    Script script;
    Context<Script&, 2> ctx(script);
    Pipe pipe;
    Record record;
    {
        auto op = ex::connect(Io{ctx, pipe.ends[0], Buffer::borrowed({}), 0, Kind::accept}, Receiver{record});
        ex::start(op);
    }
    const int accepted = ::dup(pipe.ends[0]);
    check(accepted >= 0);
    script.events = {{Id::target, accepted}, {Id::cancel, -ENOENT}};
    check(!ctx.run() && record.outcome == Outcome::pending);
    check(::fcntl(accepted, F_GETFD) < 0 && errno == EBADF);
}

void deterministic_tests() {
    interleaved_cancellation(false);
    interleaved_cancellation(true);
    orphaned_accept();
    for (bool target_first : {false, true}) {
        for (int cancel : {0, -ENOENT, -EALREADY}) {
            for (int target : {3, -ECANCELED, -EIO}) cancel_race(target_first, target, cancel);
        }
    }
    failures();
    frame_completion_and_context_destruction();
    Script script;
    script.events = {{Id::target, -ECANCELED}, {Id::cancel, 0}};
    Context<Script&> ctx(script);
    destroy_pending_frame(ctx);
    check(script.events.empty() && script.cancels == 1);
}

void live_tests(Context<Ring>& ctx) {
    Pipe original;
    Pipe replacement;
    Record record;
    Bytes bytes{};
    auto op = connect_read(ctx, original.ends[0], Buffer::borrowed(bytes), record);
    ex::start(op);
    check(record.outcome == Outcome::pending);
    check(::dup2(replacement.ends[0], original.ends[0]) == original.ends[0]);
    check(::write(replacement.ends[1], "x", 1) == 1 && ::write(original.ends[1], "a", 1) == 1);
    check(!ctx.run() && record.outcome == Outcome::value && record.result == 1 && bytes[0] == 'a');

    Record blocked;
    auto pending = connect_read(ctx, original.ends[0], Buffer::borrowed(bytes), blocked);
    // Consume the byte from the replacement pipe before blocking on it.
    check(::read(original.ends[0], bytes.data(), 1) == 1 && bytes[0] == 'x');
    ex::start(pending);
    std::jthread stopper([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        blocked.stop.request_stop();
    });
    check(!ctx.run() && blocked.outcome == Outcome::stopped);

    Record bad_access;
    auto bad = connect_read(ctx, original.ends[1], Buffer::borrowed(bytes), bad_access);
    ex::start(bad);
    check(bad_access.outcome == Outcome::pending);
    check(!ctx.run() && bad_access.outcome == Outcome::error && bad_access.result == EBADF);
}

void failed_submit_with_sibling() {
    Context<Ring, 2> ctx;
    Pipe first_pipe, second_pipe;
    Bytes first_data{}, next_data{};
    Record first, failed, next;
    auto left = connect_read(ctx, first_pipe.ends[0], Buffer::borrowed(first_data), first);
    ex::start(left);
    {
        Bytes temporary{};
        // Reuse a failed send (MSG_NOSIGNAL) for a read, including its flag fields.
        auto rejected = ex::connect(Io{ctx, second_pipe.ends[0], Buffer::borrowed(temporary), 0,
                                       Kind::send}, Receiver{failed});
        fail_next_enter = true;
        ex::start(rejected);
        check(failed.outcome == Outcome::error && failed.result == EBADF);
    }
    // A wait with an unconsumed SQE must not replay the failed read.
    check(::write(second_pipe.ends[1], "s", 1) == 1);
    check(!ctx.step() && first.outcome == Outcome::pending);
    auto right = connect_read(ctx, second_pipe.ends[0], Buffer::borrowed(next_data), next);
    ex::start(right);
    first.stop.request_stop();
    fail_next_enter = true;
    check(ctx.step().value() == EBADF && ctx.busy());
    check(!ctx.run() && first.outcome == Outcome::stopped && next.outcome == Outcome::value);
    check(next.result == 1 && next_data[0] == 's');
}

void batch_cancel_before_publish() {
    Context<BatchedRing, 2> ctx;
    Pipe left, right;
    Bytes a{}, b{};
    Record stopped, sibling;
    auto first = connect_read(ctx, left.ends[0], Buffer::borrowed(a), stopped);
    auto second = connect_read(ctx, right.ends[0], Buffer::borrowed(b), sibling);
    ex::start(first);
    ex::start(second);
    stopped.stop.request_stop();
    check(::write(left.ends[1], "x", 1) == 1 && ::write(right.ends[1], "y", 1) == 1);
    check(!ctx.run() && !ctx.busy());
    check(stopped.outcome == Outcome::stopped && sibling.result == 1 && b[0] == 'y');
    check(::fcntl(left.ends[0], F_SETFL, O_NONBLOCK) == 0);
    check(::read(left.ends[0], a.data(), 1) == 1 && a[0] == 'x');
}

enum class BatchRecovery { retry_reads, stop_after_partial_read, retry_cancels };

void partial_batch(BatchRecovery recovery) {
    Context<BatchedRing, 2> ctx;
    Pipe left, right;
    Bytes a{}, b{};
    Record first, second;
    auto op_a = connect_read(ctx, left.ends[0], Buffer::borrowed(a), first);
    auto op_b = connect_read(ctx, right.ends[0], Buffer::borrowed(b), second);
    ex::start(op_a);
    ex::start(op_b);
    if (recovery == BatchRecovery::retry_cancels) {
        check(!ctx.step()); // Publish both reads while the pipes are empty.
        first.stop.request_stop();
        second.stop.request_stop();
    }
    split_then_fail = true;
    check(ctx.step().value() == EBADF && !split_then_fail && !fail_next_enter);
    check(first.outcome == Outcome::pending && second.outcome == Outcome::pending);
    if (recovery == BatchRecovery::retry_reads) {
        check(::write(left.ends[1], "l", 1) == 1 && ::write(right.ends[1], "r", 1) == 1);
        check(!ctx.run() && !ctx.busy());
        check(first.result == 1 && second.result == 1 && a[0] == 'l' && b[0] == 'r');
    } else {
        check(!ctx.shutdown() && !ctx.busy());
        check(first.outcome == Outcome::stopped && second.outcome == Outcome::stopped);
    }
}

void kernel_submit_failures() {
    Pipe pipe;
    Bytes bytes{};
    {
        Context<Ring> ctx;
        Record record;
        auto op = connect_read(ctx, pipe.ends[0], Buffer::borrowed(bytes), record);
        fail_next_enter = true;
        ex::start(op);
        check(record.outcome == Outcome::error && record.result == EBADF && !ctx.busy());
        Record later;
        auto next = connect_read(ctx, pipe.ends[0], Buffer::borrowed(bytes), later);
        ex::start(next);
        check(later.outcome == Outcome::error && later.result == ESHUTDOWN);
    }
    {
        Context<Ring> ctx;
        Record record;
        auto op = connect_read(ctx, pipe.ends[0], Buffer::borrowed(bytes), record);
        ex::start(op);
        fail_next_enter = true;
        check(ctx.shutdown().value() == EBADF && ctx.busy() && record.outcome == Outcome::pending);
        check(!ctx.shutdown() && !ctx.busy() && record.outcome == Outcome::stopped);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        deterministic_tests();
        return 0;
    }
    check(argc == 2 && std::string_view(argv[1]) == "--kernel");
    try {
        Context<Ring> ctx;
        live_tests(ctx);
        destroy_pending_frame(ctx);
        batch_cancel_before_publish();
        partial_batch(BatchRecovery::retry_reads);
        partial_batch(BatchRecovery::stop_after_partial_read);
        partial_batch(BatchRecovery::retry_cancels);
        kernel_submit_failures();
        failed_submit_with_sibling();
    } catch (const std::system_error& error) {
        if (error.code().value() == EPERM || error.code().value() == ENOSYS ||
            error.code().value() == ENOTSUP) {
            std::fprintf(stderr, "%s\n", error.what());
            return 77;
        }
        throw;
    }
}
