#include "io_uring_async/core/io_uring_wrapper.hpp"
#include "tests/kernel_gate.hpp"
#include <array>
#include <cassert>

using namespace io_uring_async;

int main() {
    auto created = IoUring::create(2);
    if (!created) return ring_setup_failure(created.error());
    auto ring = std::move(created.value());
    assert(!created.value().is_initialized() && ring.is_initialized());

    std::array<std::byte, 1> buffer{};
    constexpr uint64_t id = 0x1234567800000001;
    assert(ring.prep_read(-1, buffer, 0, id));
    assert(ring.submit().value() == 1);
    io_uring_cqe* cqe = nullptr;
    assert(ring.wait_cqe(&cqe));
    assert(io_uring_cqe_get_data64(cqe) == id && cqe->res == -EBADF);
    ring.cqe_seen(cqe);
    assert(!ring.peek_cqe(&cqe).value());
}
