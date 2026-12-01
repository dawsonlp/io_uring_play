# Phase 7 architectural decision

**Decision: adapt the C++26 sender model selectively.** Use a sender for a single I/O operation, sequential `co_await` for dependent work, and `when_all` for a bounded group that must cancel and join its children. Keep the existing C++23 runtime as the working reference for the echo server and direct liburing as the measurement control. The experiment supports those composition and lifetime choices. A repository-wide migration would need evidence from the intended deployment workload.

**Keep immediate submission as the C++26 default.** Opportunistic batching cut paired submit calls by 26%, from 8,194 to a median of 6,081.5. Median paired throughput rose from 284 to 286 MiB/s. With reply-dependent arrivals the batch saved one submit over 4,096 frames and throughput fell from 216 to 212 MiB/s. The extra queued state and retry contract buy little on this workload. The alternative backend remains available in the evaluation executable. [Batch implementation](batched_ring.hpp)

## Comparable TCP results

Each trial echoes 4,096 verified 4 KiB payloads over two established loopback connections, with one ring and at most two user operations outstanding. **Paired** clients send both requests before reading replies. **Uneven** clients wait for the first reply before sending the second request, so an implementation that waits to fill a batch would stall. The clients alternate which connection goes first.

Each cell is the median across eight serial release trials. Round latency covers two requests, from the first send to verification of both replies. Throughput counts payload once. CPU is owner-thread CPU per echoed frame. The final two columns are per-trial counts. [Raw measurements](evaluation_results.csv) · [Common fixture](evaluation.hpp)

| Arrivals | Implementation | p50 µs | p95 µs | MiB/s | CPU µs/frame | Scalar new | Nonempty submits |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Paired | Direct liburing | 23.70 | 25.59 | 329.0 | 8.35 | 0 | 8,194 |
| Paired | C++23 coroutines | 24.76 | 26.23 | 313.1 | 9.12 | 20,493 | 6,139.5 |
| Paired | C++26 immediate | 27.38 | 29.30 | 284.1 | 10.88 | 4 | 8,194 |
| Paired | C++26 opportunistic | 27.05 | 28.52 | 285.9 | 10.86 | 4 | 6,081.5 |
| Uneven | Direct liburing | 33.30 | 36.33 | 231.0 | 9.72 | 0 | 8,194 |
| Uneven | C++23 coroutines | 34.34 | 37.57 | 224.4 | 10.74 | 20,493 | 8,193 |
| Uneven | C++26 immediate | 35.54 | 39.13 | 216.0 | 12.67 | 4 | 8,194 |
| Uneven | C++26 opportunistic | 36.10 | 39.44 | 212.3 | 12.68 | 4 | 8,193 |

Direct liburing had the lowest median owner CPU cost and highest median throughput in both profiles. The C++23 runtime came closest. The C++26 sender made very few scalar allocations, yet spent more owner CPU per frame. Its descriptor duplication, retained storage, coroutine machinery, and timed waits are all included. This comparison cannot attribute the difference to any one of them.

Phase 6 placed both requests in the sockets before the owner started its timed interval. That fixture halved submit calls. Here, clients run concurrently with the owner and even paired requests can arrive in different dispatch turns. Batching consumes already-visible completions, stages their continuations, and flushes before blocking. It sets no delay to collect a second request. [Phase 6 control](KERNEL_CAPABILITIES.md)

## Correctness, ownership, and implementation cost

| Architecture | Application code and guarantees | Where the complexity goes |
| --- | --- | --- |
| Direct liburing | Two fixed buffers, caller-owned sockets, an explicit receive/send state and offset per connection. The loop advances a partial send by its completion count. The fixture verifies byte identity and drives the loop through both peer EOFs. | The application routes every completion, advances partial sends and tracks termination. This reference aborts on unexpected I/O errors. It provides no reusable cancellation or early-destruction API. [Direct reference](evaluation_cpp26.cpp) |
| C++23 coroutines | Two spawned roots use `receive` and `send_all`, check `expected` results, and retain each buffer in its coroutine frame. The TCP stream and awaitables share descriptor ownership. | The executor owns tasks and operation states, routes completions through maps and uses an eventfd for cross-thread stop. Its normal run loop can submit several ready operations together. A scoped group in Phase 4 required two child results, an explicit stop request and error precedence in the caller. [C++23 workload](evaluation_cpp23.cpp) · [Composition comparison](COMPOSITION.md) |
| C++26 senders | Both variants run the Phase 5 transfer coroutine and join the pair with `when_all`. The read sender also supports explicit borrowed or retained storage. Each admitted transfer duplicates the descriptor, permitting the caller to release its original earlier. | The context owns bounded slots, separate target/cancel identities, and the lifetime of kernel-visible resources through receiver delivery. A suspended operation can detach its receiver. Those rules need implementation and tests even when the application-level join is one expression. [Transfer loop](network.hpp) · [Context](read_context.hpp) |
| C++26 batching | The same sender, receivers, buffers and worker bound apply. A stop before publication can complete locally. Once SQEs are published, slots remain live through kernel completion. | The backend also tracks staged targets, cancels, local stop completions and the published suffix of a partial submit. A flush failure reaches the driver. Retry or shutdown must account for the outstanding entries before their resources can be released. Immediate submission can deliver a target submission error inline. [Lifecycle tests](read_lifecycle.cpp) |

The batch tests force Linux to consume exactly the first of two published entries and then fail the next submission. They exercise retrying the remaining read, requesting shutdown with the read prefix in flight, and retrying the suffix of a cancellation batch. They also stop a read before publication, check that its pipe byte remains available, and let its sibling finish. The earlier phase tests cover cancellation completion order, resource release, partial output, and controlled TCP shutdown. The timing fixture exercises successful echo and EOF. [Lifecycle evidence](read_lifecycle.cpp) · [TCP and streaming evidence](NETWORK.md)

## Scope and reproduction

Measured on 2026-11-29, Linux 7.3.0-10-generic, liburing 2.15, Intel Core i9-12900H, GCC 16.2, `-O3` and `NDEBUG` for all four configurations. The runner warms each configuration in a separate process, then rotates the starting position of eight engine/profile combinations over eight trials. Each measured process uses fresh connections. Payload checks stay enabled in release builds.

The counters cover ordinary scalar `operator new` and nonempty `io_uring_submit` calls made by the executable on the owner thread. The CPU interval includes task startup, handling both EOFs and returning from the driver. Ring creation, connection establishment, client CPU, executor destruction and asynchronous kernel-worker CPU are outside it. The direct and C++26 rings have two SQ entries. C++23 uses its eight-entry configuration with an executor wake request. CPU affinity and frequency were unmanaged. These figures describe closed-loop loopback echo with two clients. They do not establish performance on a physical NIC, under overload, or for durable storage.

From this directory on a Linux host permitting rings and loopback sockets:

```sh
CXX=g++-16 meson setup build-evaluation --buildtype=release -Db_ndebug=true
meson compile -C build-evaluation evaluation_cpp23 evaluation_cpp26 read_lifecycle
meson test -C build-evaluation --no-rebuild --suite phase7 --print-errorlogs
meson test -C build-evaluation --no-rebuild 'kernel read lifecycle' --print-errorlogs
python3 run_evaluation.py build-evaluation > /tmp/io_uring_evaluation.csv
```

The complete 23-test experiment suite passed under GCC 16.2, Clang 22.1.8, and Clang with AddressSanitizer and UndefinedBehaviorSanitizer. [Measurement runner](run_evaluation.py)
