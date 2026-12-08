"""Batch-mode edges of vf320sh: a closed link, a refused push, a failed transfer, no prompt_toolkit.

No device I/O: every transport is a fake and no serial port or socket is opened.
"""
import contextlib
import importlib.util
import io
from pathlib import Path
import sys
import time
from types import SimpleNamespace
import unittest
from unittest import mock

SCRIPT = Path(__file__).resolve().parents[1] / "vf320sh.py"


def load(name):
    spec = importlib.util.spec_from_file_location(name, SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


vf = load("vf320_batch")


class ClosedLink:
    """recv() as UartTransport and TelnetTransport report EOF or a read error: None, at once."""
    name = "uart"

    def __init__(self, before=()):
        self.pending = list(before)
        self.reads_after_close = 0

    def recv(self, timeout=0.3):
        if self.pending:
            return self.pending.pop(0)
        self.reads_after_close += 1
        return None

    def send(self, data):
        raise AssertionError("a passive listener sent bytes")

    def reset_pulse(self, hold=0.35):
        raise AssertionError("a passive listener pulsed DTR/RTS")


def batch_args(**values):
    defaults = dict(reset=False, reset_hold=0.35, listen=None, follow_reenumeration=False,
                    tx_hex=None, put_file=None, remote_path=None, boot_os=None, no_reboot=False,
                    exec=None, stdin=False, cmd_timeout=1.0, settle=0.1, no_prompt=False)
    return SimpleNamespace(**{**defaults, **values})


class ListenTests(unittest.TestCase):
    def test_closed_link_ends_a_passive_listen_instead_of_spinning(self):
        link = ClosedLink(before=[b"boot line\r\n", b""])
        log = mock.Mock()
        output = io.StringIO()
        started = time.monotonic()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(io.StringIO()), \
             self.assertRaises(vf.Disconnected):
            vf.run_agent_batch(link, batch_args(listen=5.0), log)
        self.assertLess(time.monotonic() - started, 2.0)
        self.assertEqual(link.reads_after_close, 1)          # before: tens of thousands in 5 s
        self.assertEqual(output.getvalue(), "boot line\r\n")

    def test_silence_is_not_a_disconnect(self):
        quiet = mock.Mock()
        quiet.recv.side_effect = lambda timeout=0.3: time.sleep(0.02) or b""
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(vf.run_agent_batch(quiet, batch_args(listen=0.15), mock.Mock()), 0)
        quiet.send.assert_not_called()


class PushTests(unittest.TestCase):
    def tearDown(self):
        vf.bg_pause.clear()

    def test_refused_push_does_not_leave_the_background_reader_paused(self):
        uart = SimpleNamespace(name="uart")
        telnet = mock.Mock()
        telnet.name = "telnet"
        with contextlib.redirect_stdout(io.StringIO()):
            vf.do_push(uart, "", mock.Mock())
            self.assertFalse(vf.bg_pause.is_set())
            vf.do_push(telnet, "/nonexistent/vf320/HCFOTA.bin", mock.Mock())
            self.assertFalse(vf.bg_pause.is_set())
        telnet.send.assert_not_called()

    def test_lost_link_during_push_does_not_leave_it_paused_either(self):
        telnet = mock.Mock()
        telnet.name = "telnet"
        telnet.recv.return_value = None
        with contextlib.redirect_stdout(io.StringIO()), mock.patch.object(vf.time, "sleep"), \
             self.assertRaises(vf.Disconnected):
            vf.do_push(telnet, str(SCRIPT), mock.Mock())
        self.assertFalse(vf.bg_pause.is_set())


class BatchErrorTests(unittest.TestCase):
    def run_main(self, argv, failure):
        transport = mock.Mock()
        transport.name = "telnet"
        errors = io.StringIO()
        with mock.patch.object(vf.sys, "argv", ["vf320sh", *argv]), \
             mock.patch.object(vf, "SessionLog"), mock.patch.object(vf.atexit, "register"), \
             mock.patch.object(vf, "TelnetTransport", return_value=transport), \
             mock.patch.object(vf, "connect_transport", return_value=True), \
             mock.patch.object(vf, "run_agent_batch", side_effect=failure), \
             contextlib.redirect_stderr(errors), contextlib.redirect_stdout(io.StringIO()), \
             self.assertRaises(SystemExit) as stop:
            vf.main()
        transport.close.assert_called_once_with()
        return stop.exception.code, errors.getvalue()

    def test_failed_transfer_is_one_line_and_status_1(self):
        argv = ["--host", "192.0.2.7", "--no-color", "--exec", "uname"]
        for failure in (vf.RemoteTransferError("HCRTOS fileput failed: crc"),
                        vf.RemoteCommandError("prism install-file x", 3),
                        BrokenPipeError(32, "Broken pipe")):
            with self.subTest(failure=type(failure).__name__):
                code, text = self.run_main(argv, failure)
                self.assertEqual(code, 1)
                self.assertTrue(text.startswith("vf320sh batch: "), text)
                self.assertNotIn("Traceback", text)

    def test_disconnect_and_bad_argument_keep_status_2(self):
        argv = ["--host", "192.0.2.7", "--no-color", "--exec", "uname"]
        self.assertEqual(self.run_main(argv, vf.Disconnected())[0], 2)
        self.assertEqual(self.run_main(argv, ValueError("bad"))[0], 2)


class WithoutPromptToolkitTests(unittest.TestCase):
    def test_module_and_batch_helpers_load_and_the_terminal_says_what_is_missing(self):
        hidden = {name: None for name in list(sys.modules) if name.split(".")[0] == "prompt_toolkit"}
        hidden["prompt_toolkit"] = None                      # import raises ImportError
        with mock.patch.dict(sys.modules, hidden):
            bare = load("vf320_without_prompt_toolkit")
        self.assertIsNone(bare.PromptSession)
        self.assertEqual(bare._remote_path("/media/sda1/dtb.bin"), "/media/sda1/dtb.bin")
        self.assertEqual(list(bare.Vf320Completer().get_completions(
            SimpleNamespace(text_before_cursor="zz-no-such-command"), None)), [])
        transport = mock.Mock()
        transport.name = "telnet"
        output = io.StringIO()
        with mock.patch.object(bare.sys, "argv", ["vf320sh", "--host", "192.0.2.7", "--no-color"]), \
             mock.patch.object(bare, "SessionLog"), mock.patch.object(bare.atexit, "register"), \
             mock.patch.object(bare, "TelnetTransport", return_value=transport), \
             mock.patch.object(bare, "connect_transport", return_value=True), \
             contextlib.redirect_stdout(output), self.assertRaises(SystemExit) as stop:
            bare.main()
        self.assertEqual(stop.exception.code, 1)
        self.assertIn("prompt_toolkit", output.getvalue())
        transport.close.assert_called_once_with()
        transport.send.assert_not_called()


if __name__ == "__main__":
    unittest.main()
