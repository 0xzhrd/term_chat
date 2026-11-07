#!/usr/bin/env python3
"""End-to-end test for term_chat.

Starts a real server and client, each attached to its own pseudo-terminal,
types into them like a user would, and checks chat, file transfer (both
directions), duplicate names, error recovery, a malicious filename, resize
handling and clean shutdown.

Standard library only; runs on macOS, Linux and WSL:
    python3 tests/e2e_test.py ./chat
"""
import fcntl
import os
import pty
import re
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

ANSI = re.compile(rb"\x1b\[[0-9;?]*[A-Za-z]")
ROWS, COLS = 30, 100


class Term:
    """A program running on its own pty, with its screen output captured."""

    def __init__(self, argv, cwd, name):
        self.name = name
        self.master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
        self.proc = subprocess.Popen(
            argv, cwd=cwd, stdin=slave, stdout=slave, stderr=slave,
            start_new_session=True, close_fds=True)
        os.close(slave)
        self.out = b""
        self.lock = threading.Lock()
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        while True:
            try:
                r, _, _ = select.select([self.master], [], [], 0.2)
                if r:
                    data = os.read(self.master, 65536)
                    if not data:
                        return
                    with self.lock:
                        self.out += data
                elif self.proc.poll() is not None:
                    return
            except OSError:
                return

    def text(self):
        with self.lock:
            return ANSI.sub(b"", self.out).decode("latin-1")

    def wait_for(self, needle, timeout=10, count=1):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.text().count(needle) >= count:
                return
            time.sleep(0.05)
        raise AssertionError(f"[{self.name}] timed out waiting for {needle!r}\n"
                             f"--- last output ---\n{self.text()[-1500:]}")

    def type(self, s, delay=0.002):
        for ch in s.encode():
            os.write(self.master, bytes([ch]))
            time.sleep(delay)

    def line(self, s):
        self.type(s + "\r")

    def resize(self, rows, cols):
        fcntl.ioctl(self.master, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
        os.killpg(self.proc.pid, signal.SIGWINCH)

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()
        try:
            os.close(self.master)
        except OSError:
            pass


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)
    print(f"  ok  {msg}")


def main():
    binary = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./chat")
    work = tempfile.mkdtemp(prefix="term_chat_test_")
    srv_dir, cli_dir, files = (os.path.join(work, d) for d in ("server", "client", "files"))
    for d in (srv_dir, cli_dir, files):
        os.makedirs(d)

    payload = os.urandom(300_000)          # binary data, several chunks
    with open(os.path.join(files, "photo.bin"), "wb") as f:
        f.write(payload)
    with open(os.path.join(files, "notes.txt"), "wb") as f:
        f.write(b"hello\nworld\n")

    port = free_port()
    server = Term([binary, "server", str(port)], srv_dir, "server")
    client = None
    try:
        print("chat")
        server.wait_for("SERVER ACTIVE")
        client = Term([binary, "client", "localhost", str(port)], cli_dir, "client")
        client.wait_for("CLIENT ACTIVE")
        server.wait_for("Connected to")
        check(True, "client connects (hostname 'localhost' resolved)")

        client.line("hello from client")
        server.wait_for("hello from client")
        check(True, "client -> server message")
        server.line("hi back from server")
        client.wait_for("hi back from server")
        check(True, "server -> client message")

        # Line editing: type "helo", Left, insert "l", End, "!" -> "hello!"
        client.type("helo")
        client.type("\x1b[D")
        client.type("l")
        client.type("\x1b[F!")
        client.type("\r")
        server.wait_for("hello!")
        check(True, "arrow keys / End edit the input line")

        print("file transfer")
        client.line(f"::send {files}/photo.bin")
        client.wait_for("File sent: photo.bin")
        server.wait_for("File received: downloads/photo.bin")
        with open(os.path.join(srv_dir, "downloads", "photo.bin"), "rb") as f:
            check(f.read() == payload, "client -> server binary file is byte-identical")

        client.line(f"::send {files}/photo.bin")
        server.wait_for("downloads/photo_1.bin")
        check(os.path.exists(os.path.join(srv_dir, "downloads", "photo_1.bin")),
              "duplicate name saved as photo_1.bin, stream stays in sync")

        server.line(f"::send {files}/notes.txt")
        client.wait_for("File received: downloads/notes.txt")
        with open(os.path.join(cli_dir, "downloads", "notes.txt"), "rb") as f:
            check(f.read() == b"hello\nworld\n", "server -> client file")

        client.line("::send /definitely/not/here.txt")
        client.wait_for("Could not open")
        client.line("::send " + files)            # a directory
        client.wait_for("is not a regular file")
        client.line("FILE_RECV")                  # protocol token typed as chat
        client.wait_for("reserved by the file transfer protocol")
        client.line("still alive")
        server.wait_for("still alive")
        check(True, "bad paths are rejected locally and chat keeps working")

        print("terminal")
        client.resize(20, 60)
        client.type("\x1b[5~\x1b[6~\x1b[A\x1b[B\x1b[1;5C")   # PgUp PgDn Up Down Ctrl+Right
        client.line("after resize")
        server.wait_for("after resize")
        check(True, "resize + PgUp/PgDn/arrows/modified keys don't leak into input")

        client.line("::quit")
        client.proc.wait(timeout=5)
        check(client.proc.returncode == 0, "client ::quit exits with status 0")
        server.wait_for("DISCONNECTED")
        check(server.proc.poll() is None, "server survives client leaving")

        print("security")
        evil_name = b"../escaped.txt"
        with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
            server.wait_for("Connected to", count=2)
            s.sendall(b"FILE_RECV")
            check(s.recv(3) == b"ACK", "raw peer gets ACK")
            body = b"pwned"
            s.sendall(struct.pack("!I", len(body)) + bytes([len(evil_name)]) + evil_name + body)
            server.wait_for("File received: downloads/escaped.txt")
        check(not os.path.exists(os.path.join(work, "escaped.txt")),
              "'../escaped.txt' did not escape the working directory")
        check(os.path.exists(os.path.join(srv_dir, "downloads", "escaped.txt")),
              "it was saved inside downloads/ instead")

        with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
            server.wait_for("Connected to", count=3)
            s.sendall(b"FILE_RECV")
            s.recv(3)
            s.sendall(struct.pack("!I", 0xFFFFFFFF) + b"\x01x")
            server.wait_for("disconnecting")
        check(server.proc.poll() is None, "oversized announcement is refused, server keeps running")

        print("shutdown")
        os.killpg(server.proc.pid, signal.SIGINT)
        server.proc.wait(timeout=5)
        check(server.proc.returncode == 0, "server exits cleanly on Ctrl+C")

        print("\nALL TESTS PASSED")
        return 0
    finally:
        server.close()
        if client:
            client.close()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as e:
        print(f"\nFAIL: {e}")
        sys.exit(1)
