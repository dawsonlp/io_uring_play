#include <cstddef>

// Count calls emitted by these test executables to ordinary scalar operator
// new on the x86-64 Linux target. Forward to the normal allocator (also ASan).
static thread_local std::size_t calls;
extern "C" void* __real__Znwm(std::size_t);
extern "C" void* __wrap__Znwm(std::size_t bytes) {
    ++calls;
    return __real__Znwm(bytes);
}

namespace comparison {
std::size_t allocation_calls() noexcept { return calls; }
}
