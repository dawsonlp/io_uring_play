#pragma once

#include "error.hpp"
#include "result.hpp"
#include <cstdint>
#include <liburing.h>
#include <memory>
#include <span>
#include <sys/socket.h>

namespace io_uring_async {

class IoUring {
public:
    static Result<IoUring, Error> create(unsigned depth = 256, unsigned flags = 0) {
        auto ring = std::make_unique<io_uring>();
        int rc = io_uring_queue_init(depth, ring.get(), flags);
        if (rc < 0) return Unexpected(Error::from_io_uring_result(rc, "io_uring_queue_init"));
        return IoUring(ring.release());
    }

    bool is_initialized() const noexcept { return bool(ring_); }

    Result<int, Error> submit() {
        int total = 0;
        const auto ready = io_uring_sq_ready(ring_.get());
        while (static_cast<unsigned>(total) < ready) {
            int rc = io_uring_submit(ring_.get());
            if (rc == -EINTR) continue;
            if (rc < 0) return Unexpected(Error::from_io_uring_result(rc, "io_uring_submit"));
            if (rc == 0) return Unexpected(Error::custom(EAGAIN, "io_uring_submit made no progress"));
            total += rc;
        }
        return total;
    }

    Result<void, Error> wait_cqe(io_uring_cqe** cqe) {
        int rc;
        do { rc = io_uring_wait_cqe(ring_.get(), cqe); } while (rc == -EINTR);
        if (rc < 0) return Unexpected(Error::from_io_uring_result(rc, "io_uring_wait_cqe"));
        return {};
    }

    Result<bool, Error> peek_cqe(io_uring_cqe** cqe) {
        int rc = io_uring_peek_cqe(ring_.get(), cqe);
        if (rc == -EAGAIN) return false;
        if (rc < 0) return Unexpected(Error::from_io_uring_result(rc, "io_uring_peek_cqe"));
        return true;
    }

    void cqe_seen(io_uring_cqe* cqe) { io_uring_cqe_seen(ring_.get(), cqe); }

    io_uring_sqe* prep_read(int fd, std::span<std::byte> buf, uint64_t offset, uint64_t id) {
        return prepare(id, [&](auto* sqe) { io_uring_prep_read(sqe, fd, buf.data(), buf.size(), offset); });
    }
    io_uring_sqe* prep_write(int fd, std::span<const std::byte> buf, uint64_t offset, uint64_t id) {
        return prepare(id, [&](auto* sqe) { io_uring_prep_write(sqe, fd, buf.data(), buf.size(), offset); });
    }
    io_uring_sqe* prep_accept(int fd, sockaddr* addr, socklen_t* len, uint64_t id) {
        return prepare(id, [&](auto* sqe) { io_uring_prep_accept(sqe, fd, addr, len, SOCK_CLOEXEC); });
    }
    io_uring_sqe* prep_send(int fd, std::span<const std::byte> buf, int flags, uint64_t id) {
        return prepare(id, [&](auto* sqe) { io_uring_prep_send(sqe, fd, buf.data(), buf.size(), flags); });
    }
    io_uring_sqe* prep_recv(int fd, std::span<std::byte> buf, int flags, uint64_t id) {
        return prepare(id, [&](auto* sqe) { io_uring_prep_recv(sqe, fd, buf.data(), buf.size(), flags); });
    }
    io_uring_sqe* prep_close(int fd, uint64_t id) {
        return prepare(id, [&](auto* sqe) { io_uring_prep_close(sqe, fd); });
    }

private:
    struct Deleter {
        void operator()(io_uring* ring) const noexcept {
            io_uring_queue_exit(ring);
            delete ring;
        }
    };
    explicit IoUring(io_uring* ring) : ring_(ring) {}
    std::unique_ptr<io_uring, Deleter> ring_;

    template<class Prepare>
    io_uring_sqe* prepare(uint64_t id, Prepare prep) {
        auto* sqe = io_uring_get_sqe(ring_.get());
        if (sqe) {
            prep(sqe);
            io_uring_sqe_set_data64(sqe, id);
        }
        return sqe;
    }
};

} // namespace io_uring_async
