#pragma once

#include "descriptor.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <system_error>

namespace network {

static_assert(std::atomic_bool::is_always_lock_free);
inline std::atomic_bool interrupted{false};
inline void interrupt(int) { interrupted.store(true, std::memory_order_relaxed); }

inline void install_signals() {
    struct sigaction action{};
    action.sa_handler = interrupt;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, nullptr) || sigaction(SIGTERM, &action, nullptr))
        throw std::system_error(errno, std::generic_category(), "sigaction");
}

inline reads::Descriptor listen_loopback(unsigned short port) {
    reads::Descriptor fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (fd.get() < 0) throw std::system_error(errno, std::generic_category(), "socket");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    if (::bind(fd.get(), reinterpret_cast<sockaddr*>(&address), sizeof(address)) ||
        ::listen(fd.get(), 8))
        throw std::system_error(errno, std::generic_category(), "listen");
    return fd;
}

inline void announce(int listener) {
    sockaddr_in address{};
    socklen_t size = sizeof(address);
    if (getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size))
        throw std::system_error(errno, std::generic_category(), "getsockname");
    std::printf("Listening on 127.0.0.1:%u\n", static_cast<unsigned>(ntohs(address.sin_port)));
    std::fflush(stdout);
}

} // namespace network
