# Phase 4 read composition

Use sequential coroutine syntax for dependent reads and `when_all` for the bounded pair. Both C++26 forms preserved the C++23 workload outcomes. The clearest improvement was at the concurrent call site. One `when_all` expresses the join, requests stop on sibling failure, and delivers one group result. The C++23 caller had to implement those three steps.

**Decision for Phase 5.** Proceed to a bounded TCP echo comparison. Use one ring per executor and give each outstanding operation its own read or network-operation identity and cancellation identity. The two-ring driver used here can spend a 10 ms wait on a blocked branch while its sibling is ready. A shared-ring dispatcher addresses that specific cost and must preserve the Phase 3 cancellation and submission-failure guarantees with a sibling in flight. Evaluate bounded socket-to-file streaming after echo demonstrates partial progress and controlled shutdown on that dispatcher.

## What ran

The same fixture holds two three-byte buffers and keeps their addresses and the original descriptors valid until the group completes and the driver drains. It uses a fresh executor or set of contexts for each group, giving both workloads the same cancellation scope. All application observations run on the owner thread. Kernel workers can perform I/O independently. [Shared cases and assertions](composition_cases.hpp)

| Workload | Cases and observations |
| --- | --- |
| Two dependent reads | The first byte count sets the second file offset. A one-byte pipe read makes the next file read return `bcd`. The suite also checks a short final read, EOF as a zero-byte value, an I/O error at either step, and stop while either step is blocked. First-step failure or stop suppresses the second read. |
| Two concurrent reads | Both reads start before the owner drives the C++26 rings. In the reverse-order case both runtimes submit two reads to empty pipes. The fixture releases the right pipe and waits for its byte to arrive before releasing the left. The suite also checks file data and EOF, sibling failure with a blocked read, stop with both blocked, and stop after one branch has already delivered a byte. |

### Propagation and ownership

| Form | Value, error, and stop |
| --- | --- |
| C++26 dependent senders | `let_value` constructs the second read using the first count. Errors and stopped completions bypass that continuation. |
| C++26 dependent coroutine | Two `co_await` expressions consume the same read sender. A read error travels through the task's exception channel as a `system_error`. The outer receiver recovers the error code. The task propagates a stopped completion directly. |
| C++23 dependent coroutine | Each `ReadAwaitable` produces `expected<size_t, Error>`. The caller checks each result and returns early, mapping `Cancelled` to the group's stopped outcome. |
| C++26 pair | `when_all` joins in argument order and handles sibling stop. An error wins over a canceled sibling. Successful work already performed remains visible in the caller's buffer. |
| C++23 pair | The caller spawns two root tasks, requests executor stop on a child's I/O error, drives both roots to completion, then combines their outcomes with error taking precedence over stopped. The dedicated executor confines that stop to this pair. |

The compared callers borrow both buffers. The C++26 sender also duplicates and later closes one descriptor per admitted read, allowing the caller to release the original earlier. It supports shared ownership of a fixed-size buffer as a separate option. The C++23 raw file awaitable borrows the descriptor. Its error type classifies the tested bad-access error as `IoError` with the system message, while the C++26 sender retains the `EBADF` error code. The tests check each native representation before comparing group outcomes. [C++26 workloads](composition_cpp26.cpp) · [C++23 workloads](composition_cpp23.cpp)

### Costs observed

The table shows calls to ordinary scalar C++ `operator new` emitted by the test executables on the successful two-read file workload. Counting starts after fixture and ring/executor construction, before task or sender construction, and ends after the owner has driven the workload to completion. The linked probe counts calls on the owner thread. Kernel memory, descriptor duplication, other allocator entry points, and allocations internal to shared libraries are outside its scope. [Allocation probe](composition_allocations.cpp)

| Form | Scalar new calls | Rings | Observed thread hops |
| --- | ---: | ---: | ---: |
| C++26 dependent, `let_value` | 0 | 1 | 0 |
| C++26 dependent, `co_await` | 1 | 1 | 0 |
| C++23 dependent, `co_await` | 7 | 1 | 0 |
| C++26 pair, `when_all` | 0 | 2 | 0 |
| C++23 pair, two roots | 9 | 1 | 0 |

The sender graph has inline operation storage. The C++26 coroutine adds a frame. The C++23 runtime owns root tasks in a list and tracks allocated operation states in a map. Its pair shares one ring, while the C++26 pair uses two existing single-slot contexts driven on one thread. The C++23 fixture uses nonblocking `run_once()` to inject stop or data at known suspension points. These driver differences limit conclusions about latency, CPU use, and throughput.

## Reproduce

From this directory, use the Meson build instructions in the [experiment README](README.md#build-and-test). The comparison builds the existing C++23 runtime sources in C++23 mode. Run on Linux with ring creation enabled. A skipped kernel test provides no comparison result.

```sh
meson test -C build-gcc --verbose 'C++26 read composition' 'C++23 read composition'
meson test -C build-sanitize --repeat 20 'C++26 read composition' 'C++23 read composition'
```

On Linux 7.3.0-10-generic with liburing 2.15, all six Meson tests passed under GCC 16.2, Clang 22.1.8, and Clang with AddressSanitizer and UndefinedBehaviorSanitizer. All three debug builds produced the counts above. The two composition tests also passed 20 repetitions each in the sanitizer build.
