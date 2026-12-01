#include "io_uring_async/core/task.hpp"
#include <cassert>
#include <memory>
#include <type_traits>

using namespace io_uring_async;

Task<std::unique_ptr<int>> child(bool& started) {
    started = true;
    co_return std::make_unique<int>(42);
}

Task<void> failing_child() {
    throw std::runtime_error("child failed");
    co_return;
}

Task<int> parent(bool& started) {
    auto value = co_await child(started);
    try {
        co_await failing_child();
    } catch (const std::runtime_error&) {
        co_return *value;
    }
    co_return 0;
}

int main() {
    static_assert(!std::is_copy_constructible_v<Task<int>>);
    bool started = false;
    auto first = parent(started);
    auto task = std::move(first);
    assert(!first.valid() && !started && !task.done());
    task.resume();
    assert(started && task.done() && task.await_resume() == 42);
}
