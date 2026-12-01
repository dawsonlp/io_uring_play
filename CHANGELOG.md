# Release history

## 0.1.0 — 2026-11-30

First tagged source release of the io_uring learning project.

- The C++23 coroutine runtime provides the working TCP echo reference, with tests for partial I/O, descriptor lifetime, cancellation, and shutdown.
- The C++26 experiment implements single-shot I/O senders, composes cancellable operations, and demonstrates bounded TCP echo and file streaming. Its Meson suite includes live kernel tests and scripted completion-order tests.
- A two-client loopback evaluation compares direct liburing, C++23 coroutines, and C++26 senders under paired and uneven arrivals. The project retains immediate submission as the sender default and uses sender composition selectively. The [evaluation](examples/05_execution_cpp26/ARCHITECTURAL_EVALUATION.md) includes raw results and reproduction instructions.

The examples require Linux and liburing. The C++26 build also needs Meson, Ninja, a C++26 compiler, and the pinned NVIDIA stdexec dependency. See the [build guide](readme.md#quick-start) and [C++26 instructions](examples/05_execution_cpp26/README.md#build-and-test). Minimum supported kernel and toolchain versions remain open on the [C++23 roadmap](examples/04a_coroutine_io_cpp23/ARCHITECTURAL_CODE_QUALITY_CHECKLIST.md).

**Release verification.** On Linux 7.3.0-10-generic with liburing 2.15, both introductory file-read examples ran, all 23 C++26 experiment tests passed, and the C++23 release, debug, AddressSanitizer, and UndefinedBehaviorSanitizer configurations passed with zero integration skips.

**Known limitation.** The historical C++20 example (`04_coroutine_io`) fails to build from the source archive because it references a missing `core/result.hpp` header. Use the [C++23 runtime](examples/04a_coroutine_io_cpp23/) for a runnable coroutine echo server.
