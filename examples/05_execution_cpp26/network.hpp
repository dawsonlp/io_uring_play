#pragma once

#include "read_ring.hpp"

namespace network {

namespace ex = stdexec;
using reads::Buffer;
using reads::Descriptor;
using reads::Io;
using reads::Kind;
using Dispatcher = reads::Context<reads::Ring, 2>;
inline constexpr std::size_t chunk_size = 4096;

// At most one buffer and one outstanding transfer per connection. Each write
// consumes a suffix of the current receive before more input is admitted.
template<class Context>
ex::task<void> transfer(Context& context, int socket, int file = -1) {
    auto buffer = Buffer::owned(std::make_shared<std::array<char, chunk_size>>());
    off_t offset = 0;
    for (;;) {
        auto count = co_await Io{context, socket, buffer, 0, Kind::receive};
        if (!count) co_return;
        std::size_t sent = 0;
        while (sent < count) {
            auto remaining = buffer.subspan(sent, count - sent);
            auto progress = co_await Io{context, file < 0 ? socket : file, remaining,
                                        offset, file < 0 ? Kind::send : Kind::write};
            if (!progress) throw std::system_error(EIO, std::generic_category(), "zero output progress");
            sent += progress;
            if (file >= 0) {
                if (progress > static_cast<std::size_t>(std::numeric_limits<off_t>::max() - offset))
                    throw std::system_error(EOVERFLOW, std::generic_category(), "file offset");
                offset += static_cast<off_t>(progress);
            }
        }
    }
}

inline ex::task<void> worker(Dispatcher& context, int listener, int file = -1) {
    for (;;) {
        try {
            auto accepted = Io{context, listener, Buffer::borrowed({}), 0, Kind::accept}
                | ex::then([](std::size_t fd) noexcept { return Descriptor(static_cast<int>(fd)); });
            auto client = co_await std::move(accepted);
            co_await transfer(context, client.get(), file);
            if (file >= 0) co_return; // one input stream per output file
        } catch (const std::system_error& error) {
            const auto code = error.code();
            if (file >= 0 || (code != std::errc::connection_reset && code != std::errc::broken_pipe &&
                              code != std::errc::connection_aborted)) throw;
        }
    }
}

struct Result {
    ex::inplace_stop_source stop;
    std::exception_ptr error;
    bool done = false;
    bool stopped = false;
};

struct Receiver {
    using receiver_concept = ex::receiver_t;
    Result& result;
    auto get_env() const noexcept {
        return ex::env{ex::prop{ex::get_stop_token, result.stop.get_token()},
                       ex::prop{ex::get_start_scheduler, ex::inline_scheduler{}}};
    }
    void set_value() && noexcept { result.done = true; }
    void set_stopped() && noexcept { result.stopped = true; result.done = true; }
    void set_error(std::exception_ptr error) && noexcept {
        result.error = std::move(error);
        result.done = true;
    }
};

} // namespace network
