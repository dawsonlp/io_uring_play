#pragma once

#include <coroutine>
#include <exception>
#include <optional>
#include <stdexcept>
#include <utility>

namespace io_uring_async {

namespace detail {

template<class T>
struct TaskResult {
    std::optional<T> value;
    void return_value(T result) { value.emplace(std::move(result)); }
    T take_result() { return std::move(value.value()); }
};

template<>
struct TaskResult<void> {
    void return_void() noexcept {}
    void take_result() const noexcept {}
};

} // namespace detail

template<class T = void>
class [[nodiscard]] Task {
public:
    struct promise_type;
    using Handle = std::coroutine_handle<promise_type>;

    struct promise_type : detail::TaskResult<T> {
        std::exception_ptr failure;
        std::coroutine_handle<> continuation = std::noop_coroutine();

        Task get_return_object() noexcept { return Task(Handle::from_promise(*this)); }
        std::suspend_always initial_suspend() const noexcept { return {}; }
        void unhandled_exception() noexcept { failure = std::current_exception(); }

        struct FinalAwaiter : std::suspend_always {
            std::coroutine_handle<> await_suspend(Handle finished) const noexcept {
                return finished.promise().continuation;
            }
        };
        FinalAwaiter final_suspend() const noexcept { return {}; }
    };

    explicit Task(Handle handle) noexcept : handle_(handle) {}
    ~Task() { if (handle_) handle_.destroy(); }
    Task(Task&& other) noexcept : handle_(std::exchange(other.handle_, {})) {}
    Task& operator=(Task&& other) noexcept {
        if (this != &other) {
            if (handle_) handle_.destroy();
            handle_ = std::exchange(other.handle_, {});
        }
        return *this;
    }

    bool valid() const noexcept { return bool(handle_); }
    bool done() const noexcept { return !handle_ || handle_.done(); }
    void resume() {
        if (done()) throw std::logic_error("Cannot resume an empty or completed task");
        handle_.resume();
    }
    bool await_ready() const noexcept { return done(); }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<> parent) noexcept {
        handle_.promise().continuation = parent;
        return handle_;
    }
    T await_resume() {
        if (!handle_ || !handle_.done()) throw std::logic_error("Task has no result");
        auto& promise = handle_.promise();
        if (promise.failure) std::rethrow_exception(promise.failure);
        return promise.take_result();
    }

private:
    Handle handle_;
};

} // namespace io_uring_async
