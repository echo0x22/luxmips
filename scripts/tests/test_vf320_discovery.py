"""Offline LAN discovery tests; no network or device transport is opened."""
import contextlib
import importlib.util
import io
from pathlib import Path
import shutil
import subprocess
import unittest
from unittest import mock


spec = importlib.util.spec_from_file_location(
    "vf320_discovery", Path(__file__).resolve().parents[1] / "vf320sh.py")
vf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vf)


class DiscoveryTests(unittest.TestCase):
    def setUp(self):
        self.stack = contextlib.ExitStack()
        self.addCleanup(self.stack.close)
        self.stack.enter_context(mock.patch.dict(vf.os.environ, VF320_MAC="02:00:00:00:00:ae"))
        self.stack.enter_context(mock.patch.object(vf.socket, "if_nametoindex", return_value=3))
        self.stack.enter_context(mock.patch.object(vf.os, "geteuid", return_value=1000))
        self.stack.enter_context(mock.patch.object(shutil, "which", return_value="/usr/bin/arp-scan"))

    def scanner(self, output, returncode=0):
        def run(argv, **kwargs):
            self.assertEqual(argv, ["sudo", "-A", "/usr/bin/arp-scan", "--interface", "wlan0",
                                    "--localnet", "--retry=2", "--timeout=300", "--plain", "--quiet"])
            self.assertGreater(kwargs["timeout"], 0)
            self.assertLessEqual(kwargs["timeout"], 30)
            kwargs["stdout"].write(output.encode())
            return subprocess.CompletedProcess(argv, returncode)
        return mock.patch.object(vf.subprocess, "run", side_effect=run)

    def test_exact_mac_match_is_case_insensitive(self):
        with self.scanner("192.0.2.1\t02:00:00:00:00:ae:ff\twrong\n"
                          "192.0.2.2\t00:11:22:33:44:55\t02:00:00:00:00:ae\n"
                          "198.51.100.9\t02:00:00:00:00:AE\t(Unknown)\n"):
            self.assertEqual(vf.discover_device_ip("wlan0"), "198.51.100.9")

    def test_neighbor_discovery_selects_ipv4_and_exact_link_address(self):
        result = subprocess.CompletedProcess([], 0, stdout=(
            "2001:db8::1 dev wlan0 lladdr 02:00:00:00:00:ae STALE\n"
            "192.0.2.1 dev wlan0 lladdr 02:00:00:00:00:ae:ff STALE\n"
            "192.0.2.9 dev wlan0 lladdr 02:00:00:00:00:AE REACHABLE\n"))
        with mock.patch.object(vf.subprocess, "run", return_value=result):
            self.assertEqual(vf.detect_device_ip(), "192.0.2.9")

    def test_no_match_returns_none(self):
        with self.scanner("192.0.2.1\t00:11:22:33:44:55\t(Unknown)\n"):
            self.assertIsNone(vf.discover_device_ip("wlan0"))

    def test_duplicate_replies_for_same_ip_are_one_match(self):
        with self.scanner("198.51.100.9\t02:00:00:00:00:ae\n" * 2):
            self.assertEqual(vf.discover_device_ip("wlan0"), "198.51.100.9")

    def test_same_mac_at_different_ips_is_ambiguous(self):
        with self.scanner("198.51.100.9\t02:00:00:00:00:ae\n"
                          "198.51.100.10\t02:00:00:00:00:ae\n"):
            with self.assertRaisesRegex(RuntimeError, "ambiguous"):
                vf.discover_device_ip("wlan0")

    def test_failed_scanner_does_not_accept_partial_match(self):
        with self.scanner("198.51.100.9\t02:00:00:00:00:ae\n", returncode=1):
            with self.assertRaisesRegex(RuntimeError, "status 1"):
                vf.discover_device_ip("wlan0")

    def test_malformed_rows_cannot_supply_an_ip(self):
        with self.scanner("Interface: wlan0\n02:00:00:00:00:ae\n"
                          "999.1.1.1\t02:00:00:00:00:ae\n"
                          "2001:db8::1\t02:00:00:00:00:ae\n"
                          "198.51.100.9:23\t02:00:00:00:00:ae\n"):
            self.assertIsNone(vf.discover_device_ip("wlan0"))

    def test_missing_scanner_fails_without_subprocess(self):
        with mock.patch.object(shutil, "which", return_value=None), \
             mock.patch.object(vf.subprocess, "run") as run:
            with self.assertRaisesRegex(RuntimeError, "arp-scan.*not installed"):
                vf.discover_device_ip("wlan0")
            run.assert_not_called()

    def test_missing_interface_fails_without_subprocess(self):
        with mock.patch.object(vf.socket, "if_nametoindex", side_effect=OSError("missing")), \
             mock.patch.object(vf.subprocess, "run") as run:
            with self.assertRaisesRegex(ValueError, "interface"):
                vf.discover_device_ip("wlan0")
            run.assert_not_called()

    def test_scanner_timeout_is_a_clear_failure(self):
        with mock.patch.object(vf.subprocess, "run", side_effect=subprocess.TimeoutExpired("arp-scan", 30)):
            with self.assertRaisesRegex(RuntimeError, "timed out"):
                vf.discover_device_ip("wlan0")

    def test_oversized_scanner_output_fails(self):
        with self.scanner("x" * (1024 * 1024 + 1)):
            with self.assertRaisesRegex(RuntimeError, "output exceeds"):
                vf.discover_device_ip("wlan0")

    def test_cli_prints_only_ip_and_opens_no_transport_or_log(self):
        with self.scanner("198.51.100.9\t02:00:00:00:00:ae\n"), \
             mock.patch.object(vf.sys, "argv", ["vf320sh", "--discover", "--interface", "wlan0"]), \
             mock.patch.object(vf, "UartTransport") as uart, \
             mock.patch.object(vf, "TelnetTransport") as telnet, \
             mock.patch.object(vf, "SessionLog") as log, \
             contextlib.redirect_stdout(io.StringIO()) as output:
            vf.main()
            self.assertEqual(output.getvalue(), "198.51.100.9\n")
            uart.assert_not_called()
            telnet.assert_not_called()
            log.assert_not_called()

    def test_cli_no_match_exits_one(self):
        with self.scanner(""), \
             mock.patch.object(vf.sys, "argv", ["vf320sh", "--discover", "--interface", "wlan0"]), \
             contextlib.redirect_stderr(io.StringIO()) as error:
            with self.assertRaises(SystemExit) as raised:
                vf.main()
            self.assertEqual(raised.exception.code, 1)
            self.assertIn("not found", error.getvalue())

    def test_cli_requires_explicit_interface_and_rejects_device_actions(self):
        for arguments in (["--discover"], ["--discover", "--interface", "wlan0", "--reset"],
                          ["--discover", "--interface", "wlan0", "--uart"],
                          ["--interface", "wlan0"]):
            with self.subTest(arguments=arguments), \
                 mock.patch.object(vf.sys, "argv", ["vf320sh", *arguments]), \
                 mock.patch.object(vf.subprocess, "run") as run, \
                 contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as raised:
                    vf.main()
                self.assertEqual(raised.exception.code, 2)
                run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
