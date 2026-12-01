# C++26 Completion-Oriented Execution Experiment

**Phase 7 is complete.** The architectural decision is to use senders selectively for composition and retain immediate submission as the default. The comparison includes direct liburing, the C++23 runtime, and both C++26 submission policies under paired and uneven TCP arrivals. [Decision, measurements and reproduction](ARCHITECTURAL_EVALUATION.md) · [Kernel capabilities](KERNEL_CAPABILITIES.md) · [Network examples](NETWORK.md)

This directory contains an independent experiment with C++26 `std::execution` (initially NVIDIA `stdexec`) and Linux `io_uring`. The aim is to compare a sender/receiver completion model against direct `liburing` and the existing `../04a_coroutine_io_cpp23/` coroutine runtime—not to replace that tested baseline.

See [the project proposal](../../EXECUTION_MODEL_PROPOSAL.md) for hypotheses, architectural invariants, phases, and evaluation criteria.

## Where work will happen

The repository may be edited and coordinated from a **personal MacBook Air**. That Mac is **not** the Linux target and cannot validate Linux `io_uring` behavior.

Implementation, builds, and tests use a separate **Ubuntu 26.10 / Linux 7.3 x86-64 Dell Precision 5570**. Its toolchain includes GCC 16.2, Clang 22.1.8, and liburing 2.15.

## C++23 baseline

On 2026-11-20, `make -C examples/04a_coroutine_io_cpp23 -j4 matrix` passed on Linux 7.3.0-10-generic with liburing 2.15 and the baseline Makefile's default GCC 15.3. The matrix covers release, debug, AddressSanitizer, and UndefinedBehaviorSanitizer. Ring creation returned `EPERM` in the sandbox. Run the integration tests outside that sandbox to reproduce the baseline with kernel I/O enabled.

Meson 1.10.1 and Ninja 1.13.2 built and ran both experiment tests with GCC 16.2 and Clang 22.1.8. The file-read test ran with kernel access outside the sandbox.

## Build and test

Run from this directory. The first setup fetches the exact NVIDIA `stdexec` commit in `subprojects/stdexec.wrap` and requires access to GitHub.

```sh
CXX=g++-16 meson setup build-gcc
meson test -C build-gcc --print-errorlogs
CXX=clang++-22 meson setup build-clang
meson test -C build-clang --print-errorlogs
```

`execution_smoke` uses NVIDIA's implementation of sender/receiver operations, composition, scheduling, and coroutine interop. It verifies inline completion that destroys the operation state, a continuation that explicitly moves to a worker thread, and a scheduler honoring a pre-requested stop. The pinned revision's upstream `examples/io_uring.cpp` also ran successfully with both compilers. That example exercises the experimental `exec::io_uring_context` timer scheduler.

## Single-shot read contract

`Read` delivers a byte count (including zero for EOF), a system error, or a stopped completion. One owner thread starts operations, drives the context, invokes receivers, and destroys connected operations. A stop source can request cancellation from another thread. While a read is pending, the owner rechecks the receiver's stop token between timed CQ waits of up to 10 ms. This experiment requires kernel support for `IORING_FEAT_EXT_ARG`.

| Resource | Lifetime |
| --- | --- |
| Descriptor | Keep the original open through `start()`. On admission, the context duplicates it with `F_DUPFD_CLOEXEC`. Closing or reusing the original number after start is safe. |
| Borrowed buffer | Keep the span's storage stable until receiver completion. If the connected operation is destroyed early, keep the storage alive until the context drains. |
| Owned buffer | Pass a non-null shared pointer to a fixed-size byte array via `Buffer::owned`. The context retains it through delivery. Keep a separate shared pointer to inspect the bytes afterward. |
| Receiver and frame | A connected read has a stable address. Destroying this specific operation on the owner thread detaches its receiver. The owner requests cancellation on its next drive and drains without invoking the destroyed receiver. A frame that can be destroyed while suspended must use retained or independently lived storage. |
| Read and cancel identities | The single-slot read experiment admits one read. The read and cancellation use distinct identities, both reserved until their CQEs retire. A second read during this interval receives `EBUSY`. |

A pre-requested stop completes inline. Once submitted, a successful read delivers its actual byte count even if stop raced it. A target reporting `-ECANCELED` delivers stopped only when this context's cancellation CQE confirms a match. If the target arrives first, delivery waits for that confirmation. A cancel result of `-ENOENT` or `-EALREADY` leaves the target responsible for its own outcome. The dispatcher retires each CQE before calling the receiver. The receiver may destroy the connected operation and start another read inline when the slot is free. The context retains the duplicate descriptor and buffer through the callback, then releases them even if a late cancel CQE still occupies the slot.

### Submission and shutdown

An unavailable SQ entry yields `ENOBUFS`. Each submission issues one SQE on a private ring with SQ polling disabled. If a read submission fails with its SQE still unconsumed, the backend closes the idle ring to discard the staged read, reports the submission error, and rejects later reads with `ESHUTDOWN`. If a cancellation submission fails, the target remains live. The next drive retries the cancellation. The two-slot networking configuration also allows a sibling to keep running after an unconsumed target submission fails. An unexpected cancellation CQE error or wait error is returned by the driver. Callers can inspect the error and retry with the resources still held for outstanding work.

`shutdown()` closes admission before requesting cancellation and draining both identities. It can be called again after a driver error. The destructor attempts shutdown if work remains. If that drain fails, it terminates the process to prevent reclamation of memory the kernel may still access. Use explicit shutdown to handle errors. Keep the context alive through all active calls into it.

### Verification

`read_smoke` checks known file contents, EOF, bad descriptors, and immediate follow-up reads from a receiver that destroys its own operation. `read_lifecycle` scripts both CQE orders and checks exactly-once delivery, reservation of both identities, resource release, interrupted waits, SQ exhaustion, shutdown errors, and suspended frame destruction. Its `--kernel` mode uses pipes to verify descriptor-number reuse, cross-thread cancellation, and frame destruction with an outstanding read. It also forces a real submission syscall to fail after liburing publishes the SQ entry and checks the read and cancellation recovery paths.

At the end of Phase 3 all four then-current Meson tests passed with kernel access on Linux 7.3.0-10-generic and liburing 2.15 under GCC 16.2, Clang 22.1.8, and Clang with combined AddressSanitizer and UndefinedBehaviorSanitizer. A denied or unavailable ring produces a skip for the two live tests. To reproduce the sanitizer run from this directory, use a Linux session that permits ring creation.

```sh
CXX=clang++-22 meson setup build-sanitize -Db_sanitize=address,undefined \
    -Db_lundef=false -Dcpp_args=-fno-sanitize-recover=all
meson test -C build-sanitize --print-errorlogs
```
