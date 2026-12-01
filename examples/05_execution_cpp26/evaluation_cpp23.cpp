#include "evaluation.hpp"
#include <io_uring_async_cpp23/io/tcp_stream.hpp>
#include <io_uring_async_cpp23/runtime/executor.hpp>

namespace {
using namespace io_uring_async_cpp23;
Task<void> echo(TcpStream socket) {
    std::array<std::byte, 4096> buffer;
    for (;;) {
        auto received = co_await socket.receive(buffer);
        evaluation::require(received.has_value(), "C++23 receive failed");
        if (!*received) co_return;
        auto sent = co_await socket.send_all(std::span(buffer).first(*received));
        evaluation::require(sent.has_value() && *sent == *received, "C++23 send failed");
    }
}
}

int main(int argc, char** argv) {
    evaluation::Work work(argc, argv);
    evaluation::require(work.engine == "cpp23", "unknown engine");
    if (int gate = evaluation::kernel_gate()) return gate;
    auto executor = IoUringExecutor::create(8);
    evaluation::require(executor.has_value(), "C++23 ring creation");
    auto& ctx = **executor;
    work.run([&](auto& connections) {
        for (auto& socket : connections) ctx.spawn(echo(TcpStream(ctx, socket.server.release())));
        evaluation::require(ctx.run().has_value(), "C++23 run failed");
    });
}
