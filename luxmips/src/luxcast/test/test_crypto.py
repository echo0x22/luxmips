#!/usr/bin/env python3
"""lxcrypto against Python's `cryptography` and the RFC vectors (host build: make host)."""
import ctypes, hashlib, hmac, os, sys
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305

lib = ctypes.CDLL(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "../build/host/liblxcrypto.so"))
B = ctypes.c_char_p

def sha(b):
    o = ctypes.create_string_buffer(32); lib.lx_sha256(B(b), len(b), o); return o.raw

def hm(k, m):
    st = ctypes.create_string_buffer(256); o = ctypes.create_string_buffer(32)
    lib.lx_hmac_init(st, B(k), len(k)); lib.lx_hmac_update(st, B(m), len(m)); lib.lx_hmac_final(st, o); return o.raw

def x(scalar, point=None):
    o = ctypes.create_string_buffer(32); r = lib.lx_x25519(o, B(scalar), B(point) if point else None); return r, o.raw

def seal(k, n, a, m):
    o = ctypes.create_string_buffer(len(m) + 16); lib.lx_aead_seal(B(k), B(n), B(a), len(a), B(m), len(m), o); return o.raw

def open_(k, n, a, c):
    o = ctypes.create_string_buffer(max(1, len(c) - 16)); r = lib.lx_aead_open(B(k), B(n), B(a), len(a), B(c), len(c) - 16, o)
    return r, o.raw[:len(c) - 16]

fails = 0
def check(name, ok):
    global fails
    if not ok: fails += 1; print("FAIL", name)

for n in [0, 1, 55, 56, 63, 64, 65, 127, 1000, 100000]:
    m = os.urandom(n)
    check(f"sha256 {n}", sha(m) == hashlib.sha256(m).digest())
    k = os.urandom(n % 97 + 1)
    check(f"hmac {n}", hm(k, m) == hmac.new(k, m, hashlib.sha256).digest())
check("hmac long key", hm(b"k" * 200, b"x") == hmac.new(b"k" * 200, b"x", hashlib.sha256).digest())

# RFC 7748 6.1
a = bytes.fromhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a")
check("rfc7748 pub", x(a)[1].hex() == "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a")
for i in range(40):
    s1, s2 = os.urandom(32), os.urandom(32)
    k1, k2 = X25519PrivateKey.from_private_bytes(s1), X25519PrivateKey.from_private_bytes(s2)
    p2 = k2.public_key().public_bytes_raw()
    check("x25519 pub", x(s2)[1] == p2)
    check("x25519 shared", x(s1, p2)[1] == k1.exchange(X25519PublicKey.from_public_bytes(p2)))
    rnd = os.urandom(32)                                         # any 32 bytes are a valid input
    try: ref = k1.exchange(X25519PublicKey.from_public_bytes(rnd))
    except Exception: ref = None
    r, out = x(s1, rnd)
    check("x25519 arbitrary", (ref is None and r == -1) or (ref == out and r == 0))
check("x25519 low order", x(os.urandom(32), bytes(32))[0] == -1)

# RFC 8439 2.8.2
key = bytes(range(0x80, 0xa0)); nonce = bytes.fromhex("070000004041424344454647")
aad = bytes.fromhex("50515253c0c1c2c3c4c5c6c7")
pt = b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it."
c = seal(key, nonce, aad, pt)
check("rfc8439 tag", c[-16:].hex() == "1ae10b594f09e26a7e902ecbd0600691")
for n in [0, 1, 15, 16, 17, 63, 64, 65, 1000, 70000]:
    k, no, a, m = os.urandom(32), os.urandom(12), os.urandom(n % 23), os.urandom(n)
    c = seal(k, no, a, m)
    check(f"aead {n}", c == ChaCha20Poly1305(k).encrypt(no, m, a))
    r, back = open_(k, no, a, c)
    check(f"aead open {n}", r == 0 and back == m)
    if n:
        bad = bytearray(c); bad[n // 2] ^= 1
        check(f"aead tamper {n}", open_(k, no, a, bytes(bad))[0] == -1)
print("test_crypto:", "OK" if not fails else f"{fails} failures")
sys.exit(1 if fails else 0)
