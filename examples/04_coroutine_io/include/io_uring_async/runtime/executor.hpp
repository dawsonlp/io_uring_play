#pragma once

#include "../core/io_uring_wrapper.hpp"
#include "../core/task.hpp"
#include <list>
#include <unordered_map>

namespace io_uring_async {

// Single owner thread. Keep the executor at a stable address once tasks refer to it.
class IoUringExecutor {
public:
    static Result<IoUringExecutor, Error> create(unsigned depth = 256) {
        auto ring = IoUring::create(depth);
        if (!ring) return Unexpected(ring.error());
        return IoUringExecutor(std::move(ring.value()));
    }

    IoUringExecutor(IoUringExecutor&& other) : ring_(other.take_idle_ring()) {}

    ~IoUringExecutor() {
        // A live SQE can still refer into a coroutine frame. This historical
        // executor requires its owner to finish driving all submitted I/O.
        if (!operations_.empty()) std::terminate();
    }

    void spawn(Task<void>&& task) {
        if (task.valid()) ready_.push_back(std::move(task));
    }

    Result<void, Error> run() {
        while (has_work()) {
            auto result = drive(true);
            if (!result) return result;
        }
        return {};
    }

    Result<bool, Error> run_once() {
        auto result = drive(false);
        if (!result) return Unexpected(result.error());
        return has_work();
    }

    IoUring& ring() noexcept { return ring_; }
    uint64_t allocate_operation_id() noexcept { return next_id_++; }

    void register_operation(uint64_t id, std::coroutine_handle<> continuation) {
        operations_.emplace(id, Operation{continuation, 0});
    }
    void unregister_operation(uint64_t id) { operations_.erase(id); }
    int get_operation_result(uint64_t id) const { return operations_.at(id).result; }
    void clear_operation_result(uint64_t id) { unregister_operation(id); }

private:
    explicit IoUringExecutor(IoUring ring) : ring_(std::move(ring)) {}
    IoUring take_idle_ring() {
        if (has_work()) throw std::logic_error("Cannot move an active executor");
        return std::move(ring_);
    }
    bool has_work() const { return !ready_.empty() || !running_.empty(); }

    Result<void, Error> reap_finished() {
        for (auto it = running_.begin(); it != running_.end();) {
            if (!it->done()) {
                ++it;
                continue;
            }
            auto finished = std::move(*it);
            it = running_.erase(it);
            try {
                finished.await_resume();
            } catch (const std::exception& error) {
                return Unexpected(Error::custom(EFAULT, error.what()));
            } catch (...) {
                return Unexpected(Error::custom(EFAULT, "Unhandled root task exception"));
            }
        }
        return {};
    }

    Result<void, Error> drive(bool wait) {
        // Children spawned by these roots start in the next turn.
        for (auto count = ready_.size(); count > 0; --count) {
            running_.splice(running_.end(), ready_, ready_.begin());
            running_.back().resume();
        }
        auto reaped = reap_finished();
        if (!reaped) return reaped;
        if (operations_.empty()) {
            if (ready_.empty() && !running_.empty())
                return Unexpected(Error::custom(EDEADLK, "Suspended task has no queued I/O"));
            return {};
        }

        auto submitted = ring_.submit();
        if (!submitted) return Unexpected(submitted.error());

        io_uring_cqe* cqe = nullptr;
        if (wait && ready_.empty()) {
            auto waited = ring_.wait_cqe(&cqe);
            if (!waited) return Unexpected(waited.error());
        }
        for (;;) {
            if (!cqe) {
                auto peek = ring_.peek_cqe(&cqe);
                if (!peek) return Unexpected(peek.error());
                if (!peek.value()) break;
            }
            auto id = io_uring_cqe_get_data64(cqe);
            auto result = cqe->res;
            ring_.cqe_seen(cqe);
            cqe = nullptr;
            auto found = operations_.find(id);
            if (found == operations_.end()) continue;
            found->second.result = result;
            auto continuation = found->second.continuation;
            continuation.resume(); // await_resume can erase the operation.
        }
        return reap_finished();
    }

    struct Operation {
        std::coroutine_handle<> continuation;
        int result;
    };

    IoUring ring_;
    std::list<Task<void>> ready_;
    std::list<Task<void>> running_;
    std::unordered_map<uint64_t, Operation> operations_;
    uint64_t next_id_ = 1;
};

} // namespace io_uring_async
