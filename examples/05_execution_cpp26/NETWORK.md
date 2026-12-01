# Phase 5 network and streaming results

Two active echo clients share one Linux ring and one owner thread. A third client can connect into the listen backlog and receives service when a worker becomes free. Both the C++26 sender implementation and the C++23 comparison harness passed the same loopback client script. The C++26 streaming mode writes one connection to a new file using one 4 KiB buffer. [Client checks](network_integration.py)

## Run the examples

From this directory, build with Meson as described in the [experiment README](README.md#build-and-test). Each command prints its loopback address. Omit the port or pass zero to let Linux select an available port.

```sh
./build-gcc/network_demo echo 8080
```

From another terminal, send data with a TCP client. Each connection can send multiple messages. A client can half-close its write side and continue reading its remaining echo. SIGINT or SIGTERM stops the server and drains outstanding operations.

```sh
./build-gcc/network_demo stream capture.bin 8081
```

The streaming command creates the output exclusively and accepts one connection. Peer EOF finishes the transfer and closes the file. Interruption returns exit status 130. An I/O or close error returns 1. Both interruption and a write failure leave the written prefix available for inspection. Successful completion covers writes and close. Crash durability would require an additional synchronization policy. [Command implementation](network_demo.cpp)

## Resource and completion contracts

| Resource | Echo | Socket-to-file |
| --- | --- | --- |
| Kernel ring and dispatcher | One ring, two operation slots. Each slot reserves a target identity and a separate cancellation identity. | Same dispatcher, one active worker. |
| Application admission | Two workers each accept one connection, service it, then accept again. Requested listen backlog is eight. | One connection per output file. |
| Payload storage | One 4 KiB array per active client, at most 8 KiB of application payload storage. | One 4 KiB array. The next receive waits for every byte of the current chunk to be written. |
| Partial progress | Advance the buffer by the successful send count and submit its remaining suffix. | Advance both the buffer and the explicit file offset by the successful write count. |
| Disconnect and stop | EOF finishes that client after its last echo. A peer reset releases its worker. A group stop cancels and drains outstanding accepts, receives, or sends. | EOF finishes the file. A stopped or failed destination ends the transfer. |

The storage bounds above cover application payloads. TCP socket buffers, the listen backlog, file page cache, coroutine frames, descriptors, and ring mappings have separate costs. Each admitted operation duplicates its descriptor and retains its buffer through receiver delivery. An accepted descriptor goes into an owning handle before the coroutine continues. If its receiver was detached, the dispatcher closes it. [Transfer loop](network.hpp) · [Completion routing](read_context.hpp)

A slot becomes reusable after its target and any submitted cancellation have both retired. Another free slot can accept work while a late cancellation reserves its sibling. The owner waits on the shared completion queue and dispatches whichever target or cancellation is ready. A timed wait also allows it to observe a stop request while all peers are idle.

A failed submission can leave a published SQ entry that the kernel has yet to consume. With one issuer and SQ polling disabled, the backend can clear that entry and reuse it on its next explicit submission. Completion waits submit zero entries. This lets a sibling finish without replaying the failed buffer or descriptor. A target submission failure on an idle ring closes that ring. A cancellation submission failure leaves its target live and can be retried. [Ring implementation](read_ring.hpp)

## Comparison and evidence

- **Concurrent echo.** Both implementations keep two workers and one ring. The same client test checks exact binary echoes, an independently progressing sibling, a third queued client, half-close with unread echo data, a reset, worker reuse, and signal-driven shutdown. C++26 joins two worker tasks with `when_all`. The C++23 harness spawns two roots and uses its existing `send_all` loop and executor wakeup. [C++23 comparison](network_cpp23.cpp)
- **Backpressure.** A scripted sink completes only two bytes of a seven-byte transfer, then stalls. The shared transfer loop retains the five-byte suffix at the same address and issues no further receive until the sink accepts it. The tests cover a zero-progress completion, a destination error, and cancellation during output. [Deterministic transfer tests](network_progress.cpp)
- **Real file progress.** The live streaming test compares 845,056 binary bytes with the resulting file. A separate run caps file size at 37 bytes, verifies the exact written prefix and a failure exit, and another interrupts a partially received stream. [Loopback and file tests](network_integration.py)
- **Routing under failure.** Scripted tests interleave both cancellation orders with completion and reuse of the sibling slot. A real failed submission leaves a sibling read active. The test destroys the failed buffer, waits, reuses the entry for a different opcode, then fails and retries a cancellation while the sibling completes. [Lifecycle tests](read_lifecycle.cpp)

On 2026-11-28, all eight tests passed with live kernel access on Linux 7.3.0-10-generic and liburing 2.15 under GCC 16.2, Clang 22.1.8, and Clang with AddressSanitizer and UndefinedBehaviorSanitizer. The three tests below also passed 20 repetitions each in the sanitizer build.

Run the full suite on a Linux host that permits ring creation and loopback sockets. The two network workloads exercise correctness and resource bounds. Phase 7 covers CPU, throughput, and latency comparisons.

```sh
meson test -C build-gcc --print-errorlogs
meson test -C build-sanitize --repeat 20 --num-processes 2 --print-errorlogs \
  'kernel read lifecycle' 'bounded TCP echo and streaming' 'partial network and file transfers'
```
