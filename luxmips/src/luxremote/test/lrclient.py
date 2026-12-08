#!/usr/bin/env python3
"""A LuxRemote client in plain Python (sockets, hmac): the same pairing and command framing as
the page, for tests and latency measurements on the laptop.

    c = Client("luxmips.local", 8320, token)   # pairs; raises on "denied"
    c.cmd("k r 103 1"); c.cmd("k r 103 0")      # a key on the remote device
    c.recv("state")                             # the next message of that type
"""
import base64, hashlib, hmac, json, os, socket, struct, time


class Denied(Exception):
    pass


class Client:
    def __init__(self, host, port, token, timeout=5.0, pair=True):
        self.host, self.port, self.token, self.seq = host, port, token, 0
        self.s = socket.create_connection((host, port), timeout=timeout)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(("GET /ws HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (host, port, key)).encode())
        hdr = b""
        while b"\r\n\r\n" not in hdr:
            d = self.s.recv(1)
            if not d:
                raise ConnectionError("closed during the handshake")
            hdr += d
        self.status = hdr.split(b"\r\n")[0].decode()
        if " 101 " not in self.status:
            raise ConnectionError(self.status)
        want = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        assert ("Sec-WebSocket-Accept: " + want).encode() in hdr, "bad Sec-WebSocket-Accept"
        self.buf = b""
        self.pending = []
        hello = self.hello = self.recv("hello")
        self.sn = hello["n"]
        if pair:
            self.pair()

    def pair(self, token=None):
        tok = (token or self.token).encode()
        cn = os.urandom(16).hex()
        mac = hmac.new(tok, ("auth:%s:%s" % (self.sn, cn)).encode(), hashlib.sha256).hexdigest()
        self.send_raw("auth %s %s" % (cn, mac))
        m = self.recv(("ok", "denied"))
        if m["t"] == "denied":
            raise Denied()
        proof = hmac.new(tok, ("srv:%s:%s" % (self.sn, cn)).encode(), hashlib.sha256).hexdigest()[:32]
        assert m["proof"] == proof, "the server's proof is wrong"
        self.key = hmac.new(tok, ("sess:%s:%s" % (self.sn, cn)).encode(), hashlib.sha256).digest()
        self.host_name = m.get("host")
        return m

    def send_raw(self, text, op=1):
        data = text.encode() if isinstance(text, str) else text
        mask = os.urandom(4)
        n = len(data)
        h = bytes([0x80 | op]) + (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack(">H", n))
        self.s.sendall(h + mask + bytes(b ^ mask[i & 3] for i, b in enumerate(data)))

    def cmd(self, c, seq=None, key=None):
        self.seq = seq if seq is not None else self.seq + 1
        mac = hmac.new(key or self.key, ("%d %s" % (self.seq, c)).encode(), hashlib.sha256).hexdigest()[:16]
        self.send_raw("%d %s %s" % (self.seq, mac, c))

    def _frame(self, timeout):
        self.s.settimeout(timeout)
        while True:
            if len(self.buf) >= 2:
                n, hl = self.buf[1] & 127, 2
                if n == 126:            # 16-bit length
                    n, hl = (struct.unpack(">H", self.buf[2:4])[0] if len(self.buf) >= 4 else None), 4
                elif n == 127:          # 64-bit length (the app list in every language)
                    n, hl = (struct.unpack(">Q", self.buf[2:10])[0] if len(self.buf) >= 10 else None), 10
                if n is not None and len(self.buf) >= hl + n:
                    op, data = self.buf[0] & 15, self.buf[hl:hl + n]
                    self.buf = self.buf[hl + n:]
                    return op, data
            d = self.s.recv(65536)
            if not d:
                raise ConnectionError("closed")
            self.buf += d

    def recv(self, types=None, timeout=5.0):
        if isinstance(types, str):
            types = (types,)
        for i, m in enumerate(self.pending):
            if types is None or m.get("t") in types:
                return self.pending.pop(i)
        end = time.time() + timeout
        while True:
            op, data = self._frame(max(0.01, end - time.time()))
            if op == 8:
                raise ConnectionError("closed by the server")
            if op != 1:
                continue
            m = json.loads(data)
            if types is None or m.get("t") in types:
                return m
            self.pending.append(m)

    def close(self):
        try:
            self.send_raw(b"", op=8)
        except OSError:
            pass
        self.s.close()
