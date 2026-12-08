"""vf320sh's factory-firmware HTTP helpers against a local server: settings read, raw binary
upload, error handling and no redirect to another host."""
import importlib.util
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import threading
import unittest


spec = importlib.util.spec_from_file_location('vf320_transport', Path(__file__).resolve().parents[1] / 'vf320sh.py')
vf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vf)


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200 if self.path == '/setting_get' else 404)
        self.end_headers()
        self.wfile.write(b'{"product":"HC16D3100V10","version":2506161647}')

    def do_POST(self):
        self.server.received = (self.path, self.rfile.read(int(self.headers['Content-Length'])))
        self.send_response(200)
        self.end_headers()
        self.wfile.write(b'{"status":0}')

    def log_message(self, *_):
        pass


class HttpTests(unittest.TestCase):
    def setUp(self):
        self.server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()

    def test_read_factory_settings_without_telnet(self):
        data = vf.http_request('127.0.0.1', '/setting_get', port=self.server.server_port)
        self.assertIn(b'HC16D3100V10', data)

    def test_raw_upload_preserves_binary(self):
        payload = b'\x00\xffbinary\r\n\x00'
        vf.http_request('127.0.0.1', '/upload_submit', body=payload, port=self.server.server_port)
        self.assertEqual(self.server.received, ('/upload_submit', payload))

    def test_http_errors_are_failures(self):
        with self.assertRaises(ValueError):
            vf.http_request('127.0.0.1', '/absent', port=self.server.server_port)

    def test_path_cannot_redirect_to_another_host(self):
        with self.assertRaises(ValueError):
            vf.http_request('127.0.0.1', 'http://different/setting_get', port=self.server.server_port)


if __name__ == '__main__':
    unittest.main()
