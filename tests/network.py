import socket
import subprocess
import sys
import tempfile
from pathlib import Path


def frame(*args):
    encoded = [arg.encode() if isinstance(arg, str) else arg for arg in args]
    return f"*{len(args)}\r\n".encode() + b"".join(
        f"${len(arg)}\r\n".encode() + arg + b"\r\n" for arg in encoded
    )


def expect(sock, expected):
    response = bytearray()
    while len(response) < len(expected):
        chunk = sock.recv(len(expected) - len(response))
        if not chunk:
            break
        response.extend(chunk)
    assert response == expected, (response, expected)


with tempfile.TemporaryDirectory() as directory:
    aof = Path(directory) / "test.aof"
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]

    def start():
        return subprocess.Popen(
            [sys.argv[1], "--port", str(port), "--aof", str(aof)],
            stdout=subprocess.PIPE,
        )

    server = start()
    try:
        assert server.stdout.readline().startswith(b"Listening")
        with socket.create_connection(("127.0.0.1", port), timeout=3) as sock:
            data = frame("SET", "greeting", b"hi\x00")
            sock.sendall(data[:7])
            sock.sendall(data[7:] + frame("GET", "greeting") + frame("INCR", "counter"))
            expect(sock, b"+OK\r\n$3\r\nhi\x00\r\n:1\r\n")
        server.kill()
        server.wait(timeout=3)
        server = start()
        assert server.stdout.readline().startswith(b"Listening")
        with socket.create_connection(("127.0.0.1", port), timeout=3) as sock:
            sock.sendall(frame("GET", "greeting") + frame("INCR", "counter"))
            sock.shutdown(socket.SHUT_WR)
            expect(sock, b"$3\r\nhi\x00\r\n:2\r\n")
    finally:
        server.terminate()
        server.wait(timeout=3)
print("TCP fragmentation, pipelining, half-close and crash recovery passed")
