"""Loopback tests shared by the C++26 and C++23 echo implementations."""
from contextlib import contextmanager
from pathlib import Path
import resource
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time


@contextmanager
def server(*command, ignore_file_limit_signal=False):
    # EFBIG remains observable after a short write at RLIMIT_FSIZE.
    def ignore_xfsz():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)

    with subprocess.Popen(command, stdout=subprocess.PIPE, text=True,
                          preexec_fn=ignore_xfsz if ignore_file_limit_signal else None) as process:
        try:
            assert select.select([process.stdout], [], [], 5)[0], "listener startup timed out"
            line = process.stdout.readline()
            if not line and process.wait(timeout=2) == 77:
                raise SystemExit(77)
            assert line.startswith("Listening on 127.0.0.1:"), line
            yield process, int(line.rsplit(":", 1)[1])
        finally:
            if process.poll() is None:
                process.kill()


def connect(port):
    return socket.create_connection(("127.0.0.1", port), timeout=4)


def receive(sock, count):
    data = bytearray()
    while len(data) < count:
        part = sock.recv(count - len(data))
        assert part, "early EOF"
        data.extend(part)
    return data


def exchange(sock, payload):
    sock.sendall(payload)
    assert receive(sock, len(payload)) == payload


def echo_test(*command):
    with server(*command) as (process, port):
        with connect(port) as first, connect(port) as second:
            exchange(first, b"left")
            exchange(second, b"right")
            with connect(port) as queued:
                queued.sendall(b"queued")
                assert not select.select([queued], [], [], 0.05)[0], "exceeded two active clients"
                exchange(second, bytes(range(256)) * 257)
                tail = bytes(range(251)) * 83
                first.sendall(tail)
                first.shutdown(socket.SHUT_WR)
                assert receive(first, len(tail)) == tail
                assert first.recv(1) == b""
                assert receive(queued, 6) == b"queued"
                # Reset one client while another continues using the ring.
                queued.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
            exchange(second, b"still here")
            with connect(port) as replacement:
                exchange(replacement, b"reused worker")
            # Drain a pending receive and the other worker's next accept.
            process.terminate()
            assert process.wait(timeout=4) == 0
            assert second.recv(1) == b""


def streaming_test(program):
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / "output"
        data = bytes(range(256)) * 3301
        with server(program, "stream", path) as (process, port), connect(port) as client:
            client.sendall(data)
            client.shutdown(socket.SHUT_WR)
            assert process.wait(timeout=5) == 0
        assert path.read_bytes() == data
        # An existing destination is never truncated.
        assert subprocess.run([program, "stream", path], timeout=3).returncode == 1
        assert path.read_bytes() == data
        limited = Path(temp) / "limited"
        with server(program, "stream", limited, ignore_file_limit_signal=True) as (process, port):
            resource.prlimit(process.pid, resource.RLIMIT_FSIZE, (37, 37))
            with connect(port) as client:
                client.sendall(data[:4096])
                client.shutdown(socket.SHUT_WR)
                assert process.wait(timeout=4) == 1
        assert limited.read_bytes() == data[:37]
        interrupted = Path(temp) / "incomplete"
        with server(program, "stream", interrupted) as (process, port), connect(port) as client:
            client.sendall(b"prefix")
            deadline = time.monotonic() + 3
            while interrupted.stat().st_size < 6 and time.monotonic() < deadline:
                time.sleep(0.005)
            process.terminate()
            assert process.wait(timeout=4) == 130
        assert interrupted.read_bytes() == b"prefix"


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("network checks require Python assertions")
    echo_test(sys.argv[1], "echo")
    echo_test(sys.argv[2])
    streaming_test(sys.argv[1])
