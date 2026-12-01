#include "network.hpp"
#include "composition_cases.hpp"

#include <cstring>

namespace {
using namespace network;
using comparison::check;
using reads::Completion;
using reads::Id;

// Hold completions until the test releases them. Inspect the same spans and
// file offsets passed to the production backend.
struct Script {
    Kind kind{};
    std::span<char> bytes;
    off_t offset{};
    int submissions = 0;
    int cancels = 0;
    std::optional<Completion> ready;

    int submit(std::size_t slot, Kind what, int, std::span<char> buffer, off_t position) {
        check(slot == 0);
        kind = what;
        bytes = buffer;
        offset = position;
        ++submissions;
        return 0;
    }
    int cancel(std::size_t slot) {
        check(slot == 0);
        ++cancels;
        return 0;
    }
    int wait(Completion& completion) {
        if (!ready) return -ETIME;
        completion = *ready;
        ready.reset();
        return 0;
    }
};

enum class End { eof, zero, error, stop };

void exercise(bool file, End end) {
    comparison::Pipe pipe;
    Script script;
    reads::Context<Script&, 2> context(script);
    Result result;
    auto op = ex::connect(transfer(context, pipe.ends[0], file ? pipe.ends[1] : -1), Receiver{result});
    ex::start(op);
    auto complete = [&](int count, Id id = Id::target) {
        script.ready = Completion{id, count};
        check(!context.step());
    };
    check(script.kind == Kind::receive && script.bytes.size() == chunk_size);
    char* original = script.bytes.data();
    std::memcpy(original, "abcdefg", 7);
    complete(7);
    const auto sink = file ? Kind::write : Kind::send;
    check(script.kind == sink && script.bytes.size() == 7 && script.offset == 0);
    complete(2);
    check(script.kind == sink && script.bytes.data() == original + 2 && script.bytes.size() == 5);
    check(script.offset == (file ? 2 : 0));
    // A stalled sink retains the suffix in place and prevents another receive.
    check(!context.step() && script.submissions == 3 && !result.done);
    check(std::string_view(script.bytes.data(), 5) == "cdefg");
    switch (end) {
    case End::eof:
        complete(5);
        check(script.kind == Kind::receive && script.bytes.data() == original);
        *original = 'x';
        complete(1);
        check(script.kind == sink && script.offset == (file ? 7 : 0) && script.bytes.size() == 1);
        complete(1);
        complete(0);
        break;
    case End::zero: complete(0); break;
    case End::error: complete(-ENOSPC); break;
    case End::stop:
        result.stop.request_stop();
        complete(0, Id::cancel);
        complete(-ECANCELED);
        check(script.cancels == 1);
        break;
    }
    check(result.done && !context.busy() && result.stopped == (end == End::stop));
    if (end == End::error || end == End::zero) {
        check(bool(result.error));
        try { std::rethrow_exception(result.error); }
        catch (const std::system_error& error) { check(error.code().value() == (end == End::zero ? EIO : ENOSPC)); }
    } else check(!result.error);
}
}

int main() {
    for (bool file : {false, true})
        for (auto end : {End::eof, End::zero, End::error, End::stop})
            exercise(file, end);
}
