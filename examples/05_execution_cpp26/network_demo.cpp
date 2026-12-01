#include "network.hpp"
#include "network_listener.hpp"

#include <charconv>
#include <string_view>

namespace {
using namespace network;

template<class Sender>
bool drive(Dispatcher& context, Sender sender) {
    Result result;
    auto operation = ex::connect(std::move(sender), Receiver{result});
    ex::start(operation);
    while (context.busy()) {
        if (interrupted) result.stop.request_stop();
        if (auto error = context.step()) {
            result.stop.request_stop();
            if (context.shutdown()) std::terminate();
            throw std::system_error(error, "network dispatcher");
        }
    }
    if (!result.done) throw std::logic_error("group did not complete");
    if (result.error) std::rethrow_exception(result.error);
    return !result.stopped;
}
}

int main(int argc, char** argv) {
    const std::string_view mode = argc > 1 ? argv[1] : "";
    const bool stream = mode == "stream";
    const int required = stream ? 3 : 2;
    if ((!stream && mode != "echo") || argc < required || argc > required + 1) {
        std::fprintf(stderr, "Usage: %s echo [port] | stream NEW_FILE [port]\n", argv[0]);
        return 2;
    }
    unsigned short port = 0;
    if (argc > required) {
        std::string_view text(argv[required]);
        const auto [end, error] = std::from_chars(text.begin(), text.end(), port);
        if (error != std::errc{} || end != text.end()) return 2;
    }

    try {
        install_signals();
        Dispatcher context;
        auto listener = listen_loopback(port);
        Descriptor output(stream ? ::open(argv[2], O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600) : -1);
        if (stream && output.get() < 0) throw std::system_error(errno, std::generic_category(), "open output");
        announce(listener.get());
        if (stream) {
            bool complete = drive(context, worker(context, listener.get(), output.get()));
            if (::close(output.release()) < 0) throw std::system_error(errno, std::generic_category(), "close output");
            return complete ? 0 : 130;
        }
        drive(context, ex::when_all(worker(context, listener.get()), worker(context, listener.get())));
    } catch (const reads::RingInitError& error) {
        std::fprintf(stderr, "%s\n", error.what());
        const auto code = error.code().value();
        return (code == EPERM || code == EACCES || code == ENOSYS || code == ENOTSUP) ? 77 : 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
