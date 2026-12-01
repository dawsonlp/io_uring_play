#pragma once

#include "read_ring.hpp"

namespace reads {

// Experimental two-slot backend. Only starts produced before the next blocking
// wait share a submit. Resources are retained by Context until terminal CQEs.
class BatchedRing : private RingQueue {
    enum class Pending { none, target, cancel, local_cancel, local_target };
    struct Entry {
        Pending state = Pending::none;
        Kind kind{};
        int fd{};
        std::span<char> bytes{};
        off_t offset{};
    };
    std::array<Entry, 2> entries_{};

    int flush() noexcept {
        while (io_uring_sq_ready(&ring_)) {
            const int rc = io_uring_submit(&ring_);
            if (rc == -EINTR) continue;
            if (rc < 0) return rc;
            if (rc == 0) return -EIO;
            // liburing tracks the consumed prefix. Retry just the remaining SQEs.
        }
        return 0;
    }

public:
    int submit(std::size_t slot, Kind kind, int fd, std::span<char> bytes, off_t offset) noexcept {
        if (slot >= entries_.size() || entries_[slot].state != Pending::none) return -EBUSY;
        entries_[slot] = {Pending::target, kind, fd, bytes, offset};
        return 0;
    }

    int cancel(std::size_t slot) noexcept {
        auto& entry = entries_[slot];
        entry.state = entry.state == Pending::target ? Pending::local_cancel : Pending::cancel;
        return 0;
    }

    int wait(Completion& completion) noexcept {
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            auto& entry = entries_[i];
            if (entry.state == Pending::local_cancel) {
                entry.state = Pending::local_target;
                completion = {Id::cancel, 0, i};
                return 0;
            }
            if (entry.state == Pending::local_target) {
                entry = {};
                completion = {Id::target, -ECANCELED, i};
                return 0;
            }
        }
        // Dispatch already visible siblings first so their continuations may
        // join this batch. Never wait for a sibling to become ready.
        if (io_uring_cq_ready(&ring_)) return take_completion(completion);

        // A previous enter may have failed after publishing some or all SQEs.
        // Their lifetimes continue, and their unconsumed suffix precedes new SQEs.
        if (const int error = flush()) return error;
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            auto& entry = entries_[i];
            if (entry.state == Pending::none) continue;
            auto* sqe = io_uring_get_sqe(&ring_);
            if (!sqe) return -ENOBUFS;
            const bool cancel = entry.state == Pending::cancel;
            if (cancel) io_uring_prep_cancel64(sqe, 2 * i, 0);
            else prepare(sqe, entry.kind, entry.fd, entry.bytes, entry.offset);
            io_uring_sqe_set_data64(sqe, 2 * i + cancel);
            entry = {};
        }
        if (const int error = flush()) return error;
        return take_completion(completion);
    }
};

} // namespace reads
