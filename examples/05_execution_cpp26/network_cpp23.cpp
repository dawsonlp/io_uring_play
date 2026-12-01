// Comparison harness using the existing C++23 runtime with the same two-worker bound.
#include "network_listener.hpp"
#include <io_uring_async_cpp23/io/tcp_stream.hpp>
#include <io_uring_async_cpp23/runtime/executor.hpp>

#include <array>
#include <thread>

namespace {
using namespace io_uring_async_cpp23;

Task<void> echo(IoUringExecutor& ctx, int listener) {
    for (;;) {
        auto fd = co_await AcceptAwaitable(ctx, listener, SOCK_CLOEXEC);
        if (!fd) {
            if (fd.error().code() == Error::Code::Cancelled) co_return;
            throw std::runtime_error(fd.error().description());
        }
        TcpStream client(ctx, *fd);
        std::array<std::byte, 4096> buffer;
        for (;;) {
            auto received = co_await client.receive(buffer);
            if (!received) {
                if (received.error().code() == Error::Code::Cancelled) co_return;
                if (received.error().code() == Error::Code::ConnectionClosed) break;
                throw std::runtime_error(received.error().description());
            }
            if (!*received) break;
            auto sent = co_await client.send_all(std::span(buffer).first(*received));
            if (!sent) {
                if (sent.error().code() == Error::Code::Cancelled) co_return;
                if (sent.error().code() == Error::Code::ConnectionClosed) break;
                throw std::runtime_error(sent.error().description());
            }
        }
    }
}
}

int main() {
    try {
        network::install_signals();
        auto listener = network::listen_loopback(0);
        auto executor = IoUringExecutor::create(8);
        if (!executor) throw std::runtime_error(executor.error().description());
        auto& ctx = **executor;
        ctx.spawn(echo(ctx, listener.get()));
        ctx.spawn(echo(ctx, listener.get()));
        network::announce(listener.get());
        // request_stop() wakes the baseline's blocking owner via its eventfd.
        std::jthread signal_watcher([&](std::stop_token stop) {
            while (!stop.stop_requested() && !network::interrupted)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (network::interrupted) ctx.request_stop();
        });
        auto result = ctx.run();
        if (!result) throw std::runtime_error(result.error().description());
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
