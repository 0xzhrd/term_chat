"""peer.py : an independent term_chat peer in pure Python, for testing.

Shares no code with the C program: it implements the protocol from its
description (README.md, "Protocol"), so a mistake in the C version shows up as
a disagreement. It can also misbehave on purpose. It is slow and not
constant-time. Never use it for anything but tests.
"""
import hashlib
import hmac
import os
import struct

P = 2**255 - 19
A = 486662

TEXT, PING, BYE = 1, 2, 3
OFFER, DATA, CANCEL = 10, 11, 12
ACCEPT, REJECT, DONE = 20, 21, 22

MAGIC = b"TRMCHAT\x02"


# ---- X25519 and Elligator 2 (RFC 7748, RFC 9380) ----------------------------

def x25519(scalar, u):
    k = bytearray(scalar)
    k[0] &= 248
    k[31] = (k[31] & 127) | 64
    k = int.from_bytes(k, "little")
    x1 = (int.from_bytes(u, "little") & (2**255 - 1)) % P
    x2, z2, x3, z3, swap = 1, 0, x1, 1, 0
    for t in reversed(range(255)):
        bit = (k >> t) & 1
        if swap ^ bit:
            x2, x3, z2, z3 = x3, x2, z3, z2
        swap = bit
        a, b, c, d = x2 + z2, x2 - z2, x3 + z3, x3 - z3
        da, cb, aa, bb = d * a, c * b, a * a, b * b
        x3, z3 = (da + cb)**2 % P, x1 * (da - cb)**2 % P
        e = aa - bb
        x2, z2 = aa * bb % P, e * (aa + 121665 * e) % P
    if swap:
        x2, z2 = x3, z3
    return (x2 * pow(z2, P - 2, P) % P).to_bytes(32, "little")


def elligator2(r_bytes):
    r = (int.from_bytes(r_bytes, "little") & (2**255 - 1)) % P
    v = -A * pow(1 + 2 * r * r, P - 2, P) % P
    square = pow(v**3 + A * v * v + v, (P - 1) // 2, P) == 1
    return (v if square else -v - A) % P


# ---- CPACE-X25519-SHA512 (draft-irtf-cfrg-cpace-21) -------------------------

def lv(*parts):
    return b"".join(bytes([len(p)]) + p for p in parts)   # all parts < 128 bytes


def cpace_generator(prs, ci, sid):
    dsi = b"CPace255"
    pad = max(0, 128 - 1 - len(lv(prs)) - len(lv(dsi)))
    digest = hashlib.sha512(lv(dsi, prs, bytes(pad), ci, sid)).digest()
    return elligator2(digest[:32]).to_bytes(32, "little")


def cpace_isk(k, sid, ya, yb):
    return hashlib.sha512(lv(b"CPace255_ISK", sid, k) + lv(ya, b"client") + lv(yb, b"server")).digest()


def cpace_tag(isk, sid, share, role):
    mac_key = hashlib.sha512(b"CPaceMac" + sid + isk).digest()
    return hmac.new(mac_key, lv(share, role), hashlib.sha512).digest()


def record_keys(isk, sid):
    prk = hmac.new(sid, isk, hashlib.sha512).digest()                      # HKDF-SHA512
    okm = hmac.new(prk, b"term_chat/2 record keys\x01", hashlib.sha512).digest()
    return okm[:32], okm[32:]


# ---- XChaCha20-Poly1305 with a new key per record ---------------------------

def _rounds(state):
    x = list(state)

    def quarter(a, b, c, d):
        for first, second, third, shift in ((a, b, d, 16), (c, d, b, 12), (a, b, d, 8), (c, d, b, 7)):
            x[first] = (x[first] + x[second]) & 0xFFFFFFFF
            y = x[third] ^ x[first]
            x[third] = ((y << shift) | (y >> (32 - shift))) & 0xFFFFFFFF
    for _ in range(10):
        quarter(0, 4, 8, 12); quarter(1, 5, 9, 13); quarter(2, 6, 10, 14); quarter(3, 7, 11, 15)
        quarter(0, 5, 10, 15); quarter(1, 6, 11, 12); quarter(2, 7, 8, 13); quarter(3, 4, 9, 14)
    return x


SIGMA = struct.unpack("<4I", b"expand 32-byte k")


def chacha20(key, counter, length):
    out = b""
    while len(out) < length:
        state = SIGMA + struct.unpack("<8I", key) + struct.unpack("<4I", struct.pack("<QQ", counter, 0))
        out += struct.pack("<16I", *((a + b) & 0xFFFFFFFF for a, b in zip(_rounds(state), state)))
        counter += 1
    return out[:length]


def hchacha20(key):
    x = _rounds(SIGMA + struct.unpack("<8I", key) + (0, 0, 0, 0))
    return struct.pack("<8I", *(x[:4] + x[12:]))


def poly1305(key, msg):
    r = int.from_bytes(key[:16], "little") & 0x0FFFFFFC0FFFFFFC0FFFFFFC0FFFFFFF
    acc = 0
    for i in range(0, len(msg), 16):
        acc = (acc + int.from_bytes(msg[i:i + 16] + b"\x01", "little")) * r % (2**130 - 5)
    return ((acc + int.from_bytes(key[16:], "little")) % 2**128).to_bytes(16, "little")


class Cipher:
    """One direction of the record layer."""

    def __init__(self, key):
        self.key = hchacha20(key)

    def _process(self, ad, data, decrypt):
        block = chacha20(self.key, 0, 64)
        out = bytes(a ^ b for a, b in zip(data, chacha20(self.key, 1, len(data))))
        ct = data if decrypt else out

        def pad(b):
            return b + bytes(-len(b) % 16)
        tag = poly1305(block[:32], pad(ad) + pad(ct) + struct.pack("<QQ", len(ad), len(ct)))
        return out, tag, block[32:]

    def seal(self, plain):
        head = struct.pack("!I", len(plain))
        ct, tag, self.key = self._process(head, plain, False)
        return head + tag + ct

    def open(self, head, tag, ct):
        plain, want, next_key = self._process(head, ct, True)
        if tag != want:
            raise ValueError("record does not authenticate")
        self.key = next_key
        return plain


# ---- the peer --------------------------------------------------------------

class Peer:
    def __init__(self, sock, passphrase, is_client=True):
        self.sock = sock
        self.passphrase = passphrase.encode()
        self.is_client = is_client

    def read(self, n):
        data = b""
        while len(data) < n:
            piece = self.sock.recv(n - len(data))
            if not piece:
                raise EOFError
            data += piece
        return data

    def handshake(self):
        secret, rnd = os.urandom(32), os.urandom(16)
        if self.is_client:
            hello = self.read(24)
            assert hello[:8] == MAGIC, hello
            sid = hello[8:] + rnd
            g = cpace_generator(self.passphrase, b"term_chat/2", sid)
            ya = x25519(secret, g)
            self.sock.sendall(MAGIC + rnd + ya)
            yb, tag = self.read(32), self.read(64)
            isk = cpace_isk(x25519(secret, yb), sid, ya, yb)
            if tag != cpace_tag(isk, sid, yb, b"server"):
                raise PermissionError("server does not know the passphrase")
            self.sock.sendall(cpace_tag(isk, sid, ya, b"client"))
        else:
            self.sock.sendall(MAGIC + rnd)
            hello = self.read(24)
            assert hello[:8] == MAGIC, hello
            ya, sid = self.read(32), rnd + hello[8:]
            yb = x25519(secret, cpace_generator(self.passphrase, b"term_chat/2", sid))
            isk = cpace_isk(x25519(secret, ya), sid, ya, yb)
            self.sock.sendall(yb + cpace_tag(isk, sid, yb, b"server"))
            if self.read(64) != cpace_tag(isk, sid, ya, b"client"):
                raise PermissionError("client does not know the passphrase")
        c2s, s2c = record_keys(isk, sid)
        self.tx = Cipher(c2s if self.is_client else s2c)
        self.rx = Cipher(s2c if self.is_client else c2s)
        return self

    def send(self, rtype, payload=b""):
        self.sock.sendall(self.tx.seal(bytes([rtype]) + payload))

    def recv(self):
        head = self.read(4)
        tag = self.read(16)
        plain = self.rx.open(head, tag, self.read(struct.unpack("!I", head)[0]))
        return plain[0], plain[1:]

    def recv_type(self, wanted):
        while True:
            rtype, payload = self.recv()
            if rtype == wanted:
                return payload

    def offer(self, file_id, name, size):
        self.send(OFFER, struct.pack("!II", file_id, size) + name)
