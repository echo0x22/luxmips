"""vf320sh file transfers over fake transports: HCRTOS fileput and OTA framing and their failure
modes, checked UART commands and transfers, and the SSH/scp command lines."""
import hashlib
import importlib.util
import os
from pathlib import Path
import socket
import stat
import tempfile
import threading
import time
import unittest
from unittest import mock
import zlib


spec = importlib.util.spec_from_file_location(
    "vf320_transport", Path(__file__).resolve().parents[1] / "vf320sh.py")
vf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vf)


class EchoingTransport:
    name = "uart"

    def __init__(self, rc=0):
        self.rc = rc
        self.sent = bytearray()
        self.reply = []

    def send(self, data):
        self.sent.extend(data)
        if self.sent.endswith(b"\r"):
            command = bytes(self.sent).decode("utf-8", "replace")
            marker = command.split("__VF320_RC_", 1)[1].split("__", 1)[0]
            token = f"__VF320_RC_{marker}__"
            # The shell echoes the complete command, including the token. Only
            # the standalone result line is authoritative.
            self.reply.extend([
                command.encode(),
                f"Linux\r\n{token}{self.rc}\r\n/ # ".encode(),
            ])

    def recv(self, timeout=0.3):
        return self.reply.pop(0) if self.reply else b""


class FileputTransport:
    name = "telnet"

    def __init__(self, expected, *, fail_after=False):
        self.expected = expected
        self.fail_after = fail_after
        self.command = None
        self.payload = bytearray()
        self.commands = []
        self.payloads = []
        self.reply = [b"vf320> "]
        self.closed = False
        self.bounded_calls = 0

    def send(self, data):
        if data.startswith(b"echo __VF320_SYNC_"):
            token = data.split(b"echo ", 1)[1].rstrip(b"\n")
            self.reply.append(token + b"\r\nvf320> ")
            return
        if data.startswith(b"fileput "):
            self.command = data
            self.commands.append(data)
            self.payload = bytearray()
            self.payloads.append(self.payload)
            fields = data.rstrip(b"\r").split(b" ")
            self.size = int(fields[-2])
            self.crc = int(fields[-1], 16)
            self.reply.append(f"FILEPUT READY {self.size}\r\n".encode())
            return
        self.payload.extend(data)
        if len(self.payload) == self.size:
            if self.fail_after:
                self.reply.append(b"FILEPUT ERROR readback-crc\r\nvf320> ")
            else:
                self.reply.append(
                    f"FILEPUT OK {self.size} {self.crc:08x}\r\nvf320> ".encode())

    def recv(self, timeout=0.3):
        return self.reply.pop(0) if self.reply else b""

    def send_bounded(self, data, timeout):
        self.bounded_calls += 1
        self.send(data)

    def close(self):
        self.closed = True


class OtaTransport:
    name = "telnet"

    def __init__(self, expected, terminal=None, *, ready=True):
        self.expected = expected
        self.terminal = terminal
        self.ready = ready
        self.command = None
        self.payload = bytearray()
        self.reply = [b"vf320> "]
        self.closed = False
        self.bounded_calls = 0

    def send_bounded(self, data, timeout):
        self.bounded_calls += 1
        if self.command is None:
            self.command = bytes(data)
            if self.ready:
                self.reply.append(
                    f"otapush: streaming {len(self.expected)} bytes into RAM - "
                    "send the file now...\r\n".encode())
            return
        self.payload.extend(data)
        if len(self.payload) == len(self.expected) and self.terminal is not None:
            self.reply.extend(self.terminal)

    def recv(self, timeout=0.3):
        return self.reply.pop(0) if self.reply else b""

    def close(self):
        self.closed = True


class Vf320TransferTests(unittest.TestCase):
    def test_hcrtos_fileput_waits_for_delayed_banner_prompt_before_command(self):
        class DelayedBannerTransport(FileputTransport):
            def __init__(self, expected):
                super().__init__(expected)
                self.reply = []
                self.banner = [b"", b"HCRTOS shell ready\r\n", b"vf320> "]

            def recv(self, timeout=0.3):
                if self.banner:
                    return self.banner.pop(0)
                return super().recv(timeout)

        payload = bytes(range(256)) * 2
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "payload.bin"
            source.write_bytes(payload)
            transport = DelayedBannerTransport(payload)
            result = vf.hcrtos_verified_put_file(
                transport, source, "/media/sda1/payload.bin", timeout=0.1)

        self.assertEqual(bytes(transport.payload), payload)
        self.assertEqual(result.size, len(payload))
        self.assertTrue(transport.command.startswith(b"fileput "))

    def test_hcrtos_fileput_syncs_when_prompt_was_consumed_and_reuses_connection(self):
        first = b"first-payload"
        second = b"second-payload"
        with tempfile.TemporaryDirectory() as td:
            first_path = Path(td) / "first.bin"
            second_path = Path(td) / "second.bin"
            first_path.write_bytes(first)
            second_path.write_bytes(second)
            transport = FileputTransport(first)
            transport.reply.clear()  # caller already consumed the initial prompt
            vf.hcrtos_verified_put_file(
                transport, first_path, "/media/sda1/first.bin", timeout=0.1)
            transport.expected = second
            vf.hcrtos_verified_put_file(
                transport, second_path, "/media/sda1/second.bin", timeout=0.1)

        self.assertEqual(len(transport.commands), 2)
        self.assertEqual([bytes(payload) for payload in transport.payloads], [first, second])
        self.assertFalse(transport.closed)

    def test_hcrtos_ota_requires_ready_and_both_terminal_success_markers(self):
        payload = bytes(range(256)) * 3 + b"\xff\x00ota"
        terminal = [b"flashing (CRC-verified)...\r\n", b"hcfota returned 0\r\n",
                    b"OTA OK -> rebooting into new firmware\r\n"]
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "HCFOTA.bin"
            source.write_bytes(payload)
            transport = OtaTransport(payload, terminal)
            result = vf.hcrtos_checked_ota(
                transport, source, chunk_bytes=127, ready_timeout=0.1,
                send_timeout=0.1, flash_timeout=0.1)

        self.assertEqual(transport.command, f"otapush {len(payload)}\n".encode())
        self.assertEqual(bytes(transport.payload), payload)
        self.assertEqual(result.size, len(payload))
        self.assertIn(b"hcfota returned 0", result.output)
        self.assertIn(b"OTA OK", result.output)
        self.assertFalse(transport.closed)

    def test_hcrtos_ota_timeout_before_ready_sends_no_payload_and_does_not_retry(self):
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "HCFOTA.bin"
            source.write_bytes(b"image")
            transport = OtaTransport(b"image", ready=False)
            with self.assertRaisesRegex(vf.RemoteTransferError, "ready|streaming"):
                vf.hcrtos_checked_ota(
                    transport, source, ready_timeout=0.001,
                    send_timeout=0.1, flash_timeout=0.1)

        self.assertEqual(transport.command, b"otapush 5\n")
        self.assertEqual(transport.bounded_calls, 1)
        self.assertEqual(transport.payload, b"")
        self.assertTrue(transport.closed)

    def test_hcrtos_ota_ambiguous_eof_after_partial_success_is_failure_without_retry(self):
        class EofTransport(OtaTransport):
            def recv(self, timeout=0.3):
                if self.reply:
                    return self.reply.pop(0)
                if len(self.payload) == len(self.expected):
                    return None
                return b""

        payload = b"ota-image"
        terminal = [b"hcfota returned 0\r\n"]
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "HCFOTA.bin"
            source.write_bytes(payload)
            transport = EofTransport(payload, terminal)
            with self.assertRaisesRegex(vf.RemoteTransferError, "closed|OTA OK"):
                vf.hcrtos_checked_ota(
                    transport, source, ready_timeout=0.1,
                    send_timeout=0.1, flash_timeout=0.1)

        self.assertEqual(transport.command, f"otapush {len(payload)}\n".encode())
        self.assertEqual(bytes(transport.payload), payload)
        self.assertEqual(transport.bounded_calls, 2)
        self.assertTrue(transport.closed)

    def test_hcrtos_ota_partial_terminal_status_times_out_without_retry(self):
        payload = b"ota-image"
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "HCFOTA.bin"
            source.write_bytes(payload)
            transport = OtaTransport(payload, [b"hcfota returned 0\r\n"])
            with self.assertRaisesRegex(vf.RemoteTransferError, "timed out.*OTA OK"):
                vf.hcrtos_checked_ota(
                    transport, source, ready_timeout=0.1,
                    send_timeout=0.1, flash_timeout=0.001)

        self.assertEqual(transport.command, f"otapush {len(payload)}\n".encode())
        self.assertEqual(bytes(transport.payload), payload)
        self.assertEqual(transport.bounded_calls, 2)
        self.assertTrue(transport.closed)

    def test_hcrtos_ota_rejects_nonzero_updater_result(self):
        payload = b"ota-image"
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "HCFOTA.bin"
            source.write_bytes(payload)
            transport = OtaTransport(payload, [b"hcfota returned -5\r\n",
                                                       b"OTA FAILED\r\n"])
            with self.assertRaisesRegex(vf.RemoteTransferError, "returned -5"):
                vf.hcrtos_checked_ota(
                    transport, source, ready_timeout=0.1,
                    send_timeout=0.1, flash_timeout=0.1)
        self.assertTrue(transport.closed)

    def test_hcrtos_fileput_streams_binary_and_requires_verified_ack(self):
        payload = bytes(range(256)) * 5 + b"\xff\x00\r\nend"
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "kernel.prism"
            source.write_bytes(payload)
            transport = FileputTransport(payload)
            result = vf.hcrtos_verified_put_file(
                transport, source, "/media/sda1/kernel.prism", chunk_bytes=127)

        self.assertEqual(bytes(transport.payload), payload)
        self.assertEqual(
            transport.command,
            (f"fileput /media/sda1/kernel.prism {len(payload)} "
             f"{zlib.crc32(payload) & 0xffffffff:08x}\r").encode())
        self.assertEqual(result.size, len(payload))
        self.assertEqual(result.crc32, zlib.crc32(payload) & 0xffffffff)
        self.assertGreater(transport.bounded_calls, 1)

    def test_hcrtos_fileput_rejects_server_error(self):
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "dtb.bin"
            source.write_bytes(b"dtb")
            transport = FileputTransport(b"dtb", fail_after=True)
            with self.assertRaisesRegex(vf.RemoteTransferError, "readback-crc"):
                vf.hcrtos_verified_put_file(transport, source, "/media/sda1/dtb.bin")
            self.assertTrue(transport.closed)

    def test_hcrtos_fileput_never_spills_growth_into_shell_input(self):
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "growing.bin"
            source.write_bytes(b"original-extra")
            transport = FileputTransport(b"original")
            with mock.patch.object(vf, "_file_crc32", return_value=(8, 0x12345678)):
                with self.assertRaisesRegex(vf.RemoteTransferError, "local file changed"):
                    vf.hcrtos_verified_put_file(
                        transport, source, "/media/sda1/growing.bin", chunk_bytes=3)
        self.assertEqual(bytes(transport.payload), b"original")
        self.assertTrue(transport.closed)

    def test_hcrtos_fileput_stalled_socket_has_overall_send_deadline(self):
        client, server = socket.socketpair()
        client.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
        transport = vf.TelnetTransport("unused")
        transport._sock = client
        server_done = threading.Event()

        def stalled_server():
            try:
                server.sendall(b"vf320> ")
                sync = bytearray()
                while not sync.endswith(b"\n"):
                    sync.extend(server.recv(512))
                token = bytes(sync).split(b"echo ", 1)[1].rstrip(b"\n")
                server.sendall(token + b"\r\nvf320> ")
                command = bytearray()
                while not command.endswith(b"\r"):
                    command.extend(server.recv(512))
                size = int(command.rstrip(b"\r").split(b" ")[-2])
                server.sendall(f"FILEPUT READY {size}\r\n".encode())
                server_done.wait(1.0)  # deliberately never consume the payload
            finally:
                server.close()

        thread = threading.Thread(target=stalled_server)
        thread.start()
        try:
            with tempfile.TemporaryDirectory() as td:
                source = Path(td) / "large.bin"
                source.write_bytes(b"x" * (4 * 1024 * 1024))
                started = time.monotonic()
                with self.assertRaises(TimeoutError):
                    vf.hcrtos_verified_put_file(
                        transport, source, "/media/sda1/large.bin",
                        chunk_bytes=1024 * 1024, timeout=0.05)
                elapsed = time.monotonic() - started
            self.assertLess(elapsed, 0.8)
            self.assertIsNone(transport._sock)
        finally:
            server_done.set()
            thread.join(timeout=2)

    def test_hcrtos_fileput_rejects_unsafe_destination_before_transport(self):
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "payload"
            source.write_bytes(b"payload")
            for remote in ("/etc/passwd", "/media/sda1/../bad", "/media/file",
                           "/tmp", "/tmp/bad name", "relative"):
                transport = FileputTransport(b"payload")
                with self.subTest(remote=remote), self.assertRaises(ValueError):
                    vf.hcrtos_verified_put_file(transport, source, remote)
                self.assertIsNone(transport.command)

    def test_remote_path_rejects_shell_and_scp_metacharacters(self):
        self.assertEqual(vf._remote_path("/var/lib/prism/ultraupgrade/r1/payload.bin"),
                         "/var/lib/prism/ultraupgrade/r1/payload.bin")
        for path in ("/var/lib/bad name", "/var/lib/$bad", "/var/lib/../bad",
                     "/var/lib//bad", "/var/lib/bad:target", "relative/path"):
            with self.subTest(path=path), self.assertRaises(ValueError):
                vf._remote_path(path)

    def test_checked_uart_command_ignores_marker_in_echoed_input(self):
        transport = EchoingTransport()
        with mock.patch.object(vf.secrets, "token_hex", return_value="a1b2c3d4"), \
             mock.patch.object(vf.time, "sleep", return_value=None):
            result = vf.agent_checked_command(transport, "uname -s")
        self.assertEqual(result.returncode, 0)
        self.assertIn(b"Linux", result.stdout)
        self.assertNotIn(b"__VF320_RC_", result.stdout)

    def test_checked_uart_command_raises_with_remote_exit_code(self):
        transport = EchoingTransport(rc=17)
        with mock.patch.object(vf.secrets, "token_hex", return_value="badc0ffe"), \
             mock.patch.object(vf.time, "sleep", return_value=None):
            with self.assertRaises(vf.RemoteCommandError) as caught:
                vf.agent_checked_command(transport, "false")
        self.assertEqual(caught.exception.returncode, 17)

    def test_uart_transfer_stages_hash_check_before_rename(self):
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "payload.bin"
            source.write_bytes(b"payload\x00bytes")
            calls = []

            def checked(_transport, command, **_kwargs):
                calls.append(command)
                return vf.CheckedResult(b"", 0)

            with mock.patch.object(vf, "agent_checked_command", side_effect=checked):
                vf.agent_verified_put_file(object(), source,
                                           "/var/lib/prism/ultraupgrade/r1/payload.bin",
                                           chunk_bytes=6)

        joined = "\n".join(calls)
        digest = hashlib.sha256(b"payload\x00bytes").hexdigest()
        self.assertIn(digest, joined)
        self.assertIn("base64 -d", joined)
        self.assertLess(joined.index("sha256sum"), joined.index("mv "))
        self.assertNotIn("/tmp/", joined)

    def test_ssh_checked_command_uses_safe_host_key_policy(self):
        with tempfile.TemporaryDirectory() as td:
            td = Path(td)
            argv_log = td / "argv.log"
            fake_ssh = td / "ssh"
            fake_ssh.write_text(
                "#!/usr/bin/env python3\n"
                "import os, re, sys\n"
                "open(os.environ['ARGV_LOG'], 'w').write('\\n'.join(sys.argv[1:]))\n"
                "m = re.search(r'(__VF320_RC_[0-9a-f]+__)', sys.argv[-1])\n"
                "print('Linux')\n"
                "print(m.group(1) + '0')\n"
            )
            fake_ssh.chmod(fake_ssh.stat().st_mode | stat.S_IXUSR)
            with mock.patch.dict(os.environ, {"ARGV_LOG": str(argv_log)}), \
                 mock.patch.object(vf.secrets, "token_hex", return_value="01234567"):
                result = vf.ssh_checked_command(
                    "projector.local", "uname -s", user="root", port=2222,
                    identity=td / "id", ssh_bin=str(fake_ssh))

            argv = argv_log.read_text().splitlines()
        self.assertEqual(result.stdout.strip(), b"Linux")
        self.assertIn("BatchMode=yes", argv)
        self.assertIn("StrictHostKeyChecking=accept-new", argv)
        self.assertNotIn("StrictHostKeyChecking=no", argv)
        self.assertIn("root@projector.local", argv)

    def test_ssh_transfer_stops_when_scp_fails(self):
        with tempfile.TemporaryDirectory() as td:
            td = Path(td)
            source = td / "payload"
            source.write_bytes(b"payload")
            fake_scp = td / "scp"
            fake_scp.write_text("#!/bin/sh\nexit 9\n")
            fake_scp.chmod(fake_scp.stat().st_mode | stat.S_IXUSR)
            with self.assertRaises(vf.RemoteTransferError):
                vf.ssh_verified_put_file(
                    "projector.local", source,
                    "/var/lib/prism/ultraupgrade/r1/payload",
                    scp_bin=str(fake_scp), ssh_bin="/does/not/run")

    def test_ssh_transfer_requests_legacy_scp_for_dropbear(self):
        with tempfile.TemporaryDirectory() as td:
            td = Path(td)
            source = td / "payload"
            source.write_bytes(b"payload")
            argv_log = td / "scp.argv"
            fake_scp = td / "scp"
            fake_scp.write_text(
                "#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$ARGV_LOG\"\nexit 9\n")
            fake_scp.chmod(fake_scp.stat().st_mode | stat.S_IXUSR)
            with mock.patch.dict(os.environ, {"ARGV_LOG": str(argv_log)}):
                with self.assertRaises(vf.RemoteTransferError):
                    vf.ssh_verified_put_file(
                        "projector.local", source,
                        "/var/lib/prism/ultraupgrade/r1/payload",
                        scp_bin=str(fake_scp), ssh_bin="/does/not/run")
            self.assertIn("-O", argv_log.read_text().splitlines())

    def test_ssh_transfer_timeout_cleans_only_its_partial_file(self):
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "payload"
            source.write_bytes(b"payload")
            with mock.patch.object(vf.secrets, "token_hex", return_value="89abcdef"), \
                 mock.patch.object(vf.subprocess, "run", side_effect=vf.subprocess.TimeoutExpired("scp", 2)), \
                 mock.patch.object(vf, "ssh_checked_command") as remote:
                with self.assertRaisesRegex(vf.RemoteTransferError, "SCP transport failed"):
                    vf.ssh_verified_put_file("luxmips.local", source, "/tmp/test", timeout=2)
            remote.assert_called_once_with("luxmips.local", "rm -f /tmp/test.part-89abcdef",
                                           user="root", port=22, identity=None, ssh_bin="ssh", timeout=2)


if __name__ == "__main__":
    unittest.main()
