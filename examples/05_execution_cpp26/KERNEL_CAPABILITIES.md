# Phase 6 kernel capability results

**Carry opportunistic submission batching into the Phase 7 comparison.** When both echo connections had data ready, submitting the two receives together and the two replies together cut submit calls from 128 to 64 for the same 256 KiB of verified echoes. Keep immediate submission as the control. The open question is how often independent work is ready together in the sender runtime, particularly when one client is slow.

Seven direct `liburing` probes ran on Linux 7.3.0-10-generic, x86-64, with liburing 2.15 on 2026-11-28. Each ran in a separate process with a private ring. The probes exercise the TCP and file operations used by Phase 5. The Phase 5 dispatcher remains the single-shot implementation used in the comparison. [Probe source](kernel_features.cpp) · [Phase 5 workloads](NETWORK.md)

| Candidate | Observed on the target | Decision |
| --- | --- | --- |
| Multishot accept and receive | One accept request yielded two connected sockets. One receive request yielded three separately verified TCP bytes. Both requests stayed live across shots and produced a terminal completion when canceled. The cancellation request also completed. | Defer integration. The two-worker server posts accepts only when a worker is free. A persistent accept needs a policy for sockets accepted after both workers fill. Persistent receive also needs to pause or account for new input while a sink holds the previous chunk. |
| Provided buffer rings | A two-entry pool delivered the correct buffer IDs. A buffer held by the consumer kept its contents across the next delivery. With both buffers held, a single-shot receive returned `ENOBUFS`. Returning one buffer and rearming delivered the pending TCP byte into that buffer. | Defer for the current workload. Phase 5 already bounds application payloads to one 4 KiB chunk per worker. The pool adds lease, exhaustion, and rearm handling. Reconsider it together with a workload that benefits from multishot receive. |
| Registered files and buffers | The kernel accepted both registrations, completed fixed-resource writes, and released both registrations. Across five runs, median fixed/ordinary time ratios ranged from 0.993 to 1.016 for a file and from 0.993 to 1.027 for a buffer. | Defer both. Neither produced a repeatable time saving for the 4 KiB sink. Registration introduces a file-table or pinned-memory lifetime spanning multiple operations. |
| Submission batching | Each mode echoed 262,144 bytes using 128 submission queue entries. Immediate submission used 128 `io_uring_submit` calls and paired submission used 64. | Evaluate batching already-ready operations in Phase 7. Include uneven arrivals, cancellation, and partial submission before considering a change to the dispatcher default. |
| Zero-copy send and receive | In five runs, all 80 successful 4 KiB `SEND_ZC` operations produced a separate buffer-release notification. All 80 notifications reported at least some copying on loopback. The kernel advertised the `RECV_ZC` opcode. | Defer zero-copy send for the loopback echo workload. It required two completions per chunk with copying still observed. Zero-copy receive remains unverified on a data path with suitable NIC receive queues and hardware steering. [liburing send notification contract](https://github.com/axboe/liburing/blob/master/man/io_uring_prep_send_zc.3) · [Linux zero-copy receive requirements](https://docs.kernel.org/networking/iou-zcrx.html) |

## Measurement boundaries

The batching fixture uses two established loopback TCP connections, warms both modes, and alternates their order across 32 paired rounds. Each client sends 4 KiB before timing starts. The interval ends when both replies have been read and verified. Across five release runs, per-run median pair latency was 10.5–12.0 µs for individual submits and 10.0–11.4 µs for paired submits. The corresponding p95 ranges were 11.0–12.7 µs and 10.6–14.0 µs. The count covers submission calls only. The timings describe ready pairs on one host and leave tail latency under uneven arrivals open.

The registration fixture uses one outstanding write at a time to a pre-sized memory-backed file. Each trial fills and writes 128 successive 4 KiB blocks, then verifies the contents outside the timed interval. After warmup, nine paired trials alternate mode order. Files and buffers are tested separately. Setup and teardown are outside timing, and the registration exists during both arms. This isolates the fixed-resource I/O path from socket input, filesystem durability, and registration churn. A fixed/ordinary ratio below 1 indicates a faster fixed-resource trial.

The zero-copy send fixture waits for the data completion, verifies bytes at the peer, and retires the notification when the kernel sets `IORING_CQE_F_MORE`. Only then does it reuse the payload. The usage flag identifies transfers that involved copying. It does not quantify copied bytes. Registration and opcode advertisement alone cannot establish copy avoidance.

## Reproduce

From this directory, on a Linux host permitting ring creation and loopback TCP, run the release probes serially to compare timings. Meson's verbose output and test log include the counts, latency samples, and fixed/ordinary ratios.

```sh
CXX=g++-16 meson setup build-phase6-release --buildtype=release
meson compile -C build-phase6-release kernel_features
meson test -C build-phase6-release --no-rebuild --suite phase6 --num-processes 1 --repeat 5 --verbose
```

All 35 serial release runs passed. All 15 experiment tests, including the earlier lifecycle, composition, and network controls, also passed under GCC 16.2, Clang 22.1.8, and Clang with combined AddressSanitizer and UndefinedBehaviorSanitizer. In the sandbox, ring creation returned `EPERM` and all seven probes reported skips. Each probe identifies the operation and errno when its optional facility is unavailable. Data mismatches, unexpected completions, and drain failures fail the test.
