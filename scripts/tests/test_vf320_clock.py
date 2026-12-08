"""vf320-clock: stall detection from saved and simulated timer samples, the one guarded UTC write,
and the remote guard script run in a shell with fake /proc and date. No SSH."""
import contextlib
import importlib.machinery
import importlib.util
import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

path = Path(__file__).resolve().parents[1] / "vf320-clock"
loader = importlib.machinery.SourceFileLoader("vf320_clock", str(path))
spec = importlib.util.spec_from_loader(loader.name, loader)
clk = importlib.util.module_from_spec(spec)
sys.modules[loader.name] = clk
loader.exec_module(clk)

BOOT = "b95dc020-fe3e-48d8-bc3e-b87010ae7ebf"
RELEASE = "7.4.0-rc2-vf320-drm1"
# clock-stall.log is host time / uptime / UTC. clock-full.log and the
# pre-set sample in clock-recovery.log provide the unmoved jiffies.
STALL = [
    (1795196983.2909222, 2572.37, 1795196539, 227264),
    (1795196984.9345362, 2565.49, 1795196539, 227264),
    (1795196986.5764632, 2567.14, 1795196539, 227264),
    (1795196988.2353015, 2568.79, 1795196539, 227264),
    (1795196989.8761718, 2570.43, 1795196539, 227264),
]
# Recorded post-set samples, including several seconds of apparent
# wall-time success while the kernel's actual ticks remained frozen.
RECOVERY = [
    (1795197063.5234610, 2567.39, 1795197062, 227264),
    (1795197064.8992805, 2568.77, 1795197062, 227264),
    (1795197066.2793288, 2570.15, 1795197062, 227264),
    (1795197067.6532652, 2571.52, 1795197062, 227264),
    (1795197069.0268908, 2572.92, 1795197068, 227292),
    (1795197070.4253478, 2574.30, 1795197070, 227431),
    (1795197071.8112156, 2575.70, 1795197071, 227571),
]


def payload(up, utc, ticks, name="luxmips", release=RELEASE, boot=BOOT):
    return f"{name}\nLinux\n{release}\nmips\nMIPS\n{boot}\n{ticks}\n{up:.2f} 2043.16\n{utc}\n".encode()


class ClockTests(unittest.TestCase):
    def setUp(self):
        self.now = 100.
        self.base = 1795197062.
        self.reads = 0
        self.writes = []
        self.set_at = None
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))
        self.enterContext(patch.object(clk.time, "monotonic", lambda: self.now))
        self.enterContext(patch.object(clk.time, "time", lambda: self.base + self.now))
        self.enterContext(patch.object(clk.time, "sleep", self.advance))
        self.trust = self.enterContext(patch.object(clk, "check_host_utc"))

    def advance(self, amount):
        self.now += amount

    def board(self, cmd):
        self.advance(.15)
        if cmd == clk.READ:
            self.reads += 1
            if self.set_at is None:
                return payload(125. + self.now % 8.6, 1795196539, 227264)
            since = self.now - self.set_at
            return payload(125. + since, int(self.base + self.now), 227264 + int(max(0., since - 6) * 100))
        self.writes.append(cmd)
        self.set_at = self.now
        return b""

    def test_saved_stall_and_short_actual_recovery(self):
        def samples(rows):
            return [clk.parse(payload(up, utc, ticks), wall - .08, wall + .08, wall)
                    for wall, up, utc, ticks in rows]

        pre, post = samples(STALL), samples(RECOVERY)
        for a, b in zip(pre, pre[1:]):
            clk.adjacent(a, b)
        self.assertTrue(clk.stall(pre))
        self.assertFalse(clk.normal_rate(post[0], post[3]))
        self.assertTrue(clk.normal_rate(post[-2], post[-1]))
        self.assertLess(post[-1].begin - post[-3].end, 8.6)

    def test_report_never_writes(self):
        self.assertEqual(clk.run(self.board, False), 2)
        self.assertEqual(self.writes, [])
        self.trust.assert_not_called()

    def test_one_write_and_delayed_recovery(self):
        self.assertEqual(clk.run(self.board, True), 0)
        self.assertEqual(len(self.writes), 1)
        self.assertGreater(self.now - self.set_at, 6 + 8.6)

    def test_healthy_and_wrong_wall_time_never_writes(self):
        self.assertEqual(clk.run(lambda _: payload(self.now, int(self.now), int(self.now * 100)), True), 0)
        self.trust.assert_not_called()

    def test_frozen_ticks_need_second_symptom(self):
        def board(cmd):
            self.assertEqual(cmd, clk.READ)
            return payload(self.now, int(self.base + self.now), 227264)
        self.assertEqual(clk.run(board, True), 1)
        self.trust.assert_not_called()

    def test_backward_uptime_can_identify_stall_before_large_wall_offset(self):
        def board(cmd):
            self.assertEqual(cmd, clk.READ)
            return payload(200 - self.now, int(self.base + self.now), 227264)
        self.assertEqual(clk.run(board, False), 2)
        self.trust.assert_not_called()

    def test_confirmation_catches_resumed_ticks(self):
        def resumed(cmd):
            p = self.board(cmd)
            return p.replace(b"227264", b"227365") if self.reads == 5 else p
        self.assertEqual(clk.run(resumed, True), 1)
        self.assertEqual(self.writes, [])

    def test_no_sync_without_trusted_source(self):
        self.trust.side_effect = RuntimeError("not synchronized")
        with self.assertRaisesRegex(RuntimeError, "synchronized"):
            clk.run(self.board, True)
        self.assertEqual(self.writes, [])

    def test_late_rpc_and_disconnected_host_do_not_count_as_stall(self):
        def delayed(cmd):
            self.advance(120)
            return self.board(cmd)
        with self.assertRaisesRegex(RuntimeError, "late SSH"):
            clk.run(delayed, True)
        def delayed_poll(cmd):
            p = self.board(cmd)
            if self.reads == 2:
                self.advance(130)
            return p
        with self.assertRaisesRegex(RuntimeError, "late SSH"):
            clk.run(delayed_poll, True)
        self.assertEqual(self.writes, [])

    def test_new_boot_or_changed_identity_fails(self):
        def reboot(cmd):
            p = self.board(cmd)
            return p.replace(BOOT.encode(), BOOT.replace("b95", "bee").encode()) if self.reads == 5 else p
        with self.assertRaisesRegex(RuntimeError, "boot changed"):
            clk.run(reboot, True)
        self.assertEqual(self.writes, [])
        for field in (b"luxmips", b"vf320", b"mips\nMIPS", b"MIPS", BOOT.encode()):
            with self.subTest(field=field), self.assertRaises(ValueError):
                clk.parse(payload(1, 1, 1).replace(field, b"unexpected"), 0, .1, 10)

    def test_wall_only_sync_is_not_recovery(self):
        def stuck(cmd):
            p = self.board(cmd)
            if self.set_at and cmd == clk.READ:
                return payload(self.now + 25, int(self.now + self.base), 227264)
            return p
        self.assertEqual(clk.run(stuck, True), 1)
        self.assertEqual(len(self.writes), 1)

    def test_remote_guard_in_a_shell_with_fake_proc_and_date(self):
        # Substitute the paths and commands for local fixtures. No privileged
        # commands, SSH or real date binary are run by this test.
        s = clk.parse(payload(42, 1700000000, 555), 111., 111.2, 1700000040.)
        command = []
        clk.set_once(command.append, s, 1700000040)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            files = {clk.CLOCKSOURCE: "MIPS", clk.BOOT: BOOT, "/proc/timer_list": "jiffies: 555"}
            cmd = command[0]
            for name, data in files.items():
                path = root / Path(name).name
                path.write_text(data + "\n")
                cmd = cmd.replace(name, str(path))
            functions = ("hostname() { echo luxmips; }; "
                         f"uname() {{ case \"$1\" in -s) echo Linux;; -r) echo {RELEASE};; -m) echo mips;; esac; }}; "
                         "date() { case \"$2\" in +%s) echo 1700000000;; -s) echo SET \"$3\";; esac; }; ")
            def execute():
                return subprocess.run(["sh", "-c", functions + cmd], capture_output=True, text=True)
            self.assertEqual(execute().stdout.strip(), "SET @1700000040")
            for name, value in (("boot_id", BOOT + "not-this-boot"), ("timer_list", "jiffies: 556")):
                p = root / name
                old = p.read_text()
                p.write_text(value)
                result = execute()
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, "")
                p.write_text(old)
