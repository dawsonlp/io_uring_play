#pragma once

#include "network_listener.hpp"
#include <liburing.h>
#include <netinet/tcp.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <latch>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

namespace comparison { std::size_t allocation_calls() noexcept; }

namespace evaluation {

using reads::Descriptor;
using Block = std::array<char, 4096>;
using Clock = std::chrono::steady_clock;

inline void require(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "evaluation failed: %s\n", message);
        std::abort();
    }
}
inline int sys(int rc, const char* message) {
    if (rc < 0) throw std::system_error(errno, std::generic_category(), message);
    return rc;
}

struct Connection {
    Descriptor peer, server;
    static Descriptor connect(int listener) {
        sockaddr_in address{};
        socklen_t size = sizeof(address);
        sys(::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size), "getsockname");
        Descriptor fd(sys(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), "socket"));
        sys(::connect(fd.get(), reinterpret_cast<sockaddr*>(&address), size), "connect");
        return fd;
    }
    explicit Connection(int listener) : peer(connect(listener)),
        server(sys(::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC), "accept")) {
        int on = 1;
        for (int fd : {peer.get(), server.get()})
            sys(::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on)), "TCP_NODELAY");
        timeval limit{4, 0};
        sys(::setsockopt(peer.get(), SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)), "receive timeout");
        sys(::setsockopt(peer.get(), SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit)), "send timeout");
    }
};

inline void send_frame(int fd, const Block& frame) {
    std::span<const char> remaining(frame);
    while (!remaining.empty()) {
        auto n = ::send(fd, remaining.data(), remaining.size(), MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        require(n > 0, "client send");
        remaining = remaining.subspan(n);
    }
}

inline void verify_frame(int fd, const Block& frame) {
    Block bytes;
    std::span<char> remaining(bytes);
    while (!remaining.empty()) {
        auto n = ::recv(fd, remaining.data(), remaining.size(), 0);
        if (n < 0 && errno == EINTR) continue;
        require(n > 0, "incomplete echo or stalled client");
        remaining = remaining.subspan(n);
    }
    require(bytes == frame, "wrong echo payload or connection");
}

inline std::int64_t cpu_ns() {
    timespec ts{};
    sys(::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts), "owner CPU time");
    return ts.tv_sec * 1'000'000'000LL + ts.tv_nsec;
}

std::size_t nonempty_submits() noexcept;

struct Work {
    std::string_view engine, profile;
    unsigned rounds;
    Work(int argc, char** argv) {
        require(argc == 4, "expected engine, profile and round count");
        engine = argv[1];
        profile = argv[2];
        require(profile == "paired" || profile == "uneven", "unknown profile");
        std::string_view number(argv[3]);
        auto [end, ec] = std::from_chars(number.begin(), number.end(), rounds);
        require(ec == std::errc{} && end == number.end() && rounds >= 8 && rounds <= 100000,
                "round count outside 8..100000");
    }

    template<class Serve>
    void run(Serve serve) const {
        auto listener = network::listen_loopback(0);
        std::array<Connection, 2> connections{Connection(listener.get()), Connection(listener.get())};
        std::vector<double> round_us(rounds);
        double elapsed = 0;
        std::latch ready(1), start(1);
        std::jthread peer([&] {
            std::array<Block, 2> frames;
            ready.count_down();
            start.wait();
            auto begin = Clock::now();
            for (unsigned r = 0; r < rounds; ++r) {
                for (unsigned i = 0; i < 2; ++i) {
                    frames[i].fill(static_cast<char>((2 * r + i) % 251));
                    std::memcpy(frames[i].data(), &r, sizeof(r));
                }
                unsigned first = r % 2, second = 1 - first;
                auto tick = Clock::now();
                send_frame(connections[first].peer.get(), frames[first]);
                if (profile == "uneven") verify_frame(connections[first].peer.get(), frames[first]);
                send_frame(connections[second].peer.get(), frames[second]);
                if (profile == "paired") verify_frame(connections[first].peer.get(), frames[first]);
                verify_frame(connections[second].peer.get(), frames[second]);
                round_us[r] = std::chrono::duration<double, std::micro>(Clock::now() - tick).count();
            }
            elapsed = std::chrono::duration<double>(Clock::now() - begin).count();
            for (auto& connection : connections) sys(::shutdown(connection.peer.get(), SHUT_WR), "client EOF");
        });

        ready.wait();
        auto initial_allocs = comparison::allocation_calls(), initial_submits = nonempty_submits();
        auto initial_cpu = cpu_ns();
        start.count_down();
        serve(connections);
        auto cpu = cpu_ns() - initial_cpu;
        auto allocs = comparison::allocation_calls() - initial_allocs;
        auto submits = nonempty_submits() - initial_submits;
        peer.join();
        std::ranges::sort(round_us);
        auto percentile = [&](unsigned p) { return round_us[(rounds * p + 99) / 100 - 1]; };
        std::printf("%s,%s,%u,%.3f,%.3f,%.3f,%.3f,%zu,%zu\n", engine.data(), profile.data(),
                    rounds, percentile(50), percentile(95), rounds * 2 * sizeof(Block) / (1048576 * elapsed),
                    cpu / (2000.0 * rounds), allocs, submits);
    }
};

// Ring denial must yield a skip before opening any sockets in a restricted run.
inline int kernel_gate() {
    io_uring probe{};
    int rc = io_uring_queue_init(2, &probe, 0);
    if (rc < 0) {
        std::fprintf(stderr, "ring setup: %s\n", std::strerror(-rc));
        return rc == -EPERM || rc == -EACCES || rc == -ENOSYS ? 77 : 1;
    }
    io_uring_queue_exit(&probe);
    return 0;
}
} // namespace evaluation
