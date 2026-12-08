"""ScreenStream 4.4's public PIN conversation and HTTP MJPEG endpoint."""
import base64
import hashlib
import http.server
import json
import select
import struct
import time
import urllib.parse


class LegacyScreenStream(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *args):
        pass

    def do_POST(self):
        self.server.posts.append(self.path)
        self.rfile.read(int(self.headers.get('Content-Length', 0)))
        self.send_error(404)

    def ws_reply(self, payload):
        data = json.dumps(payload, separators=(',', ':')).encode()
        assert len(data) < 126
        self.wfile.write(bytes((0x81, len(data))) + data)

    def ws_read(self):
        prefix = self.rfile.read(2)
        if len(prefix) != 2 or prefix[0] & 15 == 8:
            return None
        assert prefix[0] == 0x81 and prefix[1] & 128
        length = prefix[1] & 127
        if length == 126:
            length, = struct.unpack('>H', self.rfile.read(2))
        assert length < 512
        mask = self.rfile.read(4)
        return json.loads(bytes(b ^ mask[i % 4] for i, b in enumerate(self.rfile.read(length))))

    def do_GET(self):
        req = urllib.parse.urlsplit(self.path)
        sid = urllib.parse.parse_qs(req.query).get('clientId', [''])[0]
        if req.path == '/socket' and sid:
            key = self.headers['Sec-WebSocket-Key']
            accept = hashlib.sha1((key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest()
            self.send_response(101)
            self.send_header('Upgrade', 'websocket')
            self.send_header('Connection', 'Upgrade')
            self.send_header('Sec-WebSocket-Accept', base64.b64encode(accept).decode())
            self.end_headers()
            self.close_connection = True
            if self.ws_read() != {'type': 'CONNECT'}:
                return
            if self.server.stall:
                self.server.stalled.set()
                self.ws_read()
                self.server.released.set()
                return
            self.ws_reply({'type': 'UNAUTHORIZED'})
            msg = self.ws_read()
            self.server.attempts.append(sid)
            valid = hashlib.sha256((sid + self.server.pin).encode()).hexdigest()
            if msg != {'type': 'PIN', 'data': valid}:
                self.ws_reply({'type': 'UNAUTHORIZED', 'data': 'WRONG_PIN'})
                return
            self.server.authorized.add(sid)
            self.ws_reply({'type': 'STREAM_ADDRESS', 'data': {'enableButtons': False, 'streamAddress': 'abcdef0123456789.mjpeg'}})
            while not self.server.close_control.is_set():
                if select.select([self.connection], [], [], .1)[0]:
                    self.ws_read()
                    break
            self.server.authorized.discard(sid)
            return
        self.server.media_requests.append(req.path)
        if req.path != '/abcdef0123456789.mjpeg' or sid not in self.server.authorized:
            self.send_error(403)
            return
        self.send_response(200)
        self.send_header('Content-Type', 'multipart/x-mixed-replace; boundary=pictures')
        self.end_headers()
        try:
            while sid in self.server.authorized:
                frame = self.server.picture
                self.wfile.write(b'--pictures\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n' % len(frame) + frame + b'\r\n')
                time.sleep(.04)
        except OSError:
            pass
