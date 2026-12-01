#pragma once

#include "descriptor.hpp"

#include <stdexec/execution.hpp>

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <system_error>
#include <type_traits>
#include <utility>

namespace reads {

class Buffer {
public:
    static Buffer borrowed(std::span<char> bytes) { return Buffer({}, bytes); }
    template<std::size_t N>
    static Buffer owned(std::shared_ptr<std::array<char, N>> storage) {
        std::span<char> bytes(*storage);
        return Buffer(std::move(storage), bytes);
    }

    std::span<char> bytes() const noexcept { return bytes_; }
    Buffer subspan(std::size_t offset, std::size_t count) const {
        return Buffer(storage_, bytes_.subspan(offset, count));
    }

private:
    Buffer(std::shared_ptr<void> storage, std::span<char> bytes)
        : storage_(std::move(storage)), bytes_(bytes) {}
    std::shared_ptr<void> storage_;
    std::span<char> bytes_;
};

enum class Kind { read, accept, receive, send, write };
enum class Id { target, cancel };
struct Completion { Id id; int result; std::size_t slot = 0; };

struct Client {
    virtual bool stop_requested() const noexcept = 0;
    virtual void finish(int result, bool stopped) noexcept = 0;
protected:
    ~Client() = default;
};

// All methods, including operation destruction, run on the ring owner thread.
// Only requesting stop on the receiver's stop source may cross threads.
template<class Backend, std::size_t Capacity = 1>
class Context {
    static_assert(Capacity > 0);
    enum class Cancel { none, pending, matched, missed };
    struct Resources { Descriptor fd; Buffer buffer; Kind kind; };

    struct Slot {
        std::optional<Resources> resources;
        Client* client = nullptr;
        Cancel cancel = Cancel::none;
        bool target_pending = false;

        bool busy() const { return target_pending || cancel == Cancel::pending; }

        void deliver(int result) {
            // Reset the slot before user code can start another operation here.
            auto retained = std::move(*resources);
            resources.reset();
            auto* receiver = std::exchange(client, nullptr);
            if (receiver) receiver->finish(result, result == -ECANCELED && cancel == Cancel::matched);
            else if (retained.kind == Kind::accept && result >= 0) ::close(result);
        }

        std::error_code complete(Completion cqe) {
            if (cqe.id == Id::target && target_pending) {
                target_pending = false;
                if (cqe.result != -ECANCELED || cancel != Cancel::pending) deliver(cqe.result);
                return {};
            }
            if (cqe.id != Id::cancel || cancel != Cancel::pending)
                return std::make_error_code(std::errc::protocol_error);

            const bool failed = cqe.result != 0 && cqe.result != -ENOENT && cqe.result != -EALREADY;
            cancel = cqe.result == 0 ? Cancel::matched : Cancel::missed;
            if (failed) cancel = Cancel::none;
            if (!target_pending && resources) deliver(-ECANCELED);
            if (failed) return {-cqe.result, std::generic_category()};
            return {};
        }
    };

public:
    Context() = default;
    explicit Context(Backend backend) requires std::is_reference_v<Backend> : backend_(backend) {}
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    ~Context() {
        if (busy() && shutdown()) std::terminate();
    }

    bool busy() const noexcept { return std::ranges::any_of(slots_, &Slot::busy); }

    void start(Client& client, int fd, Buffer buffer, off_t offset, Kind kind) noexcept {
        if (closing_) return client.finish(-ESHUTDOWN, false);
        if (client.stop_requested()) return client.finish(0, true);
        auto slot = std::ranges::find_if_not(slots_, &Slot::busy);
        if (slot == slots_.end()) return client.finish(-EBUSY, false);
        if (buffer.bytes().size() > std::numeric_limits<unsigned>::max())
            return client.finish(-EOVERFLOW, false);

        Descriptor retained(::fcntl(fd, F_DUPFD_CLOEXEC, 0));
        if (retained.get() < 0) return client.finish(-errno, false);
        const int error = backend_.submit(slot - slots_.begin(), kind, retained.get(), buffer.bytes(), offset);
        if (error) return client.finish(error, false);

        slot->resources.emplace(std::move(retained), std::move(buffer), kind);
        slot->client = &client;
        slot->target_pending = true;
        slot->cancel = Cancel::none;
    }

    void detach(Client& client) noexcept {
        for (auto& slot : slots_)
            if (slot.client == &client) slot.client = nullptr;
    }

    std::error_code step() noexcept {
        if (!busy()) return {};
        for (std::size_t i = 0; i < Capacity; ++i) {
            auto& slot = slots_[i];
            if (slot.target_pending && slot.cancel == Cancel::none &&
                (closing_ || !slot.client || slot.client->stop_requested())) {
                const int error = backend_.cancel(i);
                if (error) return {-error, std::generic_category()};
                slot.cancel = Cancel::pending;
            }
        }

        Completion cqe{};
        const int error = backend_.wait(cqe);
        if (error == -ETIME || error == -EINTR) return {};
        if (error) return {-error, std::generic_category()};
        if (cqe.slot >= Capacity) return std::make_error_code(std::errc::protocol_error);
        return slots_[cqe.slot].complete(cqe);
    }

    std::error_code run() noexcept {
        while (busy()) {
            if (auto error = step()) return error;
        }
        return {};
    }

    std::error_code shutdown() noexcept {
        closing_ = true;
        return run();
    }

private:
    Backend backend_;
    std::array<Slot, Capacity> slots_{};
    bool closing_ = false;
};

template<class Backend, std::size_t Capacity = 1>
struct Io {
    using sender_concept = stdexec::sender_t;
    using completion_signatures = stdexec::completion_signatures<
        stdexec::set_value_t(std::size_t), stdexec::set_error_t(std::error_code),
        stdexec::set_stopped_t()>;

    Context<Backend, Capacity>& context;
    int fd;
    Buffer buffer;
    off_t offset;
    Kind kind = Kind::read;

    template<class Receiver>
    struct Operation final : Client {
        using operation_state_concept = stdexec::operation_state_t;
        Io request;
        Receiver receiver;
        bool active = false;

        Operation(Io io, Receiver r) : request(std::move(io)), receiver(std::move(r)) {}
        Operation(const Operation&) = delete;
        ~Operation() { if (active) request.context.detach(*this); }

        bool stop_requested() const noexcept override {
            return stdexec::get_stop_token(stdexec::get_env(receiver)).stop_requested();
        }

        void start() & noexcept {
            active = true;
            request.context.start(*this, request.fd, std::move(request.buffer), request.offset, request.kind);
        }

        void finish(int result, bool stopped) noexcept override {
            active = false;
            if (stopped) stdexec::set_stopped(std::move(receiver));
            else if (result < 0)
                stdexec::set_error(std::move(receiver), std::error_code(-result, std::generic_category()));
            else stdexec::set_value(std::move(receiver), static_cast<std::size_t>(result));
        }
    };

    template<class Receiver>
    auto connect(Receiver receiver) const & {
        return Operation<Receiver>{*this, std::move(receiver)};
    }

    template<class Receiver>
    auto connect(Receiver receiver) && {
        return Operation<Receiver>{std::move(*this), std::move(receiver)};
    }
};

template<class Backend>
using Read = Io<Backend, 1>;

} // namespace reads
