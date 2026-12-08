"""Exercise console startup in an isolated root without host console access."""
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import time
import unittest


DISTRO = Path(__file__).resolve().parents[1]
PROFILE = DISTRO / "profile"


class ConsoleTest(unittest.TestCase):
    def setUp(self):
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is required for the disposable test root")
        scratch = DISTRO.parents[1] / "scratchpad/mainline-20261115"
        scratch.mkdir(parents=True, exist_ok=True)
        self.temp = tempfile.TemporaryDirectory(prefix="console-test-", dir=scratch)
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        for directory in ("bin", "sbin", "etc/lux.d", "proc", "run", "sys", "usr/share/consolefonts"):
            (self.root / directory).mkdir(parents=True)
        if os.environ.get("LUXMIPS_TEST_MIPS_SH") == "1":
            self.tool("sh", 'exec /usr/bin/qemu-mipsel-static -0 busybox /target-busybox sh "$@"\n')
        else:
            (self.root / "bin/sh").symlink_to("/usr/bin/sh")
        (self.root / "proc/mounts").write_text("/dev/sda3 / f2fs rw 0 0\n")
        (self.root / "proc/meminfo").write_text(
            "MemTotal: 65536 kB\nMemAvailable: 32768 kB\n")
        self.tool("uname", 'echo "7.4.0-rc2-vf320-g23c62304-console1"\n')
        self.tool("hostname", 'echo "luxmips"\n')
        self.tool("ip", 'echo "2: wlan0 inet 192.0.2.32/24 scope global wlan0"\n')
        self.tool("setfont", 'printf "%s\\n" "$*" > /run/setfont-args\n')
        self.tool("chvt", 'printf "%s\\n" "$*" > /run/chvt-args\n')
        self.capability = self.root / "sys/module/hc16xx_fb/parameters/console_flip_y"

    def tool(self, name, body):
        path = self.root / "bin" / name
        path.write_text("#!/usr/bin/sh\n" + body)
        path.chmod(0o755)

    def command(self, script, *, framebuffer=True):
        command = ["bwrap", "--unshare-all", "--die-with-parent",
                   "--ro-bind", "/usr", "/usr", "--ro-bind", "/lib", "/lib",
                   "--ro-bind", "/lib64", "/lib64", "--dev", "/dev"]
        for directory in ("bin", "sbin", "etc", "proc", "run", "sys"):
            command += ["--bind", str(self.root / directory), "/" + directory]
        command += ["--bind", str(self.root / "usr/share"), "/usr/share"]
        if framebuffer:
            for device in ("fb0", "tty1"):
                (self.root / device).touch()
                command += ["--bind", str(self.root / device), "/dev/" + device]
        command += ["--setenv", "PATH", "/bin:/usr/bin"]
        if os.environ.get("LUXMIPS_TEST_MIPS_SH") == "1":
            if not shutil.which("qemu-mipsel-static"):
                self.skipTest("qemu-mipsel-static is required for target ash")
            command += ["--ro-bind", str(DISTRO / "rootfs/bin/busybox"), "/target-busybox",
                        "/usr/bin/qemu-mipsel-static", "-0", "busybox", "/target-busybox", "sh"]
        else:
            command += ["/usr/bin/sh"]
        return command + [script]

    def run_console(self, *, framebuffer=True, font=True, capability=True, refresh=False):
        script = PROFILE / "etc/lux.d/56-console.sh"
        self.assertTrue(script.is_file(), "console drop-in is missing")
        shutil.copyfile(script, self.root / "etc/console.sh")
        if font:
            shutil.copyfile(PROFILE / "usr/share/consolefonts/luxmips-16x32.psf",
                            self.root / "usr/share/consolefonts/luxmips-16x32.psf")
        if capability:
            self.capability.parent.mkdir(parents=True, exist_ok=True)
            self.capability.write_text("0\n")
        command = self.command("/etc/console.sh", framebuffer=framebuffer)
        if refresh:
            command += ["--refresh-issue"]
        result = subprocess.run(command,
                                capture_output=True, text=True, timeout=2)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        issue = self.root / "run/lux-console.issue"
        return issue.read_text() if issue.exists() else None

    def test_refresh_updates_address_without_changing_console_or_orientation(self):
        (self.root / "run/lux-console.issue").write_text("previous issue\n")
        issue = self.run_console(refresh=True)
        self.assertIn("ssh root@192.0.2.32", issue)
        self.assertEqual(self.capability.read_text(), "0\n")
        self.assertFalse((self.root / "run/setfont-args").exists())
        self.assertFalse((self.root / "run/chvt-args").exists())

    def test_refresh_needs_readiness_but_does_not_need_framebuffer_capability(self):
        self.assertIsNone(self.run_console(refresh=True))
        self.assertFalse((self.root / "run/setfont-args").exists())
        self.assertFalse((self.root / "run/chvt-args").exists())
        self.capability.unlink()
        (self.root / "run/lux-console.issue").write_text("previous issue\n")
        self.assertIn("ssh root@192.0.2.32", self.run_console(
            refresh=True, framebuffer=False, capability=False))

    def test_refresh_uses_unique_temporary_file_and_preserves_issue_on_failure(self):
        issue = self.root / "run/lux-console.issue"
        issue.write_text("previous issue\n")
        old_tmp = self.root / "run/lux-console.issue.tmp"
        old_tmp.write_text("another writer\n")
        self.assertIn("LuxMIPS", self.run_console(refresh=True))
        self.assertEqual(old_tmp.read_text(), "another writer\n")
        old_tmp.unlink()
        issue.write_text("previous issue\n")
        self.tool("mv", "exit 1\n")
        self.assertEqual(self.run_console(refresh=True), "previous issue\n")
        self.assertEqual(list((self.root / "run").glob("lux-console.issue.*")), [])

    def test_pending_network_issue_explains_how_to_refresh_without_wrapping(self):
        self.tool("ip", "exit 0\n")
        issue = self.run_console()
        self.assertIn("press Enter to refresh", issue)
        plain = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", issue)
        self.assertLessEqual(len(plain.splitlines()), 20)
        self.assertTrue(all(len(line) < 80 for line in plain.splitlines()))

    def test_dhcp_events_refresh_issue_after_address_changes_and_tolerate_banner_failure(self):
        shutil.copyfile(PROFILE / "etc/lux.d/udhcpc.script", self.root / "etc/event.sh")
        banner = self.root / "etc/lux.d/56-console.sh"
        shutil.copyfile(PROFILE / "etc/lux.d/56-console.sh", banner)
        banner.chmod(0o755)
        # Hardware IP changes are isolated; the hook and banner renderer stay real.
        self.tool("ip", 'case "$1 $2" in\n'
                  '"addr flush") echo flush >> /run/address-changes; rm -f /run/address;;\n'
                  '"addr add") echo "$3" > /run/address;;\n'
                  '"-o -4") [ ! -f /run/address ] || '
                  'echo "2: wlan0 inet $(cat /run/address) scope global wlan0";;\n'
                  'esac\n')
        env = dict(os.environ, interface="wlan0", ip="192.0.2.44", mask="24",
                   router="192.0.2.1", dns="192.0.2.53")
        issue = self.root / "run/lux-console.issue"
        issue.write_text("previous issue\n")
        for event, ip, mask, flush_count in (("bound", "192.0.2.44", "24", 1),
                                             ("renew", "192.0.2.44", "24", 1),
                                             ("renew", "192.0.2.44", "25", 2),
                                             ("renew", "192.0.2.45", "25", 3),
                                             ("deconfig", "192.0.2.45", "25", 4)):
            with self.subTest(event=event, ip=ip, mask=mask):
                env.update(ip=ip, mask=mask)
                result = subprocess.run(self.command("/etc/event.sh", framebuffer=False) + [event],
                                        env=env, capture_output=True, text=True, timeout=2)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                expected = "address pending" if event == "deconfig" else "root@" + ip
                self.assertIn(expected, issue.read_text())
                self.assertEqual((self.root / "run/address-changes").read_text(), "flush\n" * flush_count)
        self.assertEqual((self.root / "etc/resolv.conf").read_text(), "nameserver 192.0.2.53\n")
        self.assertFalse((self.root / "run/setfont-args").exists())
        self.assertFalse((self.root / "run/chvt-args").exists())
        banner.write_text("#!/usr/bin/sh\nexit 99\n")
        result = subprocess.run(self.command("/etc/event.sh", framebuffer=False) + ["bound"],
                                env=env, capture_output=True, text=True, timeout=2)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_console_issue_fits_screen_and_uses_live_system_values(self):
        issue = self.run_console()
        plain = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", issue)
        self.assertIn("\x1b[1;36m", issue)
        self.assertIn("7.4.0-rc2-vf320-g23c62304-console1", plain)
        self.assertIn("/dev/sda3 (f2fs)", plain)
        self.assertIn("32 MiB available / 64 MiB", plain)
        self.assertIn("ssh root@192.0.2.32", plain)
        self.assertLessEqual(len(plain.splitlines()), 20)
        self.assertTrue(all(len(line) < 80 for line in plain.splitlines()))
        self.assertEqual((self.root / "run/setfont-args").read_text().strip(),
                         "-C /dev/tty1 /usr/share/consolefonts/luxmips-16x32.psf")
        self.assertEqual((self.root / "run/chvt-args").read_text().strip(), "1")
        self.assertEqual(self.capability.read_text().strip(), "1")

    def test_missing_framebuffer_never_runs_console_tools_or_delays_boot(self):
        self.tool("setfont", "sleep 10\n")
        self.tool("chvt", "sleep 10\n")
        (self.root / "run/lux-console.issue").write_text("stale readiness\n")
        self.assertIsNone(self.run_console(framebuffer=False))
        self.assertFalse((self.root / "run/setfont-args").exists())
        self.assertFalse((self.root / "run/chvt-args").exists())

    def test_old_driver_keeps_splash_and_never_publishes_login_readiness(self):
        (self.root / "run/lux-console.issue").write_text("stale readiness\n")
        self.tool("setfont", "sleep 10\n")
        self.tool("chvt", "sleep 10\n")
        self.assertIsNone(self.run_console(capability=False))
        self.assertFalse((self.root / "run/setfont-args").exists())
        self.assertFalse((self.root / "run/chvt-args").exists())

    def run_login(self, *, delayed_readiness=False):
        script = PROFILE / "usr/local/sbin/lux-console-login"
        self.assertTrue(script.is_file(), "console login wrapper is missing")
        shutil.copyfile(script, self.root / "etc/login.sh")
        getty = self.root / "sbin/getty"
        getty.write_text('#!/usr/bin/sh\n'
                         '[ -f /run/lux-console.issue ] || exit 99\n'
                         'printf "%s\\n" "$*" > /run/getty-args\n')
        getty.chmod(0o755)
        started = time.monotonic()
        process = subprocess.Popen(self.command("/etc/login.sh", framebuffer=False),
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            if delayed_readiness:
                time.sleep(0.15)
                self.assertIsNone(process.poll())
                self.assertFalse((self.root / "run/getty-args").exists())
                (self.root / "run/lux-console.issue").write_text("ready\n")
            stdout, stderr = process.communicate(timeout=2)
        finally:
            if process.poll() is None:
                process.kill()
            process.communicate()
        self.assertEqual(process.returncode, 0, stdout + stderr)
        if delayed_readiness:
            self.assertGreaterEqual(time.monotonic() - started, 0.8)
        self.assertEqual((self.root / "run/getty-args").read_text().strip(),
                         "-n -l /usr/local/sbin/lux-autologin -f /run/lux-console.issue 38400 tty1 linux")

    def test_login_wrapper_execs_getty_when_console_ready(self):
        (self.root / "run/lux-console.issue").write_text("ready\n")
        self.tool("sleep", "exit 99\n")
        self.run_login()

    def test_login_wrapper_sleeps_until_console_ready(self):
        self.run_login(delayed_readiness=True)

    def test_missing_or_unloadable_font_keeps_console_available(self):
        self.assertIn("LuxMIPS", self.run_console(font=False))
        self.assertFalse((self.root / "run/setfont-args").exists())
        self.assertTrue((self.root / "run/chvt-args").exists())
        self.tool("setfont", "exit 1\n")
        self.assertIn("LuxMIPS", self.run_console())

    def test_system_values_cannot_inject_terminal_or_getty_escapes(self):
        self.tool("hostname", "printf 'test\\033[2J\\\\h\\n'\n")
        self.tool("uname", "printf '%120s' kernel\n")
        issue = self.run_console()
        self.assertIn("test[2J/h", issue)
        self.assertNotIn("\\h", issue)
        self.assertEqual(issue.count("\x1b[2J"), 1)
        plain = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", issue)
        self.assertTrue(all(len(line) < 80 for line in plain.splitlines()))

    def test_font_has_16_by_32_glyphs_for_80_by_22_console(self):
        font = (PROFILE / "usr/share/consolefonts/luxmips-16x32.psf").read_bytes()
        magic, version, header_size, flags, count, char_size, height, width = struct.unpack(
            "<8I", font[:32])
        self.assertEqual((magic, version, width, height, char_size),
                         (0x864AB572, 0, 16, 32, 64))
        self.assertGreaterEqual(len(font), header_size + count * char_size)
        self.assertEqual((1280 // width, 720 // height), (80, 22))


if __name__ == "__main__":
    unittest.main()
