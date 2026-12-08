"""Retired diagnostics must never reach firmware with the old loud parser."""
import contextlib
import importlib.util
import io
from pathlib import Path
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location(
    "vf320_retired_audio", Path(__file__).resolve().parents[1] / "vf320sh.py")
vf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vf)


class NoDeviceIO:
    def recv(self, *args, **kwargs):
        raise AssertionError("rejected command reached device receive")

    def send(self, *args, **kwargs):
        raise AssertionError("rejected command reached device transmit")


class RetiredAudioTests(unittest.TestCase):
    def test_legacy_commands_and_new_syntax_on_old_name_never_reach_device(self):
        for command in ("vfaudio", "vfaudio 101 1", "vfaudio play 5",
                        "  vfpcm /tmp/test.pcm", "btamp", "\tvfaudio\t101\t1",
                        "help\nvfaudio 101 1", "help\rvfpcm /tmp/test.pcm",
                        "help\r\n btamp"):
            with self.subTest(command=command), self.assertRaisesRegex(ValueError, "retired"):
                vf.agent_exec(NoDeviceIO(), command)

    def test_unique_quiet_command_and_readonly_commands_are_transmitted(self):
        for command in ("vfquiet 5", "vfpreview /tmp/test.pcm", "uname", "echo vfaudio"):
            transport = object()
            with self.subTest(command=command), \
                    patch.object(vf, "agent_capture", side_effect=[b"", b"vf320> "]), \
                    patch.object(vf, "_agent_send") as send:
                self.assertEqual(vf.agent_exec(transport, command), b"vf320> ")
                send.assert_called_once_with(transport, command.encode() + b"\r")

    def test_exec_cli_rejects_before_connecting(self):
        stderr = io.StringIO()
        with patch("sys.argv", ["vf320sh", "--host", "192.0.2.1", "--exec", "vfaudio play 5"]), \
                patch.object(vf, "connect_transport", return_value=False) as connect, \
                contextlib.redirect_stderr(stderr), self.assertRaises(SystemExit) as stopped:
            vf.main()
        self.assertEqual(stopped.exception.code, 2)
        self.assertIn("retired", stderr.getvalue())
        connect.assert_not_called()


if __name__ == "__main__":
    unittest.main()
