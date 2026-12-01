#include "evaluation.hpp"
#include "batched_ring.hpp"
#include "network.hpp"

namespace {
using namespace evaluation;

// Direct, single-shot reference. The fixture keeps the descriptors alive and
// the two stack buffers stay stable until both EOF completions have arrived.
struct Direct {
    io_uring ring{};
    Direct() { require(io_uring_queue_init(2, &ring, 0) == 0, "direct ring creation"); }
    ~Direct() { io_uring_queue_exit(&ring); }
    Direct(const Direct&) = delete;

    void run(std::array<Connection, 2>& connections) {
        struct Slot { Block bytes; std::size_t offset = 0, length = 0; };
        std::array<Slot, 2> slots{};
        auto submit = [&](std::size_t i) {
            auto& slot = slots[i];
            auto* sqe = io_uring_get_sqe(&ring);
            require(sqe, "direct SQ full");
            int fd = connections[i].server.get();
            if (slot.length) io_uring_prep_send(sqe, fd, slot.bytes.data() + slot.offset,
                                                slot.length - slot.offset, MSG_NOSIGNAL);
            else io_uring_prep_recv(sqe, fd, slot.bytes.data(), slot.bytes.size(), 0);
            io_uring_sqe_set_data64(sqe, i);
            while (io_uring_sq_ready(&ring)) {
                int rc = io_uring_submit(&ring);
                require(rc > 0 || rc == -EINTR, "direct submission failed");
            }
        };
        submit(0);
        submit(1);
        unsigned active = 2;
        while (active) {
            io_uring_cqe* cqe;
            int rc = io_uring_wait_cqe(&ring, &cqe);
            if (rc == -EINTR) continue;
            require(rc == 0, "direct CQ wait");
            auto i = io_uring_cqe_get_data64(cqe);
            int n = cqe->res;
            io_uring_cqe_seen(&ring, cqe);
            require(i < slots.size() && n >= 0, "direct completion");
            auto& slot = slots[i];
            if (slot.length) {
                require(n > 0 && static_cast<unsigned>(n) <= slot.length - slot.offset, "send progress");
                slot.offset += n;
                if (slot.offset == slot.length) slot.offset = slot.length = 0;
            } else if (n == 0) {
                --active;
                continue;
            } else {
                slot.length = n;
            }
            submit(i);
        }
    }
};

template<class Ring>
void senders(const Work& work) {
    reads::Context<Ring, 2> ctx;
    work.run([&](auto& connections) {
        network::Result result;
        auto group = stdexec::when_all(network::transfer(ctx, connections[0].server.get()),
                                       network::transfer(ctx, connections[1].server.get()));
        auto op = stdexec::connect(std::move(group), network::Receiver{result});
        stdexec::start(op);
        require(!ctx.run() && result.done && !result.stopped && !result.error, "sender group failed");
    });
}
}

int main(int argc, char** argv) {
    evaluation::Work work(argc, argv);
    if (int gate = evaluation::kernel_gate()) return gate;
    if (work.engine == "direct") {
        Direct direct;
        work.run([&](auto& sockets) { direct.run(sockets); });
    } else if (work.engine == "sender") senders<reads::Ring>(work);
    else if (work.engine == "batched") senders<reads::BatchedRing>(work);
    else evaluation::require(false, "unknown engine");
}
