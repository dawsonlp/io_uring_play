#pragma once

#include "read_context.hpp"

#include <liburing.h>
#include <sys/socket.h>

namespace reads {

struct RingInitError : std::system_error { using std::system_error::system_error; };

class RingQueue {
protected:
    RingQueue() {
        io_uring_params params{};
        const int result = io_uring_queue_init_params(2, &ring_, &params);
        if (result < 0)
            throw RingInitError(-result, std::generic_category(), "io_uring_queue_init");
        // Timed waits on older kernels can stage an extra timeout SQE.
        if (!(params.features & IORING_FEAT_EXT_ARG)) {
            io_uring_queue_exit(&ring_);
            throw RingInitError(ENOTSUP, std::generic_category(), "timed CQ waits");
        }
    }
    RingQueue(const RingQueue&) = delete;
    ~RingQueue() { if (open_) io_uring_queue_exit(&ring_); }

    static void prepare(io_uring_sqe* sqe, Kind kind, int fd, std::span<char> bytes, off_t offset) noexcept {
        auto count = static_cast<unsigned>(bytes.size());
        switch (kind) {
        case Kind::read:    io_uring_prep_read(sqe, fd, bytes.data(), count, offset); break;
        case Kind::write:   io_uring_prep_write(sqe, fd, bytes.data(), count, offset); break;
        case Kind::accept:  io_uring_prep_accept(sqe, fd, nullptr, nullptr, SOCK_CLOEXEC); break;
        case Kind::receive: io_uring_prep_recv(sqe, fd, bytes.data(), count, 0); break;
        case Kind::send:    io_uring_prep_send(sqe, fd, bytes.data(), count, MSG_NOSIGNAL); break;
        }
    }

    int take_completion(Completion& completion) noexcept {
        if (!io_uring_cq_ready(&ring_)) {
            // A failed enter can leave an unconsumed SQE. A completion wait
            // must never submit that SQE, even with a different slot live.
            __kernel_timespec interval{0, 10'000'000};
            io_uring_getevents_arg args{};
            args.ts = reinterpret_cast<std::uintptr_t>(&interval);
            const int rc = io_uring_enter2(ring_.ring_fd, 0, 1,
                IORING_ENTER_GETEVENTS | IORING_ENTER_EXT_ARG, &args, sizeof(args));
            if (rc < 0) return rc;
        }
        io_uring_cqe* cqe;
        unsigned head;
        io_uring_for_each_cqe(&ring_, head, cqe) {
            const auto key = io_uring_cqe_get_data64(cqe);
            completion = {key % 2 ? Id::cancel : Id::target, cqe->res, key / 2};
            io_uring_cqe_seen(&ring_, cqe);
            return 0;
        }
        return -ETIME;
    }

    io_uring ring_{};
    bool open_ = true;
};

class Ring : private RingQueue {
public:
    int submit(std::size_t slot, Kind kind, int fd, std::span<char> bytes, off_t offset) noexcept {
        if (!open_) return -ESHUTDOWN;
        auto* sqe = entry();
        if (!sqe) return -ENOBUFS;
        prepare(sqe, kind, fd, bytes, offset);
        const int error = publish(sqe, 2 * slot);
        if (error && outstanding_ == 0) {
            io_uring_queue_exit(&ring_);
            open_ = false;
        }
        return error;
    }

    int cancel(std::size_t slot) noexcept {
        auto* sqe = entry();
        if (!sqe) return -ENOBUFS;
        io_uring_prep_cancel64(sqe, 2 * slot, 0);
        return publish(sqe, 2 * slot + 1);
    }

    int wait(Completion& completion) noexcept {
        const int error = take_completion(completion);
        if (!error) --outstanding_;
        return error;
    }

private:
    io_uring_sqe* entry() noexcept {
        if (unconsumed_) return std::exchange(unconsumed_, nullptr);
        return io_uring_get_sqe(&ring_);
    }

    int publish(io_uring_sqe* sqe, std::uint64_t key) noexcept {
        io_uring_sqe_set_data64(sqe, key);
        int result;
        do {
            result = io_uring_submit(&ring_);
            if (!io_uring_sq_ready(&ring_)) {
                ++outstanding_;
                return 0;
            }
        } while (result == -EINTR);
        // With one issuer, no SQPOLL, and zero submissions on the wait path,
        // the kernel cannot consume this entry until our next explicit submit.
        // Drop its buffer/fd references and reuse the already published entry.
        *sqe = {}; // Clear opcode-specific flags as well as references.
        io_uring_prep_nop(sqe);
        unconsumed_ = sqe;
        return result < 0 ? result : -EIO;
    }

    io_uring_sqe* unconsumed_ = nullptr;
    unsigned outstanding_ = 0;
};

} // namespace reads
