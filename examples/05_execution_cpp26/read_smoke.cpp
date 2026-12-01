#include "read_ring.hpp"

#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <memory>
#include <span>
#include <system_error>

namespace ex = stdexec;

namespace {

void require(bool condition) {
    if (!condition) {
        std::abort();
    }
}

using Read = reads::Read<reads::Ring>;
using Context = reads::Context<reads::Ring>;

struct ReadReceiver {
    using receiver_concept = ex::receiver_t;

    void* context;
    void (*on_value)(void*, std::size_t) noexcept;
    void (*on_error)(void*, std::error_code) noexcept;

    void set_stopped() && noexcept { std::abort(); }
    void set_value(std::size_t count) && noexcept { on_value(context, count); }
    void set_error(std::error_code code) && noexcept { on_error(context, code); }
};

using ReadOperation = decltype(ex::connect(std::declval<Read>(), std::declval<ReadReceiver>()));

struct ReadSequence {
    Context& ring;
    int fd;
    std::array<char, 8> buffer{};
    std::unique_ptr<ReadOperation> operation;
    unsigned completions = 0;

    void start(int descriptor, off_t offset) {
        operation.reset(new ReadOperation(ex::connect(
            Read{ring, descriptor, reads::Buffer::borrowed(buffer), offset},
            ReadReceiver{
                this,
                [](void* context, std::size_t count) noexcept {
                    auto& sequence = *static_cast<ReadSequence*>(context);
                    sequence.operation.reset();
                    switch (++sequence.completions) {
                    case 1:
                        require(count == 3);
                        require(sequence.buffer[0] == 'a'
                                && sequence.buffer[1] == 'b' && sequence.buffer[2] == 'c');
                        sequence.start(sequence.fd, 3);
                        return;
                    case 2:
                        require(count == 0);
                        sequence.start(-1, 0);
                        return;
                    default:
                        std::abort();
                    }
                },
                [](void* context, std::error_code error) noexcept {
                    auto& sequence = *static_cast<ReadSequence*>(context);
                    sequence.operation.reset();
                    require(++sequence.completions == 3);
                    require(error == std::errc::bad_file_descriptor);
                }
            })));
        ex::start(*operation);
    }
};

} // namespace

int main() {
    try {
        Context ring;
        char path[] = "/tmp/io-uring-read-smoke.XXXXXX";
        const int fd = mkstemp(path);
        require(fd >= 0);
        require(unlink(path) == 0);
        require(write(fd, "abc", 3) == 3);
        ReadSequence sequence{ring, fd, {}, {}, 0};
        sequence.start(fd, 0);
        require(!ring.run());
        require(sequence.completions == 3 && !sequence.operation);
        require(close(fd) == 0);
    } catch (const std::system_error& error) {
        if (error.code() == std::errc::operation_not_permitted ||
            error.code() == std::errc::function_not_supported ||
            error.code() == std::errc::operation_not_supported) {
            return 77;
        }
        throw;
    }
}
