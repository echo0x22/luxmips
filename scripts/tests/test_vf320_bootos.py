"""vf320sh.py --boot-os: HCRTOS (Telnet) and Linux (SSH) OS switching."""
import importlib.util
from pathlib import Path
import subprocess
import unittest
from unittest import mock
import zlib

spec = importlib.util.spec_from_file_location(
    "vf320_bootos", Path(__file__).resolve().parents[1] / "vf320sh.py")
vf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vf)


class FakeHcrtosShell:
    """Line shell + fileput protocol over an in-memory FAT tree."""
    name = "telnet"

    def __init__(self, files):
        self.files = dict(files)          # "/media/sda1/x" -> bytes
        self.dirs = {"/media", "/media/sda1", "/media/sda3"}
        self.line = bytearray()
        self.reply = []
        self.put = None                   # (path, size, crc, buf)
        self.commands = []
        self.rebooted = False

    def _ls(self, d):
        names = sorted({p[len(d) + 1:].split("/")[0] for p in list(self.files) + list(self.dirs)
                        if p.startswith(d + "/")})
        return "".join(n + "\r\n" for n in names)

    def _run(self, cmd):
        self.commands.append(cmd)
        if cmd.startswith("echo "):
            return cmd[5:] + "\r\n"
        if cmd.startswith("ls "):
            d = cmd[3:]
            return self._ls(d) if d in self.dirs else "ls: cannot open\r\n"
        if cmd.startswith("cat "):
            p = cmd[4:]
            return (self.files[p].decode() + "\r\n") if p in self.files else "cat: cannot open\r\n"
        if cmd.startswith("rm "):
            return "ok\r\n" if self.files.pop(cmd[3:], None) is not None else "rm: failed\r\n"
        if cmd == "reboot":
            self.rebooted = True
            return "rebooting...\r\n"
        if cmd.startswith("fileput "):
            _, path, size, crc = cmd.split(" ")
            self.put = [path, int(size), int(crc, 16), bytearray()]
            self.reply.append(f"FILEPUT READY {size}\r\n".encode())
            return None
        return "unknown cmd (try 'help')\r\n"

    def send(self, data):
        if self.put:
            self.put[3].extend(data)
            path, size, crc, buf = self.put
            if len(buf) >= size:
                self.put = None
                ok = zlib.crc32(bytes(buf)) & 0xffffffff == crc
                if ok:
                    self.files[path] = bytes(buf)
                self.reply.append((f"FILEPUT OK {size} {crc:08x}\r\nvf320> " if ok
                                   else "FILEPUT ERROR stream-crc\r\nvf320> ").encode())
            return
        for ch in data:
            if ch in b"\r\n":
                if self.line:
                    out = self._run(bytes(self.line).decode())
                    self.line.clear()
                    if out is not None:
                        self.reply.append(out.encode() + (b"" if self.rebooted else b"vf320> "))
            else:
                self.line.append(ch)

    def recv(self, timeout=0.3):
        if self.reply:
            return self.reply.pop(0)
        return None if self.rebooted else b""


PAIR = {"/media/sda1/vmlinux.uImage": b"k", "/media/sda1/dtb.bin": b"d"}


class HcrtosBootOsTest(unittest.TestCase):
    def test_linux_publishes_trial_removes_marker_then_reboots(self):
        sh = FakeHcrtosShell({**PAIR, "/media/sda1/vf320.trial": b"armed\n",
                              "/media/sda3/other": b"x"})
        res = vf.hcrtos_select_boot(sh, "linux", reboot=True, timeout=5)
        self.assertEqual(sh.files["/media/sda1/vf320.boot"], b"trial\n")
        self.assertNotIn("/media/sda1/vf320.trial", sh.files)
        self.assertTrue(sh.rebooted)
        self.assertEqual((res["root"], res["mode"]), ("/media/sda1", "trial"))
        # marker removal strictly after the publish
        put = next(i for i, c in enumerate(sh.commands) if c.startswith("fileput "))
        rm = sh.commands.index("rm /media/sda1/vf320.trial")
        self.assertLess(put, rm)
        self.assertEqual(sh.commands[-1], "reboot")

    def test_hcrtos_mode_without_reboot(self):
        sh = FakeHcrtosShell(PAIR)
        vf.hcrtos_select_boot(sh, "hcrtos", reboot=False, timeout=5)
        self.assertEqual(sh.files["/media/sda1/vf320.boot"], b"hcrtos\n")
        self.assertFalse(sh.rebooted)

    def test_linux_refused_without_kernel_pair_and_nothing_written(self):
        sh = FakeHcrtosShell({"/media/sda1/vmlinux.uImage": b"k"})
        with self.assertRaises(vf.RemoteTransferError):
            vf.hcrtos_select_boot(sh, "linux", reboot=True, timeout=5)
        self.assertNotIn("/media/sda1/vf320.boot", sh.files)
        self.assertFalse(sh.rebooted)
        self.assertFalse(any(c.startswith("fileput") for c in sh.commands))

    def test_no_vfboot_partition_is_an_error(self):
        sh = FakeHcrtosShell({"/media/sda3/other": b"x"})
        with self.assertRaises(vf.RemoteTransferError):
            vf.hcrtos_select_boot(sh, "hcrtos", reboot=False, timeout=5)

    def test_unknown_mode_rejected_before_any_command(self):
        sh = FakeHcrtosShell(PAIR)
        with self.assertRaises(ValueError):
            vf.hcrtos_select_boot(sh, "debian", reboot=False, timeout=5)
        self.assertEqual(sh.commands, [])


class LinuxBootOsTest(unittest.TestCase):
    def test_streams_vf_boot_script_over_ssh_with_mode_and_reboot(self):
        seen = {}

        def fake_run(argv, **kw):
            seen["argv"], seen["input"] = argv, kw.get("input")
            return subprocess.CompletedProcess(argv, 0, stdout=b"vfboot=/mnt/vfboot mode=hcrtos\n",
                                               stderr=b"")
        with mock.patch.object(vf.subprocess, "run", fake_run):
            out = vf.linux_select_boot("10.0.0.5", "hcrtos", reboot=True)
        self.assertIn("root@10.0.0.5", seen["argv"])
        self.assertEqual(seen["argv"][-4:], ["sh", "-s", "hcrtos", "--reboot"])
        self.assertIn(b"vf-boot", seen["input"])
        self.assertIn("mode=hcrtos", out)

    def test_ssh_failure_raises(self):
        with mock.patch.object(vf.subprocess, "run", lambda argv, **kw:
                               subprocess.CompletedProcess(argv, 1, b"", b"vf-boot: pair incomplete")):
            with self.assertRaises(vf.RemoteCommandError):
                vf.linux_select_boot("10.0.0.5", "linux", reboot=False)

    def test_reboot_disconnect_after_success_line_is_success(self):
        with mock.patch.object(vf.subprocess, "run", lambda argv, **kw:
                               subprocess.CompletedProcess(
                                   argv, 255, b"vfboot=/mnt/vfboot mode=trial\nvf-boot: rebooting\n", b"")):
            out = vf.linux_select_boot("10.0.0.5", "linux", reboot=True)
        self.assertIn("rebooting", out)


class CliGuardTest(unittest.TestCase):
    def run_cli(self, *args):
        return subprocess.run(["python3", "-B", str(Path(vf.__file__)), *args],
                              capture_output=True, text=True, timeout=30)

    def test_boot_os_rejects_uart_transport(self):
        r = self.run_cli("--uart", "/dev/null", "--boot-os", "linux")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("--boot-os needs Telnet", r.stderr)

    def test_ssh_without_boot_os_rejected(self):
        r = self.run_cli("--ssh", "10.0.0.5", "--exec", "uname")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("only used with --boot-os", r.stderr)

    def test_fota_needs_ssh(self):
        r = self.run_cli("--fota", "x.bin")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("need --ssh HOST", r.stderr)


def fake_hcfota(size=8192, version=2611162100):
    """Smallest thing vf-boot accepts: header CRC32 over the file with crc zeroed."""
    body = bytearray((i * 7 + 3) & 0xff for i in range(size))
    body[0:4] = bytes(4)
    body[8:12] = version.to_bytes(4, "little")
    body[0:4] = zlib.crc32(bytes(body)).to_bytes(4, "little")
    return bytes(body)


class VfBootFotaTest(unittest.TestCase):
    """The device script itself, against a directory standing in for VFBOOT."""

    def setUp(self):
        import tempfile
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.vfboot = Path(self.tmp.name) / "vfboot"
        self.vfboot.mkdir()
        self.pkg = Path(self.tmp.name) / "HCFOTA-test.bin"
        self.pkg.write_bytes(fake_hcfota())

    def vf_boot(self, *args):
        return subprocess.run(["sh", str(vf.VF_BOOT_SCRIPT), *args], capture_output=True, text=True,
                              timeout=60, env={"PATH": "/usr/bin:/bin", "VF_BOOT_DIR": str(self.vfboot),
                                               "VF_BOOT_REBOOT": "true"})

    def test_stage_publishes_size_and_zlib_crc_and_clears_old_markers(self):
        for name in ("vf320.fota.run", "vf320.fota.ok", "vf320.fota.fail"):
            (self.vfboot / name).write_text("old\n")
        r = self.vf_boot("fota", str(self.pkg))
        self.assertEqual(r.returncode, 0, r.stderr)
        data = self.pkg.read_bytes()
        self.assertEqual((self.vfboot / "vf320.fota").read_text(),
                         "%d %08x\n" % (len(data), zlib.crc32(data)))
        self.assertEqual((self.vfboot / "vf320-fota.bin").read_bytes(), data)
        self.assertEqual(sorted(p.name for p in self.vfboot.iterdir()),
                         ["vf320-fota.bin", "vf320.fota"])
        self.assertIn("version 2611162100", r.stdout)
        self.assertIn("fota=staged", self.vf_boot("fota-status").stdout)

    def test_corrupt_package_is_refused_and_an_older_request_survives(self):
        self.assertEqual(self.vf_boot("fota", str(self.pkg)).returncode, 0)
        before = (self.vfboot / "vf320.fota").read_text()
        bad = Path(self.tmp.name) / "bad.bin"
        bad.write_bytes(self.pkg.read_bytes()[:-1] + b"\x00")
        r = self.vf_boot("fota", str(bad))
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("not a valid HCFOTA package", r.stderr)
        self.assertEqual((self.vfboot / "vf320.fota").read_text(), before)

    def test_cancel_withdraws_request_and_package(self):
        self.assertEqual(self.vf_boot("fota", str(self.pkg)).returncode, 0)
        r = self.vf_boot("fota-cancel")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("fota=none", r.stdout)
        self.assertEqual(list(self.vfboot.iterdir()), [])

    def test_status_reports_loader_markers(self):
        (self.vfboot / "vf320.fota.run").write_text("8192 0badc0de\n")
        self.assertIn("fota=interrupted", self.vf_boot("fota-status").stdout)
        (self.vfboot / "vf320.fota.fail").write_text("8192 0badc0de result=-16\n")
        self.assertIn('fota=FAILED package="8192 0badc0de result=-16"', self.vf_boot("fota-status").stdout)


class RebootCommandTest(unittest.TestCase):
    def test_wrapped_reboot_command_is_valid_shell(self):
        # the background "&" must not be followed by the wrapper's "; __vf320_rc=$?"
        wrapped = vf._checked_shell_command(vf.LINUX_REBOOT_COMMAND, "__M__")
        result = subprocess.run(["sh", "-n", "-c", wrapped], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)


class LinuxFotaTest(unittest.TestCase):
    def setUp(self):
        import tempfile
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.pkg = Path(self.tmp.name) / "HCFOTA-test.bin"
        self.pkg.write_bytes(fake_hcfota())
        data = self.pkg.read_bytes()
        self.staged = 'fota=staged package="%d %08x"\n' % (len(data), zlib.crc32(data))

    def stage(self, vf_boot_result, status, **kw):
        calls = []

        def fake_vf_boot(host, vf_args, **_):
            calls.append(vf_args)
            if vf_args[0] == "fota-status":
                return status
            if isinstance(vf_boot_result, Exception):
                raise vf_boot_result
            return vf_boot_result
        with mock.patch.object(vf, "ssh_checked_command") as cmd, \
             mock.patch.object(vf, "ssh_verified_put_file") as put, \
             mock.patch.object(vf, "_linux_vf_boot", side_effect=fake_vf_boot), \
             mock.patch.object(vf.time, "sleep"):
            out = vf.linux_stage_fota("10.0.0.5", self.pkg, **kw)
        return out, calls, cmd, put

    def test_uploads_verified_stages_confirms_then_reboots(self):
        out, calls, cmd, put = self.stage("vf-boot: staged\n", self.staged)
        self.assertEqual(put.call_args.args[:3], ("10.0.0.5", self.pkg, "/root/vf320-updates/HCFOTA-test.bin"))
        self.assertEqual(calls, [["fota", "/root/vf320-updates/HCFOTA-test.bin"], ["fota-status"]])
        self.assertIn("reboot", cmd.call_args_list[-1].args[1])
        self.assertIn("rebooting", out)

    def test_no_reboot_leaves_the_request_staged(self):
        out, calls, cmd, put = self.stage("vf-boot: staged\n", self.staged, reboot=False)
        self.assertEqual(len(cmd.call_args_list), 1)       # only the mkdir
        self.assertNotIn("rebooting", out)

    def test_lost_session_is_fine_when_the_request_is_published(self):
        out, calls, cmd, put = self.stage(vf.RemoteTransferError("connection reset"), self.staged)
        self.assertIn("ssh session lost", out)
        self.assertIn("reboot", cmd.call_args_list[-1].args[1])

    def test_unconfirmed_request_never_reboots(self):
        with self.assertRaises(vf.RemoteCommandError):
            self.stage(vf.RemoteTransferError("connection reset"), "fota=none\n")

    def test_package_refused_by_the_script_is_an_error(self):
        refused = vf.RemoteCommandError("vf-boot fota", 1, b"vf-boot: not a valid HCFOTA package")
        with self.assertRaises(vf.RemoteCommandError):
            self.stage(refused, self.staged)

    def test_unsafe_file_name_rejected_before_any_ssh(self):
        bad = Path(self.tmp.name) / "a b;reboot.bin"
        bad.write_bytes(b"x")
        with mock.patch.object(vf, "ssh_checked_command") as mk:
            with self.assertRaises(ValueError):
                vf.linux_stage_fota("10.0.0.5", bad)
        mk.assert_not_called()


if __name__ == "__main__":
    unittest.main()
