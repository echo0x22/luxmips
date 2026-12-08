"""Binary HCRTOS cat framing must not interpret arbitrary file bytes as prompts."""
import importlib.util
from pathlib import Path
import time
import unittest


spec = importlib.util.spec_from_file_location(
    "vf320_read", Path(__file__).resolve().parents[1] / "vf320sh.py")
vf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vf)


class ReadTransport:
    name = "telnet"

    def __init__(self, chunks, *, disconnected=False, sync=True):
        self.chunks = list(chunks)
        self.disconnected = disconnected
        self.sync = sync
        self.reply = [b"old banner\r\nvf320> "]
        self.commands = []
        self.closed = False
        self.read_started = False

    def send_bounded(self, data, timeout):
        if timeout <= 0:
            raise TimeoutError("send deadline")
        self.commands.append(data)
        if data.startswith(b"echo __VF320_SYNC_"):
            if self.sync:
                token = data.removeprefix(b"echo ").rstrip(b"\n")
                self.reply.extend([token[:7], token[7:] + b"\r\nvf", b"320> "])
        elif data.startswith(b"cat "):
            self.read_started = True
            self.reply.extend(self.chunks)
        else:
            raise AssertionError(data)

    def recv(self, timeout=0.3):
        if self.reply:
            return self.reply.pop(0)
        if self.read_started and self.disconnected:
            return None
        time.sleep(min(timeout, 0.002))
        return b""

    def close(self):
        self.closed = True


class HcrtosReadTests(unittest.TestCase):
    def test_fragmented_binary_keeps_null_iac_and_embedded_prompt(self):
        payload = bytes(range(256)) + b"\r\nvf320> \x00\xfftail"
        framed = payload + b"\r\nvf320> "
        transport = ReadTransport([framed[i:i + 3] for i in range(0, len(framed), 3)])
        self.assertEqual(vf.hcrtos_read_file(
            transport, "/dev/mtdblock1", len(payload), timeout=1), payload)
        self.assertEqual(transport.commands[-1], b"cat /dev/mtdblock1\r")
        self.assertEqual(len(transport.commands), 2)
        self.assertFalse(transport.closed)

    def test_empty_file_and_reusing_synchronized_connection(self):
        transport = ReadTransport([b"\r\nvf320> "])
        for _ in range(2):
            self.assertEqual(vf.hcrtos_read_file(
                transport, "/media/sda1/empty.bin", 0, timeout=1), b"")
        self.assertEqual(len(transport.commands), 4)
        self.assertFalse(transport.closed)

    def test_truncated_payload_or_trailer_closes_on_timeout(self):
        for chunks in ([b"short"], [b"data\r\nvf"]):
            with self.subTest(chunks=chunks):
                transport = ReadTransport(chunks)
                with self.assertRaisesRegex(vf.RemoteTransferError, "timed out|short"):
                    vf.hcrtos_read_file(transport, "/tmp/blob", 4, timeout=0.02)
                self.assertTrue(transport.closed)

    def test_prompt_inside_short_payload_does_not_complete_read(self):
        transport = ReadTransport([b"\r\nvf320> "])
        with self.assertRaisesRegex(vf.RemoteTransferError, "timed out|short"):
            vf.hcrtos_read_file(transport, "/tmp/blob", 100, timeout=0.02)
        self.assertTrue(transport.closed)

    def test_failed_read_retains_unvalidated_bytes_for_diagnosis(self):
        partial = b"\x00\xffpayload\r\nvf320> "
        transport = ReadTransport([partial])
        with self.assertRaises(vf.HcrtosReadError) as caught:
            vf.hcrtos_read_file(transport, "/dev/mtdblock1", 0x96000, timeout=0.02)
        error = caught.exception
        self.assertEqual(error.partial_data, partial)
        self.assertEqual(error.remote_path, "/dev/mtdblock1")
        self.assertEqual(error.expected_size, 0x96000)
        self.assertTrue(transport.closed)

    def test_disconnect_before_or_after_trailer_is_not_success(self):
        for chunks in ([b"da"], [b"data\r\nvf320> "]):
            with self.subTest(chunks=chunks):
                transport = ReadTransport(chunks, disconnected=True)
                with self.assertRaisesRegex(vf.RemoteTransferError, "closed|disconnect"):
                    vf.hcrtos_read_file(transport, "/tmp/blob", 4, timeout=1)
                self.assertTrue(transport.closed)

    def test_wrong_trailer_and_extra_bytes_close_connection(self):
        for chunks in ([b"data\r\nwrong> "],
                       [b"dataX\r\nvf320> "],
                       [b"data\r\nvf320> extra"],
                       [b"data\r\nvf320> ", b"late-extra"]):
            with self.subTest(chunks=chunks):
                transport = ReadTransport(chunks)
                with self.assertRaisesRegex(vf.RemoteTransferError, "trailer|extra|length"):
                    vf.hcrtos_read_file(transport, "/tmp/blob", 4, timeout=1)
                self.assertTrue(transport.closed)

    def test_failure_to_sync_never_sends_cat_and_closes_connection(self):
        transport = ReadTransport([], sync=False)
        with self.assertRaises(vf.RemoteTransferError):
            vf.hcrtos_read_file(transport, "/tmp/blob", 4, timeout=0.02)
        self.assertEqual(len(transport.commands), 1)
        self.assertTrue(transport.closed)

    def test_invalid_arguments_never_open_protocol(self):
        cases = [
            ("relative", 1, 1), ("/tmp/../x", 1, 1), ("/tmp/a\nreboot", 1, 1),
            ("/tmp/a b", 1, 1), ("/tmp/a;reboot", 1, 1), ("/tmp//x", 1, 1),
            ("/tmp/" + "x" * 181, 1, 1), ("/tmp/x", -1, 1),
            ("/tmp/x", 32 * 1024 * 1024 + 1, 1), ("/tmp/x", 1.5, 1),
            ("/tmp/x", True, 1), ("/tmp/x", 1, 0), ("/tmp/x", 1, -1),
            ("/tmp/x", 1, float("nan")), ("/tmp/x", 1, float("inf")),
        ]
        for path, size, timeout in cases:
            with self.subTest(path=path, size=size, timeout=timeout):
                transport = ReadTransport([])
                with self.assertRaises(ValueError):
                    vf.hcrtos_read_file(transport, path, size, timeout=timeout)
                self.assertEqual(transport.commands, [])
                self.assertFalse(transport.closed)
        transport = ReadTransport([])
        transport.name = "uart"
        with self.assertRaises(ValueError):
            vf.hcrtos_read_file(transport, "/tmp/x", 1)
        self.assertEqual(transport.commands, [])


if __name__ == "__main__":
    unittest.main()
