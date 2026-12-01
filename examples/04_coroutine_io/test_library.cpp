#include "io_uring_async/io_uring_async.hpp"
#include "tests/kernel_gate.hpp"
#include <array>
#include <cassert>
#include <string_view>

using namespace io_uring_async;

Task<void> echo_one(IoUringExecutor& executor, TcpListener& listener, bool& finished) {
    auto accepted = co_await listener.accept();
    assert(accepted);
    TcpStream peer(executor, accepted.value());
    std::array<std::byte, 2> buffer;
    for (;;) {
        auto count = co_await peer.receive(buffer);
        assert(count);
        if (!count.value()) break;
        auto remaining = std::span<const std::byte>(buffer).first(count.value());
        while (!remaining.empty()) {
            auto sent = co_await peer.send(remaining);
            assert(sent && sent.value() > 0);
            remaining = remaining.subspan(sent.value());
        }
    }
    finished = true;
}

Task<void> invalid_read(IoUringExecutor& executor, int& code) {
    std::array<std::byte, 1> buffer{};
    auto result = co_await ReadAwaitable(executor, -1, buffer, 0);
    assert(!result);
    code = result.error().code();
}

int main() {
    alarm(10); // Fail a lost-wakeup regression instead of hanging the runner.
    auto created = IoUringExecutor::create(1);
    if (!created) return ring_setup_failure(created.error());
    auto& executor = created.value();
    int first_error = 0, second_error = 0;
    executor.spawn(invalid_read(executor, first_error));
    executor.spawn(invalid_read(executor, second_error));
    while (executor.run_once().value()) {}
    assert(first_error == EBADF && second_error == ENOBUFS);

    auto bound = TcpListener::bind(executor, 0);
    assert(bound && bound.value().port() != 0);
    auto& listener = bound.value();
    int client = ::socket(AF_INET, SOCK_STREAM, 0);
    assert(client >= 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(listener.port());
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(::connect(client, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    constexpr std::string_view payload = "hello from C++20";
    assert(::send(client, payload.data(), payload.size(), 0) == ssize_t(payload.size()));
    assert(::shutdown(client, SHUT_WR) == 0);
    bool finished = false;
    executor.spawn(echo_one(executor, listener, finished));
    assert(executor.run() && finished);
    std::array<char, payload.size()> reply;
    assert(::recv(client, reply.data(), reply.size(), MSG_WAITALL) == ssize_t(reply.size()));
    assert(std::string_view(reply.data(), reply.size()) == payload);
    assert(::recv(client, reply.data(), reply.size(), 0) == 0);
    ::close(client);
}
