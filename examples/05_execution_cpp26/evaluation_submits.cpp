#include <liburing.h>
#include <cstddef>

static thread_local std::size_t submits;
extern "C" int __real_io_uring_submit(io_uring*) noexcept;
extern "C" int __wrap_io_uring_submit(io_uring* ring) noexcept {
    if (io_uring_sq_ready(ring)) ++submits;
    return __real_io_uring_submit(ring);
}
namespace evaluation {
std::size_t nonempty_submits() noexcept { return submits; }
}
