#pragma once

#include <unistd.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <span>
#include <string_view>
#include <thread>

namespace comparison {

inline void check(bool condition, std::source_location loc = std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr, "%s:%u: check failed in %s\n", loc.file_name(), loc.line(), loc.function_name());
        std::abort();
    }
}

enum class Case {
    file, eof, short_first, first_error, second_error, stop_first, stop_second,
    reverse, sibling_error, partial_stop
};
enum class Outcome { pending, value, error, stopped };

struct Pipe {
    int ends[2];
    Pipe() { check(::pipe(ends) == 0); }
    Pipe(const Pipe&) = delete;
    ~Pipe() { ::close(ends[0]); ::close(ends[1]); }
    void send(char c) { check(::write(ends[1], &c, 1) == 1); }
};

// The caller retains the buffers and descriptors through group completion and
// drain. Regular-file reads use explicit offsets.
struct Work {
    explicit Work(Case which, bool concurrent) : scenario(which), pair(concurrent) {
        char path[] = "/tmp/composition.XXXXXX";
        file = ::mkstemp(path);
        check(file >= 0 && ::unlink(path) == 0 && ::write(file, "abcde", 5) == 5);
        fd = {file, file};
        switch (scenario) {
        case Case::file:
            break;
        case Case::eof:
            check(::ftruncate(file, 2) == 0);
            break;
        case Case::short_first:
            fd[0] = pipes[0].ends[0];
            pipes[0].send('H');
            break;
        case Case::first_error:
            fd[0] = pipes[0].ends[1];
            break;
        case Case::second_error:
            fd[1] = pipes[1].ends[1];
            break;
        case Case::stop_first:
            fd[0] = pipes[0].ends[0];
            if (pair) fd[1] = pipes[1].ends[0];
            break;
        case Case::stop_second:
            fd[1] = pipes[1].ends[0];
            break;
        case Case::reverse:
        case Case::partial_stop:
            fd = {pipes[0].ends[0], pipes[1].ends[0]};
            break;
        case Case::sibling_error:
            fd = {pipes[0].ends[0], pipes[1].ends[1]};
            break;
        }
    }
    Work(const Work&) = delete;
    ~Work() { ::close(file); }

    off_t offset(int branch, std::size_t first_count) const {
        if (fd[branch] != file) return -1;
        return branch == 0 ? 0 : static_cast<off_t>(first_count);
    }
    void started(int branch) {
        check(owner == std::this_thread::get_id() && !starts[branch]);
        starts[branch] = true;
    }
    void received(int branch, std::size_t count) {
        check(owner == std::this_thread::get_id() && !values[branch]);
        values[branch] = true;
        counts[branch] = count;
    }
    // Called between owner-thread dispatches. Reverse order requires branch 1
    // to make progress while branch 0 is still blocked in the kernel.
    template<class Stop>
    void intervene(Stop stop) {
        if ((scenario == Case::reverse || scenario == Case::partial_stop) && starts[0] && starts[1]) {
            if (!released_second) { pipes[1].send('R'); released_second = true; }
            if (scenario == Case::reverse && values[1] && !released_first) {
                check(!values[0]);
                pipes[0].send('L');
                released_first = true;
            }
        }
        if (!stop_sent && ((scenario == Case::stop_first && starts[0] && (!pair || starts[1])) ||
                           (scenario == Case::stop_second && starts[1]) ||
                           (scenario == Case::partial_stop && values[1]))) {
            stop_sent = true;
            stop();
        }
    }
    void verify(Outcome result) const {
        check(starts[0] == 1);
        check(starts[1] == (pair || (scenario != Case::first_error && scenario != Case::stop_first)));
        switch (scenario) {
        case Case::file:
            check(result == Outcome::value && counts[0] == 3 && counts[1] == 2);
            check(std::string_view(bytes[0].data(), 3) == "abc" && std::string_view(bytes[1].data(), 2) == "de");
            break;
        case Case::short_first:
            check(result == Outcome::value && counts[0] == 1 && counts[1] == 3);
            check(bytes[0][0] == 'H' && std::string_view(bytes[1].data(), 3) == "bcd");
            break;
        case Case::partial_stop:
            check(result == Outcome::stopped && stop_sent && !values[0]);
            check(values[1] && counts[1] == 1 && bytes[1][0] == 'R');
            break;
        case Case::eof:
            check(result == Outcome::value && counts[0] == 2 && values[1] && counts[1] == 0);
            check(std::string_view(bytes[0].data(), 2) == "ab");
            break;
        case Case::first_error:
        case Case::second_error:
        case Case::sibling_error:
            check(result == Outcome::error);
            if (scenario == Case::second_error && !pair) check(counts[0] == 3);
            if (scenario == Case::sibling_error) check(!values[0] && !values[1]);
            break;
        case Case::stop_first:
        case Case::stop_second:
            check(result == Outcome::stopped && stop_sent);
            if (scenario == Case::stop_second) check(counts[0] == 3);
            else check(!values[0] && !values[1]);
            break;
        case Case::reverse:
            check(result == Outcome::value && released_first && counts[0] == 1 && counts[1] == 1);
            check(bytes[0][0] == 'L' && bytes[1][0] == 'R');
            break;
        }
    }

    Case scenario;
    bool pair;
    int file;
    Pipe pipes[2];
    std::array<int, 2> fd{};
    std::array<std::array<char, 3>, 2> bytes{};
    std::array<bool, 2> starts{};
    std::array<bool, 2> values{};
    std::array<std::size_t, 2> counts{};
    std::thread::id owner = std::this_thread::get_id();
    bool stop_sent = false, released_first = false, released_second = false;
};

constexpr std::array dependent_cases{Case::file, Case::eof, Case::short_first, Case::first_error, Case::second_error,
                                     Case::stop_first, Case::stop_second};
constexpr std::array pair_cases{Case::file, Case::eof, Case::reverse, Case::sibling_error, Case::stop_first, Case::partial_stop};

std::size_t allocation_calls() noexcept;

} // namespace comparison
