# Historical C++20 coroutine example

**Use the [C++23 runtime](../04a_coroutine_io_cpp23/) for new coroutine work.**
This earlier implementation is kept for readers who want to study lazy C++20
tasks, a custom result type, and the path from an io_uring completion back to
a suspended coroutine. The C++23 runtime provides cancellation, controlled
shutdown, and broader ownership and failure-path coverage.

## Build and test

From this directory on Linux, with GNU Make, a C++20 compiler, and the liburing
development headers and library installed, run:

```sh
make -j4
make test
./examples/echo_server 8080
```

The server echoes TCP data until the client closes its write side. Ctrl+C or
SIGTERM terminates the example process. Port zero requests an available port,
which the server prints after binding.

The four tests build from source. They check result and error handling, nested
task execution, a live ring completion, and the executor with both a full
submission queue and a loopback echo connection. On a host that denies ring
creation or lacks the syscall, the two kernel tests print their skip reason.
A full run reports `4 passed, 0 skipped`.

To test a different build configuration:

```sh
make -j4 MODE=debug test
make -j4 MODE=asan test
make -j4 MODE=ubsan test
```

## Ownership and shutdown

Drive the executor on one thread and keep it at a stable address after handing
out references. It owns spawned tasks across suspension. Callers keep descriptors
and buffers valid until completion. A send or receive can complete with a partial
byte count. The echo example loops over the remaining bytes on send.

Use `run()` to finish pending work, or keep calling `run_once()` while it
reports work. The executor has no cancellation API. Destroying it with pending
kernel operations terminates the process to protect live coroutine frames.

[Echo server source](examples/echo_server.cpp) · [Historical design notes](DESIGN.md)
