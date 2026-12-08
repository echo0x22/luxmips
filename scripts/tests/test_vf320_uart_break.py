"""UART BREAK must release TX without ever changing the modem control lines."""
import importlib.util
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import call, patch


spec = importlib.util.spec_from_file_location(
    "vf320_uart_break", Path(__file__).resolve().parents[1] / "vf320sh.py")
vf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vf)


class UartBreakTests(unittest.TestCase):
    def setUp(self):
        self.transport = vf.UartTransport()
        self.transport._fd = 19  # mock only; no port is opened
        self.constants = SimpleNamespace(TIOCSBRK=0x5427, TIOCCBRK=0x5428)

    def test_default_and_max_duration_only_assert_and_clear_break(self):
        for duration in (None, 5):
            with self.subTest(duration=duration), \
                    patch.object(vf, "termios", self.constants), \
                    patch("fcntl.ioctl") as ioctl, patch.object(vf.time, "sleep") as sleep:
                if duration is None:
                    self.transport.send_break()
                else:
                    self.transport.send_break(duration)
                self.assertEqual(ioctl.call_args_list, [call(19, 0x5427), call(19, 0x5428)])
                sleep.assert_called_once_with(0.25 if duration is None else duration)

    def test_interrupted_sleep_still_clears_break(self):
        with patch.object(vf, "termios", self.constants), patch("fcntl.ioctl") as ioctl, \
                patch.object(vf.time, "sleep", side_effect=KeyboardInterrupt):
            with self.assertRaises(KeyboardInterrupt):
                self.transport.send_break(2)
        self.assertEqual(ioctl.call_args_list, [call(19, 0x5427), call(19, 0x5428)])

    def test_assert_failure_still_attempts_clear(self):
        with patch.object(vf, "termios", self.constants), \
                patch("fcntl.ioctl", side_effect=[OSError("assert failed"), None]) as ioctl, \
                patch.object(vf.time, "sleep") as sleep:
            with self.assertRaisesRegex(OSError, "assert failed"):
                self.transport.send_break()
        self.assertEqual(ioctl.call_args_list, [call(19, 0x5427), call(19, 0x5428)])
        sleep.assert_not_called()

    def test_sleep_does_not_hold_shared_transport_lock(self):
        lock_events = []

        class TrackingLock:
            held = False

            def __enter__(self):
                self.held = True
                lock_events.append("lock")

            def __exit__(self, *args):
                self.held = False
                lock_events.append("unlock")

        lock = TrackingLock()

        def check_ioctl(*args):
            self.assertTrue(lock.held)

        def check_sleep(duration):
            self.assertFalse(lock.held)

        with patch.object(vf, "termios", self.constants), \
                patch.object(vf, "transport_lock", lock), \
                patch("fcntl.ioctl", side_effect=check_ioctl), \
                patch.object(vf.time, "sleep", side_effect=check_sleep):
            self.transport.send_break(2)
        self.assertEqual(lock_events, ["lock", "unlock", "lock", "unlock"])

    def test_linux_x86_64_uses_verified_header_constants_if_python_omits_them(self):
        with patch.object(vf, "termios", SimpleNamespace()), \
                patch.object(vf.sys, "platform", "linux"), \
                patch.object(vf.os, "uname", return_value=SimpleNamespace(machine="x86_64")), \
                patch("fcntl.ioctl") as ioctl, patch.object(vf.time, "sleep"):
            self.transport.send_break()
        self.assertEqual(ioctl.call_args_list, [call(19, 0x5427), call(19, 0x5428)])

    def test_unsupported_platform_or_constants_do_not_touch_uart(self):
        for platform, machine in (("darwin", "x86_64"), ("linux", "mips")):
            with self.subTest(platform=platform, machine=machine), \
                    patch.object(vf, "termios", SimpleNamespace()), \
                    patch.object(vf.sys, "platform", platform), \
                    patch.object(vf.os, "uname", return_value=SimpleNamespace(machine=machine)), \
                    patch("fcntl.ioctl") as ioctl, patch.object(vf.time, "sleep") as sleep:
                with self.assertRaisesRegex(RuntimeError, "BREAK|break"):
                    self.transport.send_break()
                ioctl.assert_not_called()
                sleep.assert_not_called()

    def test_invalid_duration_or_disconnected_transport_never_touches_uart(self):
        with patch("fcntl.ioctl") as ioctl, patch.object(vf.time, "sleep") as sleep:
            for duration in (0, -1, 5.001, float("inf"), float("nan"), True, "1", None):
                with self.subTest(duration=duration), self.assertRaises(ValueError):
                    self.transport.send_break(duration)
            self.transport._fd = None
            with self.assertRaises(vf.Disconnected):
                self.transport.send_break()
            ioctl.assert_not_called()
            sleep.assert_not_called()


if __name__ == "__main__":
    unittest.main()
