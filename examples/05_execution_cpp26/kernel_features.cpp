// Each Meson invocation runs one capability in its own process on a private ring.
#include "network_listener.hpp"

#include <liburing.h>
#include <sys/mman.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>

namespace {
using reads::Descriptor;
using Block = std::array<char, 4096>;
using Clock = std::chrono::steady_clock;

void check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

int checked(int rc, const char* action) {
    if (rc < 0) {
        std::fprintf(stderr, "FAIL: %s: %s (%d)\n", action, std::strerror(-rc), -rc);
        std::exit(1);
    }
    return rc;
}

// Only used at ring creation or the first use of a specific optional request.
// Control transfers, cleanup, unexpected results and data mismatches fail.
int capability(int rc, const char* action, bool registration = false) {
    const char* reason = nullptr;
    switch (-rc) {
    case EACCES: case EPERM: reason = "policy denied"; break;
    case ENOSYS: case EOPNOTSUPP: case EINVAL: reason = "operation or flags unavailable"; break;
    case ENOMEM: case ENOSPC: if (registration) reason = "resource limit or exhaustion"; break;
    }
    if (reason) {
        std::fprintf(stderr, "SKIP: %s: %s: %s (%d)\n", action, reason, std::strerror(-rc), -rc);
        std::exit(77);
    }
    return checked(rc, action);
}

struct Event { std::uint64_t id; int result; unsigned flags; };

struct Ring {
    io_uring ring{};
    unsigned submits = 0;
    Ring() { capability(io_uring_queue_init(8, &ring, 0), "ring setup", true); }
    Ring(const Ring&) = delete;
    ~Ring() { io_uring_queue_exit(&ring); }

    io_uring_sqe* entry(std::uint64_t id) {
        auto* sqe = io_uring_get_sqe(&ring);
        check(sqe, "probe exceeded ring depth");
        io_uring_sqe_set_data64(sqe, id);
        return sqe;
    }
    void submit() {
        while (io_uring_sq_ready(&ring)) {
            ++submits;
            const int rc = io_uring_submit(&ring);
            if (rc == -EINTR) continue;
            check(checked(rc, "submit") > 0, "zero submission progress");
        }
    }
    Event next() {
        io_uring_cqe* cqe;
        __kernel_timespec timeout{3, 0};
        int rc;
        do { rc = io_uring_wait_cqe_timeout(&ring, &cqe, &timeout); } while (rc == -EINTR);
        checked(rc, "wait for completion");
        Event event{io_uring_cqe_get_data64(cqe), cqe->res, cqe->flags};
        io_uring_cqe_seen(&ring, cqe);
        return event;
    }
    Event expect(std::uint64_t id) {
        auto event = next();
        check(event.id == id, "unexpected completion identity");
        return event;
    }
    void stop_multishot() {
        io_uring_prep_cancel64(entry(2), 1, 0);
        submit();
        bool terminal = false, cancel = false;
        for (int i = 0; i < 2; ++i) {
            auto e = next();
            check(!(e.flags & IORING_CQE_F_MORE), "cancel or terminal marked MORE");
            if (e.id == 1 && e.result == -ECANCELED && !terminal) terminal = true;
            else if (e.id == 2 && e.result == 0 && !cancel) cancel = true;
            else check(false, "unexpected cancellation outcome");
        }
        check(terminal && cancel, "incomplete multishot drain");
    }
};

int sys(int rc, const char* action) { return checked(rc < 0 ? -errno : rc, action); }

Descriptor connect_to(int listener) {
    sockaddr_in addr{};
    socklen_t size = sizeof(addr);
    sys(::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &size), "getsockname");
    Descriptor peer(sys(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), "socket"));
    sys(::connect(peer.get(), reinterpret_cast<sockaddr*>(&addr), size), "connect");
    timeval timeout{3, 0};
    sys(::setsockopt(peer.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)), "receive timeout");
    return peer;
}

struct Connection {
    Descriptor peer, server;
    explicit Connection(int listener) : peer(connect_to(listener)),
        server(sys(::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC), "accept")) {}
};

void send_bytes(int fd, std::span<const char> data) {
    while (!data.empty()) {
        int rc = sys(::send(fd, data.data(), data.size(), MSG_NOSIGNAL), "client send");
        check(rc > 0, "client send stalled");
        data = data.subspan(rc);
    }
}

void verify_delivery(int fd, std::span<const char> expected) {
    Block bytes;
    while (!expected.empty()) {
        auto count = std::min(bytes.size(), expected.size());
        int rc = sys(::recv(fd, bytes.data(), count, 0), "receive payload");
        check(rc > 0 && std::memcmp(bytes.data(), expected.data(), rc) == 0, "peer payload mismatch");
        expected = expected.subspan(rc);
    }
}

void multishot_accept(Ring& ring) {
    auto listener = network::listen_loopback(0);
    io_uring_prep_multishot_accept(ring.entry(1), listener.get(), nullptr, nullptr, SOCK_CLOEXEC);
    ring.submit();
    for (int i = 0; i < 2; ++i) {
        auto peer = connect_to(listener.get());
        auto e = ring.expect(1);
        Descriptor accepted(i == 0 ? capability(e.result, "multishot accept") : checked(e.result, "accept shot"));
        check(e.flags & IORING_CQE_F_MORE, "accept terminated early");
        char value = static_cast<char>('a' + i);
        send_bytes(accepted.get(), {&value, 1});
        verify_delivery(peer.get(), {&value, 1});
    }
    ring.stop_multishot();
    std::puts("2 verified TCP accepts from 1 accept SQE; target and cancellation drained");
}

void provided_receive(Ring& ring, bool multishot) {
    auto listener = network::listen_loopback(0);
    Connection socket(listener.get());
    constexpr int group = 3, size = 2;
    std::array<Block, size> blocks{};
    int error = 0;
    auto* pool = io_uring_setup_buf_ring(&ring.ring, size, group, 0, &error);
    if (!pool) capability(error, "register provided-buffer ring", true);
    check(pool, "buffer-ring setup returned null");
    auto publish = [&](unsigned id) {
        io_uring_buf_ring_add(pool, blocks[id].data(), blocks[id].size(), id, size - 1, 0);
        io_uring_buf_ring_advance(pool, 1);
    };
    publish(0);
    publish(1);
    auto arm = [&] {
        auto* sqe = ring.entry(1);
        if (multishot) io_uring_prep_recv_multishot(sqe, socket.server.get(), nullptr, 0, 0);
        else io_uring_prep_recv(sqe, socket.server.get(), nullptr, blocks[0].size(), 0);
        sqe->flags |= IOSQE_BUFFER_SELECT;
        sqe->buf_group = group;
        ring.submit();
    };
    unsigned held = size;
    for (unsigned i = 0; i < 3; ++i) {
        if (i == 0 || !multishot) arm();
        char value = static_cast<char>('a' + i);
        send_bytes(socket.peer.get(), {&value, 1});
        auto e = ring.expect(1);
        if (i == 0) capability(e.result, multishot ? "multishot receive" : "buffer selection");
        check(e.result == 1 && (e.flags & IORING_CQE_F_BUFFER), "missing selected byte or buffer id");
        check(bool(e.flags & IORING_CQE_F_MORE) == multishot, "unexpected receive terminal flag");
        unsigned id = e.flags >> IORING_CQE_BUFFER_SHIFT;
        check(id < size && id != held && blocks[id][0] == value, "selected buffer ownership or data mismatch");
        // Hold the first buffer across the second delivery, then return only
        // the first. The third byte must land in the returned buffer.
        if (i > 0) {
            check(blocks[held][0] == value - 1, "held payload overwritten");
            publish(held);
        }
        held = id;
    }
    if (multishot) {
        ring.stop_multishot();
    } else {
        arm();
        send_bytes(socket.peer.get(), std::span{"d", 1});
        auto d = ring.expect(1);
        unsigned other = d.flags >> IORING_CQE_BUFFER_SHIFT;
        check(d.result == 1 && (d.flags & IORING_CQE_F_BUFFER) && other < size &&
              other != held && blocks[other][0] == 'd', "expected final available buffer");
        arm();
        send_bytes(socket.peer.get(), std::span{"e", 1});
        auto empty = ring.expect(1);
        check(empty.result == -ENOBUFS && !(empty.flags & IORING_CQE_F_BUFFER), "expected pool exhaustion");
        check(blocks[held][0] == 'c' && blocks[other][0] == 'd', "leased data changed");
        publish(held);
        arm();
        auto resumed = ring.expect(1);
        check(resumed.result == 1 && (resumed.flags & IORING_CQE_F_BUFFER) &&
              (resumed.flags >> IORING_CQE_BUFFER_SHIFT) == held && blocks[held][0] == 'e',
              "pending stream byte lost after buffer return");
        std::puts("with both buffers held: ENOBUFS; returned one and recovered the pending byte");
    }
    checked(io_uring_free_buf_ring(&ring.ring, pool, size, group), "unregister buffer ring");
    std::printf("initial 3 deliveries in %d receive SQE(s); 2 x 4096-byte buffers; held and recycled IDs verified\n",
                multishot ? 1 : 3);
}

double echo_round(Ring& ring, std::array<Connection, 2>& sockets, bool batched, int round) {
    std::array<Block, 2> bytes{}, expected{};
    for (int i = 0; i < 2; ++i) {
        expected[i].fill(static_cast<char>(2 * round + i));
        send_bytes(sockets[i].peer.get(), expected[i]);
    }
    const auto start = Clock::now();
    for (bool echo : {false, true}) {
        for (int i = 0; i < 2; ++i) {
            auto* sqe = ring.entry(i);
            if (echo) io_uring_prep_send(sqe, sockets[i].server.get(), bytes[i].data(), bytes[i].size(), MSG_NOSIGNAL);
            else io_uring_prep_recv(sqe, sockets[i].server.get(), bytes[i].data(), bytes[i].size(), MSG_WAITALL);
            if (!batched || i == 1) ring.submit();
        }
        std::array<bool, 2> seen{};
        for (int i = 0; i < 2; ++i) {
            auto e = ring.next();
            check(e.id < 2 && !seen[e.id], "duplicate or unknown echo completion");
            seen[e.id] = true;
            check(checked(e.result, "echo completion") == static_cast<int>(bytes[0].size()),
                  "fixture requires a complete ready 4 KiB transfer");
        }
    }
    for (int i = 0; i < 2; ++i) verify_delivery(sockets[i].peer.get(), expected[i]);
    return std::chrono::duration<double, std::micro>(Clock::now() - start).count();
}

void batching(Ring& ring) {
    auto listener = network::listen_loopback(0);
    std::array<Connection, 2> sockets{Connection(listener.get()), Connection(listener.get())};
    constexpr int rounds = 32;
    struct Sample { unsigned submits = 0; std::array<double, rounds> latency; };
    std::array<Sample, 2> samples{};
    for (bool batched : {false, true}) echo_round(ring, sockets, batched, 0);
    for (int round = 0; round < rounds; ++round) {
        for (int trial = 0; trial < 2; ++trial) {
            const bool batched = (round + trial) % 2;
            auto& sample = samples[batched];
            auto before = ring.submits;
            sample.latency[round] = echo_round(ring, sockets, batched, round + 1);
            sample.submits += ring.submits - before;
        }
    }
    for (bool batched : {false, true}) {
        auto& sample = samples[batched];
        std::ranges::sort(sample.latency);
        std::printf("%s: %u submit calls for %d SQEs, %zu echoed bytes; ready pair p50 %.1f us, p95 %.1f us\n",
                    batched ? "paired" : "individual", sample.submits, rounds * 4, rounds * 2 * sizeof(Block),
                    sample.latency[15], sample.latency[30]);
    }
}

void fixed_writes(Ring& ring, bool fixed_file) {
    constexpr unsigned iterations = 128, samples = 9;
    using Samples = std::array<double, samples>;
    Descriptor file(sys(::memfd_create("phase6-writes", MFD_CLOEXEC), "memfd_create"));
    sys(::ftruncate(file.get(), iterations * sizeof(Block)), "size file");
    alignas(4096) Block bytes{};
    const int fd = file.get();
    iovec region{bytes.data(), bytes.size()};
    if (fixed_file) capability(io_uring_register_files(&ring.ring, &fd, 1), "register file", true);
    else capability(io_uring_register_buffers(&ring.ring, &region, 1), "register buffer", true);

    auto trial = [&](bool fixed, bool first_use = false) {
        const auto start = Clock::now();
        for (unsigned i = 0; i < iterations; ++i) {
            bytes.fill(static_cast<char>(i + (fixed ? 1 : 0)));
            auto* sqe = ring.entry(1);
            const off_t offset = i * bytes.size();
            if (fixed && !fixed_file) io_uring_prep_write_fixed(sqe, fd, bytes.data(), bytes.size(), offset, 0);
            else io_uring_prep_write(sqe, fixed && fixed_file ? 0 : fd, bytes.data(), bytes.size(), offset);
            if (fixed && fixed_file) sqe->flags |= IOSQE_FIXED_FILE;
            ring.submit();
            auto e = ring.expect(1);
            if (first_use && i == 0) capability(e.result, "fixed-resource write");
            check(checked(e.result, "write") == static_cast<int>(bytes.size()), "short fixture write");
        }
        auto ns = std::chrono::duration<double, std::nano>(Clock::now() - start).count();
        Block actual;
        for (unsigned i = 0; i < iterations; ++i) {
            bytes.fill(static_cast<char>(i + (fixed ? 1 : 0)));
            check(sys(::pread(fd, actual.data(), actual.size(), i * actual.size()), "verify file") ==
                  static_cast<int>(actual.size()) && actual == bytes, "file payload mismatch");
        }
        return ns / iterations;
    };
    trial(false);
    trial(true, true);
    Samples ordinary{}, registered{}, ratios{};
    for (unsigned i = 0; i < samples; ++i) {
        if (i % 2 == 0) { ordinary[i] = trial(false); registered[i] = trial(true); }
        else { registered[i] = trial(true); ordinary[i] = trial(false); }
        ratios[i] = registered[i] / ordinary[i];
    }
    if (fixed_file) checked(io_uring_unregister_files(&ring.ring), "unregister file");
    else checked(io_uring_unregister_buffers(&ring.ring), "unregister buffer");
    std::ranges::sort(ordinary);
    std::ranges::sort(registered);
    std::ranges::sort(ratios);
    std::printf("%s: ordinary %.0f vs fixed %.0f ns/write; paired fixed/ordinary median %.3f (range %.3f..%.3f)\n",
                fixed_file ? "file" : "buffer", ordinary[samples/2], registered[samples/2],
                ratios[samples/2], ratios.front(), ratios.back());
}

void zero_copy_send(Ring& ring) {
    if (auto* probe = io_uring_get_probe_ring(&ring.ring)) {
        std::printf("RECV_ZC opcode advertised: %s; receive data path untested on loopback\n",
                    io_uring_opcode_supported(probe, IORING_OP_RECV_ZC) ? "yes" : "no");
        io_uring_free_probe(probe);
    } else {
        std::puts("RECV_ZC opcode query unavailable");
    }
    auto listener = network::listen_loopback(0);
    Connection socket(listener.get());
    alignas(4096) Block bytes;
    unsigned sends = 0, notifications = 0, copied = 0;
    for (int round = 0; round < 16; ++round) {
        bytes.fill(static_cast<char>(round));
        std::span<const char> remaining(bytes);
        while (!remaining.empty()) {
            io_uring_prep_send_zc(ring.entry(1), socket.server.get(), remaining.data(), remaining.size(),
                                  MSG_NOSIGNAL, IORING_SEND_ZC_REPORT_USAGE);
            ring.submit();
            auto data = ring.expect(1);
            if (sends++ == 0) capability(data.result, "SEND_ZC with usage reporting");
            check(!(data.flags & IORING_CQE_F_NOTIF) && data.result > 0 &&
                  static_cast<unsigned>(data.result) <= remaining.size(), "invalid send result");
            verify_delivery(socket.peer.get(), remaining.first(data.result));
            if (data.flags & IORING_CQE_F_MORE) {
                auto release = ring.expect(1);
                check((release.flags & IORING_CQE_F_NOTIF) && !(release.flags & IORING_CQE_F_MORE),
                      "missing terminal buffer-release notification");
                ++notifications;
                if (static_cast<unsigned>(release.result) & IORING_NOTIF_USAGE_ZC_COPIED) ++copied;
            }
            remaining = remaining.subspan(data.result);
        }
    }
    std::printf("%u send completions, %u release notifications, %u reported copying at least some data; 65536 bytes verified\n",
                sends, notifications, copied);
}
} // namespace

int main(int argc, char** argv) {
    check(argc == 2, "expected a capability name");
    Ring ring;
    const std::string_view name(argv[1]);
    if (name == "multishot-accept") multishot_accept(ring);
    else if (name == "provided-buffers") provided_receive(ring, false);
    else if (name == "multishot-receive") provided_receive(ring, true);
    else if (name == "registered-file") fixed_writes(ring, true);
    else if (name == "registered-buffer") fixed_writes(ring, false);
    else if (name == "batching") batching(ring);
    else if (name == "send-zc") zero_copy_send(ring);
    else check(false, "unknown capability name");
}
