"""Host tests for luxmips/device/usr/local/bin/vf-boot (Linux-side OS switch)."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[2] / "luxmips/device/usr/local/bin/vf-boot"


class VfBootTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        root = Path(self.tmp.name)
        self.boot = root / "vfboot"
        self.boot.mkdir()
        for name in ("vmlinux.uImage", "dtb.bin", "vmlinux.uImage.prev", "dtb_prev.bin"):
            (self.boot / name).write_bytes(name.encode())
        self.reboot_log = root / "reboot.log"
        self.env = dict(os.environ, VF_BOOT_DIR=str(self.boot),
                        VF_BOOT_REBOOT=f"echo rebooted >> {self.reboot_log}")

    def run_boot(self, *args):
        return subprocess.run(["sh", str(SCRIPT), *args], env=self.env,
                              capture_output=True, text=True)

    def mode(self):
        return (self.boot / "vf320.boot").read_text()

    def test_linux_arms_one_shot_trial_and_clears_old_marker(self):
        (self.boot / "vf320.trial").write_text("armed\n")
        r = self.run_boot("linux")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.mode(), "trial\n")
        self.assertFalse((self.boot / "vf320.trial").exists())
        self.assertFalse(self.reboot_log.exists())

    def test_modes_map_to_loader_keywords(self):
        for arg, word in (("hcrtos", "hcrtos"), ("previous", "previous"),
                          ("linux-persist", "auto"), ("commit", "auto")):
            with self.subTest(arg=arg):
                r = self.run_boot(arg)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(self.mode(), word + "\n")

    def test_reboot_flag_reboots_only_after_successful_publish(self):
        r = self.run_boot("hcrtos", "--reboot")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.reboot_log.read_text(), "rebooted\n")

    def test_linux_requires_complete_current_pair(self):
        (self.boot / "dtb.bin").unlink()
        r = self.run_boot("linux", "--reboot")
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse((self.boot / "vf320.boot").exists())
        self.assertFalse(self.reboot_log.exists())

    def test_previous_requires_complete_previous_pair(self):
        (self.boot / "dtb_prev.bin").unlink()
        r = self.run_boot("previous")
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse((self.boot / "vf320.boot").exists())

    def test_unknown_mode_changes_nothing(self):
        r = self.run_boot("debian")
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(sorted(p.name for p in self.boot.iterdir()),
                         ["dtb.bin", "dtb_prev.bin", "vmlinux.uImage", "vmlinux.uImage.prev"])

    def test_status_reports_mode_marker_and_pairs(self):
        (self.boot / "vf320.boot").write_text("trial\n")
        (self.boot / "vf320.trial").write_text("armed\n")
        r = self.run_boot("status")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("mode=trial", r.stdout)
        self.assertIn("trial_marker=present", r.stdout)
        self.assertIn("next_boot=hcrtos", r.stdout)
        self.assertIn("current_pair=ok", r.stdout)

    def test_status_absent_file_means_auto(self):
        r = self.run_boot("status")
        self.assertIn("mode=auto(absent)", r.stdout)
        self.assertIn("next_boot=linux", r.stdout)


if __name__ == "__main__":
    unittest.main()
