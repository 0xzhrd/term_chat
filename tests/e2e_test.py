#!/usr/bin/env python3
"""End-to-end test for term_chat.

Starts a real server and client, each attached to its own pseudo-terminal,
types into them like a user would, and checks chat, file transfer, the
terminal handling and the security properties. The attacks use tests/peer.py,
an independent implementation of the protocol that can misbehave on purpose.

Standard library only; runs on macOS, Linux and WSL:
    python3 tests/e2e_test.py ./chat
"""
import fcntl
import os
import pty
import queue
import re
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import peer as proto
from peer import Peer

ANSI = re.compile(rb"\x1b\[[0-9;?]*[A-Za-z]")
ROWS, COLS = 400, 100      # tall, so that every line stays visible and can be counted
PASS = "correct horse battery staple"
BINARY = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./chat")
WORK = tempfile.mkdtemp(prefix="term_chat_test_")
OPEN = []            # everything to clean up


class Term:
    """A program running on its own pty, with its screen output captured."""

    def __init__(self, argv, name, rows=ROWS):
        self.name = name
        self.cwd = tempfile.mkdtemp(prefix=name + "_", dir=WORK)
        self.master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, COLS, 0, 0))
        self.slave = os.dup(slave)      # kept open to inspect the terminal mode afterwards
        self.proc = subprocess.Popen(
            argv, cwd=self.cwd, stdin=slave, stdout=slave, stderr=slave, close_fds=True,
            start_new_session=True, preexec_fn=lambda: fcntl.ioctl(0, termios.TIOCSCTTY, 0))
        os.close(slave)
        self.out = b""
        self.lock = threading.Lock()
        self.closed = False
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()
        OPEN.append(self)

    def _read(self):
        while not self.closed:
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
            except (OSError, ValueError):
                return

    def text(self):
        with self.lock:
            return ANSI.sub(b"", self.out).decode("latin-1")

    def screen(self):
        """The rows currently visible. term_chat positions every row itself,
        so replaying "move cursor" and "clear line" is enough."""
        with self.lock:
            data = self.out
        rows, row = {}, 1
        for m in re.finditer(rb"\x1b\[(\d+);\d+H|(\x1b\[2K)|\x1b\[[0-9;?]*[A-Za-z]|([^\x1b]+)", data):
            if m.group(1):
                row = int(m.group(1))
            elif m.group(2):
                rows[row] = ""
            elif m.group(3):
                rows[row] = rows.get(row, "") + m.group(3).decode("latin-1")
        return [rows[r].rstrip() for r in sorted(rows)]

    def count(self, needle):
        """Lines on screen that contain needle. The program redraws old lines
        all the time, so counting them in the raw output would be wrong."""
        return sum(needle in row for row in self.screen())

    def wait_for(self, needle, count=1, timeout=20):
        if not eventually(lambda: self.count(needle) >= count, timeout):
            raise AssertionError(f"[{self.name}] timed out waiting for {needle!r} x{count}\n"
                                 "--- screen ---\n" + "\n".join(r for r in self.screen() if r))

    def wait_new(self, needle, action, timeout=20):
        """Runs action() and waits for one more line that contains needle."""
        before = self.count(needle)
        action()
        self.wait_for(needle, before + 1, timeout)

    def type(self, s, delay=0.002):
        for ch in s.encode():
            os.write(self.master, bytes([ch]))
            time.sleep(delay)

    def paste(self, s):
        os.write(self.master, s.encode())

    def line(self, s):
        self.type(s + "\r")

    def resize(self, rows, cols):
        fcntl.ioctl(self.master, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    def path(self, *parts):
        return os.path.join(self.cwd, *parts)

    def left_broken(self):
        """True if the program exited without turning echo back on. macOS may
        revoke the terminal when the program exits; then it can't be asked."""
        try:
            return not termios.tcgetattr(self.slave)[3] & termios.ECHO
        except termios.error:
            return False

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()
        if not self.closed:
            self.closed = True
            self.reader.join()      # or it would steal output from the next user of this fd number
            os.close(self.master)
            os.close(self.slave)


class Proxy:
    """A TCP relay between client and server: adds latency, records the wire
    traffic, and can alter it (tamper(direction, data) -> data, None = cut)."""

    def __init__(self, port, delay=0.0, tamper=None):
        self.dst, self.delay, self.tamper = port, delay, tamper
        self.wire = {"c2s": b"", "s2c": b""}
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        threading.Thread(target=self._run, daemon=True).start()
        OPEN.append(self)

    def _run(self):
        while True:
            try:
                a, _ = self.listener.accept()
                b = socket.create_connection(("127.0.0.1", self.dst))
            except OSError:
                return
            for src, dst, way in ((a, b, "c2s"), (b, a, "s2c")):
                src.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                threading.Thread(target=self._pump, args=(src, dst, way), daemon=True).start()

    def _pump(self, src, dst, way):
        q = queue.Queue()

        def sender():
            while True:
                due, data = q.get()
                time.sleep(max(0, due - time.time()))
                try:
                    if not data:
                        dst.shutdown(socket.SHUT_WR)
                        return
                    dst.sendall(data)
                except OSError:
                    return
        threading.Thread(target=sender, daemon=True).start()
        while True:
            try:
                data = src.recv(65536)
            except OSError:
                data = b""
            if data:
                self.wire[way] += data
                if self.tamper:
                    data = self.tamper(way, data)
            q.put((time.time() + self.delay, data))
            if not data:
                return

    def close(self):
        try:
            self.listener.close()
        except OSError:
            pass


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)
    print(f"  ok  {msg}", flush=True)


def eventually(cond, timeout=10):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if cond():
            return True
        time.sleep(0.02)
    return False


def start_server(passphrase=PASS, rows=ROWS):
    port = free_port()
    t = Term([BINARY, "server", str(port)], "server", rows)
    t.wait_for("Choose a passphrase:")
    t.paste(passphrase + "\n")
    t.wait_for("Repeat it:")
    t.paste(passphrase + "\n")
    t.wait_for("SERVER ACTIVE")
    return t, port


def start_client(port, passphrase=PASS, host="127.0.0.1", wait=True):
    t = Term([BINARY, "client", host, str(port)], "client")
    t.wait_for("Passphrase:")
    t.paste(passphrase + "\n")
    if wait:
        t.wait_for("CLIENT ACTIVE")
    return t


def pair(delay=0.0, tamper=None):
    server, port = start_server()
    proxy = Proxy(port, delay, tamper)
    client = start_client(proxy.port)
    server.wait_for("Connected to")
    return server, client, proxy


def raw_client(port, passphrase=PASS):
    s = socket.create_connection(("127.0.0.1", port), timeout=20)
    return Peer(s, passphrase).handshake()


def done(*things):
    for t in things:
        t.close()


def make_file(name, data):
    """Returns a path relative to where the programs run: the temporary folder
    can have a very long name (it does on macOS), which would wrap on screen."""
    os.makedirs(os.path.join(WORK, "files"), exist_ok=True)
    with open(os.path.join(WORK, "files", name), "wb") as f:
        f.write(data)
    return "../files/" + name


def content(path):
    try:
        with open(path, "rb") as f:
            return f.read()
    except OSError:
        return None


# ---- normal use -------------------------------------------------------------

def test_chat():
    print("chat")
    server, port = start_server(rows=30)
    client = start_client(port, host="localhost")
    server.wait_for("Connected to")
    check(PASS not in server.text() + client.text(), "the passphrase is never shown on screen")

    client.line("hello from client")
    server.wait_for("127.0.0.1: hello from client")
    server.line("hi back from server")
    client.wait_for("127.0.0.1: hi back from server")
    check(True, "messages in both directions")

    # Line editing: type "helo", Left, insert "l", End, "!" -> "hello!"
    client.type("helo")
    client.type("\x1b[D")
    client.type("l")
    client.type("\x1b[F!")
    client.type("\r")
    server.wait_for("hello!")
    check(True, "arrow keys / End edit the input line")

    client.line("FILE_RECV")
    server.wait_for("127.0.0.1: FILE_RECV")
    check(True, "no chat text is reserved by the protocol any more")

    print("terminal")
    client.resize(20, 60)
    client.type("\x1b[5~\x1b[6~\x1b[A\x1b[B\x1b[1;5C")   # PgUp PgDn Up Down Ctrl+Right
    client.line("after resize")
    server.wait_for("127.0.0.1: after resize")
    check(True, "resize + PgUp/PgDn/arrows/modified keys don't leak into input")
    client.type("\x1a")                               # Ctrl+Z
    client.line("after ctrl-z")
    server.wait_for("127.0.0.1: after ctrl-z")
    check(True, "Ctrl+Z does not suspend the full-screen program")

    print("history")
    for i in range(1, 61):                            # 60 lines: well over two screens
        client.line(f"hist {i:02d}" + (" wrap" * 30 if i % 7 == 0 else ""))
    server.wait_for("hist 60")
    assert server.count("hist 01") == 0
    server.type("\x1b[5~" * 40)                       # PgUp to the top
    server.wait_for("hist 01")
    server.wait_for("row(s) up")
    check(True, "PgUp reaches the oldest message, status line shows the position")

    client.line("arrived while scrolled")
    server.wait_for("new below")
    check(server.count("arrived while scrolled") == 0 and server.count("hist 01") == 1,
          "new message does not yank the view while reading history")
    server.type("\x1b")                               # Esc: jump to latest
    server.wait_for("arrived while scrolled")
    check(True, "Esc jumps back to the latest message")

    client.line("::quit")
    client.proc.wait(timeout=5)
    check(client.proc.returncode == 0, "client ::quit exits with status 0")
    server.wait_for("DISCONNECTED")
    check("did not say goodbye" not in server.text() and server.proc.poll() is None,
          "server recognises a proper goodbye and keeps running")

    server.type("\x1c")                               # Ctrl+backslash
    server.proc.wait(timeout=5)
    check(server.proc.returncode == 0 and not server.left_broken()
          and eventually(lambda: b"1049l" in server.out),
          "Ctrl+\\ exits cleanly and restores the terminal")
    done(server, client)


def test_framing():
    print("framing (these all failed with the old protocol)")
    server, client, _ = pair(delay=0.05)
    client.paste("".join(f"L{i:02d} " + "pasted log line " * 4 + "\r" for i in range(40)))
    wanted = [f"127.0.0.1: L{i:02d} " + "pasted log line " * 4 for i in range(40)]
    check(eventually(lambda: all(w in server.text() for w in wanted)),
          "40 lines pasted at once arrive as 40 complete messages")

    a = make_file("a.txt", b"A" * 20)
    b = make_file("b.txt", b"B" * 20)
    client.type(f"::send {a}")
    server.type("ok")
    client.paste("\r")
    server.paste("\r")
    server.wait_for("File offer: a.txt")
    client.wait_for("127.0.0.1: ok")
    server.line("::accept")
    client.wait_for("File sent: a.txt")
    check(content(server.path("downloads", "a.txt")) == b"A" * 20,
          "a chat line that crosses a file offer breaks nothing")

    client.type(f"::send {a}")
    server.type(f"::send {b}")
    client.paste("\r")
    server.paste("\r")
    server.wait_for("File offer: a.txt", count=2)
    client.wait_for("File offer: b.txt")
    client.line("::accept")
    server.line("::accept")
    check(eventually(lambda: content(server.path("downloads", "a_1.txt")) == b"A" * 20
                     and content(client.path("downloads", "b.txt")) == b"B" * 20),
          "both sides can send a file at the same moment")
    done(server, client)

    server, port = start_server()
    first = start_client(port)
    server.wait_for("Connected to")
    second = start_client(port, wait=False)
    second.wait_for("Connecting to")
    first.line("::quit")
    second.wait_for("CLIENT ACTIVE")
    for i in range(12):
        second.line(f"number {i:02d}")
    server.wait_for("127.0.0.1: number 11")
    check(all(f"127.0.0.1: number {i:02d}" in server.text() for i in range(12)),
          "a client that had to queue loses nothing")
    done(server, first, second)


def test_files():
    print("file transfer")
    server, client, _ = pair()
    payload = os.urandom(300_000)                     # binary data, several records
    photo = make_file("photo.bin", payload)

    client.line(f"::send {photo}")
    server.wait_for("File offer: photo.bin")
    time.sleep(0.3)
    check(not os.path.exists(server.path("downloads")), "nothing touches the disk before ::accept")
    server.line("::accept")
    client.wait_for("File sent: photo.bin")
    check(content(server.path("downloads", "photo.bin")) == payload, "accepted binary file is byte-identical")
    check(os.stat(server.path("downloads", "photo.bin")).st_mode & 0o777 == 0o600,
          "it is private to the user and not executable")

    client.line(f"::send {photo}")
    server.wait_for("File offer: photo.bin", count=2)
    server.line("::accept")
    client.wait_for("File sent: photo.bin", count=2)
    check(content(server.path("downloads", "photo_1.bin")) == payload, "a duplicate is saved as photo_1.bin")

    client.line(f"::send {photo}")
    server.wait_for("File offer: photo.bin", count=3)
    server.line("::reject")
    client.wait_for("declined photo.bin")
    check(not os.path.exists(server.path("downloads", "photo_2.bin")), "::reject writes nothing")

    empty = make_file("empty.txt", b"")
    server.line(f"::send {empty}")
    client.wait_for("File offer: empty.txt")
    client.line("::accept")
    server.wait_for("File sent: empty.txt")
    check(content(client.path("downloads", "empty.txt")) == b"", "server -> client, and empty files work")

    spaced = make_file("My File.txt", b"x")
    client.line("::send " + spaced.replace(" ", "\\ "))  # what a terminal pastes on drag and drop
    server.wait_for("File offer: My_File.txt")
    server.line("::accept")
    client.wait_for("File sent: My File.txt")
    client.line(f"::send '{spaced}'")
    server.wait_for("File offer: My_File.txt", count=2)
    server.line("::reject")
    check(True, "dragged-in paths (backslashes or quotes) work")

    client.wait_for("declined My File.txt")
    client.line("::send /definitely/not/here.txt")
    client.wait_for("Could not open")
    client.line("::send ..")
    client.wait_for("is not a regular file")
    os.mkfifo(os.path.join(WORK, "files", "pipe"))
    client.line("::send ../files/pipe")
    client.wait_for("pipe' is not a regular file")
    client.line("::accept")
    client.wait_for("There is no file offer to accept")
    client.line("still alive")
    server.wait_for("127.0.0.1: still alive")
    check(True, "bad paths, folders and pipes are refused locally and chat keeps working")
    done(server, client)

    # A slow link: chat during a transfer, then stop it from either side.
    def throttle(way, data):
        time.sleep(len(data) / 4_000_000)
        return data
    server, client, _ = pair(tamper=throttle)
    big = make_file("big.bin", os.urandom(40_000_000))
    client.line(f"::send {big}")
    server.wait_for("File offer: big.bin")
    server.line("::accept")
    check(eventually(lambda: (content(server.path("downloads", "big.bin")) or b"") != b""), "large transfer runs")
    client.line("chatting meanwhile")
    server.wait_for("127.0.0.1: chatting meanwhile", timeout=6)
    server.line("me too")
    client.wait_for("127.0.0.1: me too", timeout=6)
    check("File received" not in server.text(), "chat works in both directions during a transfer")
    server.line("::cancel")
    client.wait_for("stopped the transfer of big.bin")
    check(eventually(lambda: os.listdir(server.path("downloads")) == []),
          "receiver can ::cancel; the partial file is deleted")
    client.line(f"::send {big}")
    server.wait_for("File offer: big.bin", count=2)
    server.line("::accept")
    eventually(lambda: os.listdir(server.path("downloads")) != [])
    client.line("::cancel")
    server.wait_for("other side cancelled big.bin")
    check(eventually(lambda: os.listdir(server.path("downloads")) == []),
          "sender can ::cancel; the partial file is deleted")
    client.line("fine after two cancels")
    server.wait_for("127.0.0.1: fine after two cancels")
    done(server, client)


# ---- attacks ----------------------------------------------------------------

def test_strangers():
    print("security: someone without the passphrase")
    server, port = start_server()

    guess = start_client(port, "not the right passphrase", wait=False)
    guess.wait_for("Wrong passphrase")
    guess.proc.wait(timeout=5)
    server.wait_for("wrong passphrase (1 in a row)")
    check(guess.proc.returncode == 1 and "Connected to" not in server.text(), "wrong passphrase is refused")

    # An attacker who takes the server's tag and leaves has used up a guess too.
    s = socket.create_connection(("127.0.0.1", port), timeout=20)
    try:
        Peer(s, "another wrong guess").handshake()
    except PermissionError:
        pass
    s.close()
    server.wait_for("(2 in a row)")
    start = time.time()
    times = []
    for i in range(3, 6):
        s = socket.create_connection(("127.0.0.1", port), timeout=20)
        try:
            Peer(s, f"wrong guess number {i}").handshake()
        except PermissionError:
            pass
        times.append(time.time() - start)
        start = time.time()
        s.close()
        server.wait_for(f"({i} in a row)")
    check(times[0] > 1.5 and times[1] > 3 and times[2] > 6,
          "repeated guessing is slowed down (waits %.0f, %.0f, %.0f s)" % tuple(times))

    raw = socket.create_connection(("127.0.0.1", port), timeout=20)
    raw.recv(24)
    raw.sendall(b"FILE_RECV" * 10)
    server.wait_for("did not log in")
    raw.close()
    check("FILE_RECV" not in server.text(), "unauthenticated bytes never reach the screen or the file code")

    for bad in (bytes(32), b"\x01" + bytes(31),
                bytes.fromhex("e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800")):
        s = socket.create_connection(("127.0.0.1", port), timeout=20)
        s.recv(24)
        s.sendall(proto.MAGIC + bytes(16) + bad)
        try:
            check(s.recv(96) == b"", "degenerate key share %s... is refused" % bad[:4].hex())
        except ConnectionResetError:
            check(True, "degenerate key share is refused")
        s.close()

    # Echo the server's own messages back at it.
    s = socket.create_connection(("127.0.0.1", port), timeout=20)
    hello = s.recv(24)
    s.sendall(hello + os.urandom(32))
    reply = b""
    while len(reply) < 96:
        reply += s.recv(96 - len(reply))
    s.sendall(reply[32:])
    server.wait_for("(6 in a row)")
    s.close()
    check(True, "reflecting the server's own proof is refused")

    silent = socket.create_connection(("127.0.0.1", port), timeout=20)
    silent.recv(24)
    client = start_client(port)                       # waits out the back-off and the silent one
    server.wait_for("Connected to")
    client.line("made it")
    server.wait_for("127.0.0.1: made it")
    check(True, "a silent connection is dropped and the real client gets in")
    silent.close()
    done(server, client)

    # A fake server: knows the protocol, not the passphrase.
    fake = socket.create_server(("127.0.0.1", 0))
    failed = []

    def serve():
        s, _ = fake.accept()
        try:
            Peer(s, "whatever I guess", is_client=False).handshake()
        except EOFError:
            failed.append(True)
    threading.Thread(target=serve, daemon=True).start()
    victim = start_client(fake.getsockname()[1], wait=False)
    victim.wait_for("Wrong passphrase")
    victim.proc.wait(timeout=5)
    check(eventually(lambda: failed), "a fake server is detected; the client sends it no proof to attack offline")
    done(victim)
    fake.close()


def test_wire():
    print("security: someone who controls the network")
    server, client, proxy = pair()
    client.line("the eagle lands at noon")
    server.wait_for("the eagle lands at noon")
    secret = make_file("secret-plan.txt", b"TOP SECRET CONTENT " * 50)
    client.line(f"::send {secret}")
    server.wait_for("File offer: secret-plan.txt")
    server.line("::accept")
    client.wait_for("File sent")
    wire = proxy.wire["c2s"] + proxy.wire["s2c"]
    leaks = [w for w in (b"eagle", b"secret-plan", b"TOP SECRET", PASS.encode()) if w in wire]
    check(len(wire) > 1000 and not leaks, "messages, file names, contents and passphrase are not on the wire")
    done(server, client)

    def once(action):
        """Applies `action` to the first message after the login."""
        state = {"n": 0, "armed": False}

        def tamper(way, data):
            if way == "c2s" and state["armed"]:
                state["armed"] = False
                return action(data)
            return data
        return state, tamper

    for label, action in (
            ("altered", lambda d: d[:-1] + bytes([d[-1] ^ 1])),
            ("altered in its length field", lambda d: d[:3] + bytes([d[3] ^ 1]) + d[4:] + bytes(8)),
            ("replayed", lambda d: d + d),
            ("replaced by random bytes", lambda d: struct.pack("!I", len(d) - 20) + os.urandom(len(d) - 4))):
        state, tamper = once(action)
        server, client, _ = pair(tamper=tamper)
        state["armed"] = True
        client.line("pay 100 to bob")
        server.wait_for("corrupted, forged or against the protocol")
        shown = server.count("pay 100 to bob")
        check(shown == (1 if label == "replayed" else 0),
              f"a record that was {label} ends the session"
              + (", the message is shown only once" if label == "replayed" else ", nothing is shown"))
        done(server, client)

    state, tamper = once(lambda d: None)
    server, client, _ = pair(tamper=tamper)
    state["armed"] = True
    client.line("cut here")
    server.wait_for("did not say goodbye")
    check(True, "cutting the connection is reported differently from a goodbye")
    done(server, client)

    recorded = {}

    def record(way, data):
        recorded.setdefault(way, []).append(data)
        return data
    server, port = start_server()
    proxy = Proxy(port, tamper=record)
    client = start_client(proxy.port)
    client.line("launch")
    server.wait_for("127.0.0.1: launch")
    client.line("::quit")
    server.wait_for("DISCONNECTED")
    s = socket.create_connection(("127.0.0.1", port), timeout=20)
    for piece in recorded["c2s"]:
        try:
            s.sendall(piece)
            time.sleep(0.05)
        except OSError:
            break
    server.wait_for("wrong passphrase (1 in a row)")
    check(server.count("launch") == 1, "replaying a whole recorded session gets nowhere")
    s.close()
    done(server, client)


def test_insider():
    print("security: a malicious peer who knows the passphrase")
    server, port = start_server()

    p = raw_client(port)
    server.wait_for("Connected to")
    check(True, "independent implementation of the protocol logs in")

    def offer_and_accept(file_id, name, body):
        server.wait_new("File offer:", lambda: p.offer(file_id, name, len(body)))
        server.line("::accept")
        p.recv_type(proto.ACCEPT)
        p.send(proto.DATA, struct.pack("!I", file_id) + body)
        p.recv_type(proto.DONE)

    offer_and_accept(1, b"../escaped.txt", b"pwned")
    offer_and_accept(2, b"/etc/../..\\..\\win.txt", b"pwned")
    offer_and_accept(3, b".bashrc", b"pwned")
    offer_and_accept(4, b"a\x1b[2J\nb\xff.sh", b"pwned")
    names = sorted(os.listdir(server.path("downloads")))
    check(names == ["_bashrc", "a__2J_b_.sh", "escaped.txt", "win.txt"],
          "path traversal, hidden files and control characters are neutralised")
    check(sorted(os.listdir(server.cwd)) == ["downloads"], "nothing was written outside downloads/")

    os.symlink("/tmp/term_chat_must_not_exist", server.path("downloads", "trap.txt"))
    offer_and_accept(5, b"trap.txt", b"pwned")
    check(not os.path.exists("/tmp/term_chat_must_not_exist")
          and content(server.path("downloads", "trap_1.txt")) == b"pwned", "a planted symlink is not followed")

    p.offer(6, b"huge.bin", 0xFFFFFFFF)
    p.recv_type(proto.REJECT)
    p.offer(7, b"..", 5)
    p.recv_type(proto.REJECT)
    server.wait_for("Refused a file offer", count=2)
    check(True, "oversized files and unusable names are refused automatically")

    p.send(proto.TEXT, b"\x1b]0;owned\x07\x1b[2J\x1b[31mred\x00\xc3\xa9")
    server.wait_for("127.0.0.1: ?]0;owned??[2J?[31mred")
    check(b"\x1b]0;owned" not in server.out and b"\x1b[31m" not in server.out,
          "terminal escape sequences in messages are defused")

    p.send(proto.TEXT, b"ok" + b" " * 85 + b"You: yes, I approve the transfer")
    server.wait_for("yes, I approve")
    time.sleep(0.2)
    row = [r for r in server.screen() if "yes, I approve" in r][-1]
    check(row.startswith("| "), "a padded message cannot fake a line from you: " + repr(row[:20]))
    p.sock.close()
    server.wait_for("did not say goodbye")

    violations = {
        "file data without an offer": lambda q: q.send(proto.DATA, struct.pack("!I", 1) + b"x"),
        "file data before ::accept": lambda q: (q.offer(1, b"x", 5),
                                                q.send(proto.DATA, struct.pack("!I", 1) + b"xxxxx")),
        "a second offer on top of the first": lambda q: (q.offer(1, b"x", 5), q.offer(2, b"y", 5)),
        "a reused offer id": lambda q: (q.offer(1, b"x", 5), q.send(proto.CANCEL, struct.pack("!I", 1)),
                                        q.offer(1, b"x", 5)),
        "an answer to an offer never made": lambda q: q.send(proto.ACCEPT, struct.pack("!I", 1)),
        "an over-long message": lambda q: q.send(proto.TEXT, b"x" * 250),
        "an empty message": lambda q: q.send(proto.TEXT),
        "an unknown record type": lambda q: q.send(99, b"hello"),
        "a truncated file record": lambda q: q.send(proto.OFFER, b"\0\0"),
        "a 4 GB record length": lambda q: q.sock.sendall(b"\xff\xff\xff\xff" + bytes(64)),
        "a zero record length": lambda q: q.sock.sendall(bytes(64)),
    }
    for label, attack in violations.items():
        dropped = server.count("against the protocol")
        left = server.count("DISCONNECTED")
        p = raw_client(port)
        attack(p)
        server.wait_for("DISCONNECTED", left + 1)
        assert server.count("against the protocol") == dropped + 1, label
        p.sock.close()
    check(server.proc.poll() is None, f"{len(violations)} protocol violations each end only that session")

    p = raw_client(port)
    before = set(os.listdir(server.path("downloads")))
    p.offer(1, b"more.bin", 10)
    server.wait_for("File offer: more.bin")
    server.line("::accept")
    p.recv_type(proto.ACCEPT)
    server.wait_new("against the protocol", lambda: p.send(proto.DATA, struct.pack("!I", 1) + b"x" * 11))
    check(set(os.listdir(server.path("downloads"))) == before, "sending more than announced: refused, file deleted")
    p.sock.close()

    p = raw_client(port)
    p.offer(1, b"stall.bin", 1000)
    server.wait_for("File offer: stall.bin")
    server.line("::accept")
    p.sock.sendall(b"\0\0\1")                         # part of a record, then silence
    server.line("screen still works")
    server.wait_for("You: screen still works", timeout=5)
    check(True, "a peer that stalls half-way through a record does not freeze the screen")
    server.type("\x03")
    server.proc.wait(timeout=5)
    check(server.proc.returncode == 0 and not server.left_broken(), "Ctrl+C still exits cleanly")
    check(set(os.listdir(server.path("downloads"))) == before, "the unfinished file is deleted on exit")
    done(server)

    server, port = start_server(rows=30)
    p = raw_client(port)
    server.wait_for("Connected to")
    burst = b"".join(p.tx.seal(bytes([proto.TEXT]) + b"spam %d" % i) for i in range(1500))
    start = len(server.out)
    p.sock.sendall(burst)
    server.wait_for("spam 1499")
    redraws = server.out[start:].count(b"\x1b[1;1H")
    check(redraws < 300, f"1500 messages at once cause {redraws} redraws, so a flood cannot block the keyboard")
    p.sock.close()
    done(server)


def test_startup():
    print("startup")
    r = subprocess.run([BINARY, "server", "5999"], stdin=subprocess.DEVNULL, capture_output=True, timeout=10)
    check(r.returncode == 1 and b"interactive terminal" in r.stderr, "refuses to run without a terminal")

    t = Term([BINARY, "server", str(free_port())], "short")
    t.wait_for("Choose a passphrase:")
    t.paste("hunter2\n")
    t.wait_for("Too short")
    t.proc.wait(timeout=5)
    check(t.proc.returncode == 1 and "hunter2" not in t.text() and not t.left_broken(), "short passphrases are refused")
    done(t)

    t = Term([BINARY, "server", str(free_port())], "typo")
    t.wait_for("Choose a passphrase:")
    t.paste(PASS + "\n")
    t.wait_for("Repeat it:")
    t.paste(PASS + "x\n")
    t.wait_for("differ")
    t.proc.wait(timeout=5)
    check(t.proc.returncode == 1, "a typo when choosing the passphrase is caught")
    done(t)

    t = Term([BINARY, "client", "127.0.0.1", "1"], "ctrlc")
    t.wait_for("Passphrase:")
    t.type("\x03")
    t.proc.wait(timeout=5)
    check(not t.left_broken(), "Ctrl+C at the passphrase prompt restores the terminal")
    done(t)

    made = {subprocess.run([BINARY, "passphrase"], capture_output=True, timeout=10).stdout for _ in range(50)}
    check(len(made) == 50 and all(re.fullmatch(rb"([0-9a-z]{5}-){3}[0-9a-z]{5}\n", m) for m in made),
          "'chat passphrase' prints a new random passphrase every time")


def main():
    tests = [test_startup, test_chat, test_framing, test_files, test_strangers, test_wire, test_insider]
    try:
        for test in tests:
            test()
            for t in OPEN:
                if isinstance(t, Term):
                    assert "Sanitizer" not in t.text() and "runtime error" not in t.text(), t.text()[-3000:]
        print("\nALL TESTS PASSED")
        return 0
    finally:
        for t in OPEN:
            t.close()
        shutil.rmtree(WORK, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as e:
        print(f"\nFAIL: {e}")
        sys.exit(1)
