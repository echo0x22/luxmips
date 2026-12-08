"""Host-only integration tests for Prism's VFBOOT pair installer.

The tests execute the real ``cmd_kernel_install`` function from each authored
Prism copy.  Only the mount operation and optional failed media write are
replaced; package extraction, validation, staging, hashing, backup and rename
logic remain the production shell code.
"""

from pathlib import Path
import os
import shlex
import subprocess
import tempfile
import unittest


PRISM_ROOT = Path(__file__).resolve().parents[1]
REPO_ROOT = PRISM_ROOT.parents[1]
PRISM_BUILD = PRISM_ROOT / "host/prism-build"
PRISM_SOURCES = (
    PRISM_ROOT / "device/usr/local/bin/prism",
    REPO_ROOT / "luxmips/distro/rootfs/usr/local/bin/prism",
)
DISPATCH_MARKER = '\ncase "${1:-help}" in\n'


class KernelInstallTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="prism-kernel-install-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.boot = self.root / "vfboot"
        self.db = self.root / "db"
        self.bin = self.root / "bin"
        self.boot.mkdir()
        for directory in ("stage", "saved", "cache", "installed"):
            (self.db / directory).mkdir(parents=True, exist_ok=True)
        self.bin.mkdir()
        self.mount_marker = self.root / "mount-called"
        self.real_dd = subprocess.check_output(
            ["sh", "-c", "command -v dd"], text=True
        ).strip()
        self.real_mv = subprocess.check_output(
            ["sh", "-c", "command -v mv"], text=True
        ).strip()
        self.write_tool(
            "dd",
            f'real_dd={shlex.quote(self.real_dd)}\n'
            'out=\n'
            'for arg do\n'
            '  case "$arg" in of=*) out=${arg#of=};; esac\n'
            'done\n'
            '"$real_dd" "$@" || exit $?\n'
            'case "$out" in\n'
            '  *"${CORRUPT_OUTPUT_SUFFIX:-/never-match}")\n'
            '    printf "%s" corrupt > "$out";;\n'
            'esac\n',
        )
        self.write_tool(
            "mv",
            f'real_mv={shlex.quote(self.real_mv)}\n'
            'case "$1" in\n'
            '  *"${FAIL_MV_SOURCE_SUFFIX:-/never-match}") exit 17;;\n'
            'esac\n'
            'exec "$real_mv" "$@"\n',
        )
        self.write_tool("sync", "exit 0\n")

    def write_tool(self, name, body):
        path = self.bin / name
        path.write_text("#!/bin/sh\n" + body)
        path.chmod(0o755)

    def build_package(self, files, package_class="kernel", symlinks=None):
        payload = self.root / f"payload-{len(list(self.root.glob('payload-*')))}"
        payload.mkdir()
        for name, content in files.items():
            (payload / name).write_bytes(content)
        for name, target in (symlinks or {}).items():
            (payload / name).symlink_to(target)
        output = self.root / f"packages-{payload.name}"
        output.mkdir()
        command = [str(PRISM_BUILD), str(payload), "--name", "vf320-linux",
                   "--version", "7.2.9", "--class", package_class,
                   "--outdir", str(output)]
        if package_class in ("kernel", "driver"):
            command.extend(("--kernel-release", "7.2.9-vf320+"))
        result = subprocess.run(
            command,
            check=True, capture_output=True, text=True,
        )
        return Path(result.stdout.split("\t", 1)[0])

    def install(self, source, package, corrupt_suffix=None, fail_mv_suffix=None):
        production = source.read_text()
        self.assertIn(DISPATCH_MARKER, production)
        functions = production.split(DISPATCH_MARKER, 1)[0]
        runner = self.root / "run-installer.sh"
        runner.write_text(
            functions
            + "\nDB=" + shlex.quote(str(self.db))
            + "\nVFBOOT=" + shlex.quote(str(self.boot))
            + "\nMOUNT_MARKER=" + shlex.quote(str(self.mount_marker))
            + '\nmount_vfboot() { : > "$MOUNT_MARKER"; }\n'
            + "cmd_kernel_install " + shlex.quote(str(package)) + "\n"
        )
        env = os.environ.copy()
        env["PATH"] = str(self.bin) + os.pathsep + env["PATH"]
        if corrupt_suffix:
            env["CORRUPT_OUTPUT_SUFFIX"] = corrupt_suffix
        if fail_mv_suffix:
            env["FAIL_MV_SOURCE_SUFFIX"] = fail_mv_suffix
        return subprocess.run(
            ["sh", str(runner)], capture_output=True, text=True, env=env
        )

    def seed_boot_pairs(self):
        expected = {
            "vmlinux.uImage": b"active-kernel",
            "dtb.bin": b"active-dtb",
            "vmlinux.uImage.prev": b"older-kernel",
            "dtb_prev.bin": b"older-dtb",
        }
        for name, content in expected.items():
            (self.boot / name).write_bytes(content)
        return expected

    def assert_boot_contents(self, expected):
        actual = {
            path.name: path.read_bytes()
            for path in self.boot.iterdir()
            if not path.name.endswith(".new")
        }
        self.assertEqual(expected, actual)

    def run_mount_validation(
        self, mounts, *, label="VFBOOT", transport="/sys/devices/usb1/block/sda",
    ):
        source = PRISM_SOURCES[0]
        production = source.read_text()
        functions = production.split(DISPATCH_MARKER, 1)[0]
        mounts_file = self.root / "mounts"
        mounts_file.write_text(mounts)
        marker = self.root / "mount-command-called"
        runner = self.root / "run-mount-validation.sh"
        runner.write_text(
            functions
            + "\nVFBOOT=" + shlex.quote(str(self.boot))
            + "\nVFBOOT_DEVICE=/dev/sda1"
            + "\nMOUNTS_FILE=" + shlex.quote(str(mounts_file))
            + "\nMOCK_LABEL=" + shlex.quote(label)
            + "\nMOCK_TRANSPORT=" + shlex.quote(transport)
            + "\nMOUNT_MARKER=" + shlex.quote(str(marker))
            + '''
vfboot_device_ok() {
    validate_vfboot_identity "$VFBOOT_DEVICE" vfat "$MOCK_LABEL" "$MOCK_TRANSPORT"
}
modprobe() { :; }
mount() {
    printf '%s %s vfat rw 0 0\n' "$VFBOOT_DEVICE" "$VFBOOT" > "$MOUNTS_FILE"
    : > "$MOUNT_MARKER"
}
mount_vfboot
'''
        )
        return subprocess.run(
            ["sh", str(runner)], capture_output=True, text=True
        ), marker

    def test_vfboot_mount_requires_expected_source_type_label_and_usb_transport(self):
        expected = f"/dev/sda1 {self.boot} vfat rw 0 0\n"
        result, marker = self.run_mount_validation(expected)
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertFalse(marker.exists())

        for mounts, label, transport in (
            (f"/dev/sdb1 {self.boot} vfat rw 0 0\n", "VFBOOT", "/sys/usb1/sda"),
            (f"/dev/sda1 {self.boot} ext4 rw 0 0\n", "VFBOOT", "/sys/usb1/sda"),
            (expected, "OTHER", "/sys/usb1/sda"),
            (expected, "VFBOOT", "/sys/platform/mmc/block/sda"),
        ):
            with self.subTest(mounts=mounts, label=label, transport=transport):
                result, _ = self.run_mount_validation(
                    mounts, label=label, transport=transport
                )
                self.assertNotEqual(0, result.returncode)

        result, marker = self.run_mount_validation("")
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertTrue(marker.exists())

    def test_updates_active_pair_and_keeps_matching_canonical_previous_pair(self):
        package = self.build_package({
            "vmlinux.uImage": b"new-kernel",
            "dtb.bin": b"new-dtb",
        })
        for source in PRISM_SOURCES:
            with self.subTest(source=source):
                for path in self.boot.iterdir():
                    path.unlink()
                self.seed_boot_pairs()
                result = self.install(source, package)
                self.assertEqual(0, result.returncode, result.stderr + result.stdout)
                self.assert_boot_contents({
                    "vmlinux.uImage": b"new-kernel",
                    "dtb.bin": b"new-dtb",
                    "vmlinux.uImage.prev": b"active-kernel",
                    "dtb_prev.bin": b"active-dtb",
                })
                self.assertFalse((self.boot / "dtb.bin.prev").exists())

    def test_records_installed_kernel_package_after_pair_activation(self):
        package = self.build_package({
            "vmlinux.uImage": b"new-kernel",
            "dtb.bin": b"new-dtb",
        })
        for source in PRISM_SOURCES:
            with self.subTest(source=source):
                for path in self.boot.iterdir():
                    path.unlink()
                self.seed_boot_pairs()
                result = self.install(source, package)
                self.assertEqual(0, result.returncode, result.stderr)
                record = self.db / "installed/vf320-linux"
                self.assertEqual("7.2.9\n", (record / "version").read_text())
                self.assertIn("Kernel-Release: 7.2.9-vf320+", (record / "manifest").read_text())
                self.assertIn("/dtb.bin", (record / "files").read_text())

    def test_rejects_each_incomplete_pair_before_mount_or_boot_write(self):
        packages = (
            self.build_package({"vmlinux.uImage": b"new-kernel"}),
            self.build_package({"dtb.bin": b"new-dtb"}),
        )
        for source in PRISM_SOURCES:
            for package in packages:
                with self.subTest(source=source, package=package):
                    self.mount_marker.unlink(missing_ok=True)
                    for path in self.boot.iterdir():
                        path.unlink()
                    expected = self.seed_boot_pairs()
                    result = self.install(source, package)
                    self.assertNotEqual(0, result.returncode)
                    self.assertFalse(self.mount_marker.exists())
                    self.assert_boot_contents(expected)

    def test_rejects_non_kernel_class_before_mount_or_boot_write(self):
        package = self.build_package({
            "vmlinux.uImage": b"new-kernel",
            "dtb.bin": b"new-dtb",
        }, package_class="dtb")
        for source in PRISM_SOURCES:
            with self.subTest(source=source):
                self.mount_marker.unlink(missing_ok=True)
                for path in self.boot.iterdir():
                    path.unlink()
                expected = self.seed_boot_pairs()
                result = self.install(source, package)
                self.assertNotEqual(0, result.returncode)
                self.assertFalse(self.mount_marker.exists())
                self.assert_boot_contents(expected)

    def test_rejects_extra_payload_before_mount_or_boot_write(self):
        package = self.build_package({
            "vmlinux.uImage": b"new-kernel",
            "dtb.bin": b"new-dtb",
            "avp.uImage": b"not-owned-by-kernel-package",
        })
        for source in PRISM_SOURCES:
            with self.subTest(source=source):
                self.mount_marker.unlink(missing_ok=True)
                for path in self.boot.iterdir():
                    path.unlink()
                expected = self.seed_boot_pairs()
                result = self.install(source, package)
                self.assertNotEqual(0, result.returncode)
                self.assertFalse(self.mount_marker.exists())
                self.assert_boot_contents(expected)

    def test_rejects_symlink_boot_artifact_before_mount_or_boot_write(self):
        packages = (
            self.build_package(
                {"dtb.bin": b"new-dtb"},
                symlinks={"vmlinux.uImage": "dtb.bin"},
            ),
            self.build_package(
                {"vmlinux.uImage": b"new-kernel"},
                symlinks={"dtb.bin": "vmlinux.uImage"},
            ),
        )
        for source in PRISM_SOURCES:
            for package in packages:
                with self.subTest(source=source, package=package):
                    self.mount_marker.unlink(missing_ok=True)
                    for path in self.boot.iterdir():
                        path.unlink()
                    expected = self.seed_boot_pairs()
                    result = self.install(source, package)
                    self.assertNotEqual(0, result.returncode)
                    self.assertFalse(self.mount_marker.exists())
                    self.assert_boot_contents(expected)

    def test_second_incoming_readback_failure_preserves_active_and_previous_pairs(self):
        package = self.build_package({
            "vmlinux.uImage": b"new-kernel",
            "dtb.bin": b"new-dtb",
        })
        for source in PRISM_SOURCES:
            with self.subTest(source=source):
                for path in self.boot.iterdir():
                    path.unlink()
                expected = self.seed_boot_pairs()
                result = self.install(source, package, "vmlinux.uImage.new")
                self.assertNotEqual(0, result.returncode)
                self.assertIn("write-back verify FAILED", result.stderr)
                self.assert_boot_contents(expected)

    def test_rejects_half_existing_active_pair_without_replacing_it(self):
        package = self.build_package({
            "vmlinux.uImage": b"new-kernel",
            "dtb.bin": b"new-dtb",
        })
        for source in PRISM_SOURCES:
            with self.subTest(source=source):
                for path in self.boot.iterdir():
                    path.unlink()
                expected = {
                    "vmlinux.uImage": b"active-kernel",
                    "vmlinux.uImage.prev": b"older-kernel",
                    "dtb_prev.bin": b"older-dtb",
                }
                for name, content in expected.items():
                    (self.boot / name).write_bytes(content)
                result = self.install(source, package)
                self.assertNotEqual(0, result.returncode)
                self.assertIn("active boot pair is incomplete", result.stderr)
                self.assert_boot_contents(expected)

    def test_dtb_activation_failure_never_exposes_a_mixed_active_pair(self):
        package = self.build_package({
            "vmlinux.uImage": b"new-kernel",
            "dtb.bin": b"new-dtb",
        })
        for source in PRISM_SOURCES:
            with self.subTest(source=source):
                for path in self.boot.iterdir():
                    path.unlink()
                self.seed_boot_pairs()
                result = self.install(
                    source, package, fail_mv_suffix="dtb.bin.new"
                )
                self.assertNotEqual(0, result.returncode)
                self.assertIn("cannot activate DTB", result.stderr)
                self.assertFalse((self.boot / "vmlinux.uImage").exists())
                self.assertEqual(b"active-dtb", (self.boot / "dtb.bin").read_bytes())
                self.assertEqual(
                    b"active-kernel",
                    (self.boot / "vmlinux.uImage.prev").read_bytes(),
                )
                self.assertEqual(
                    b"active-dtb", (self.boot / "dtb_prev.bin").read_bytes()
                )

    def test_previous_dtb_activation_failure_keeps_active_pair_coherent(self):
        package = self.build_package({
            "vmlinux.uImage": b"new-kernel",
            "dtb.bin": b"new-dtb",
        })
        for source in PRISM_SOURCES:
            with self.subTest(source=source):
                for path in self.boot.iterdir():
                    path.unlink()
                self.seed_boot_pairs()
                result = self.install(
                    source, package, fail_mv_suffix="dtb_prev.bin.new"
                )
                self.assertNotEqual(0, result.returncode)
                self.assertIn("cannot activate previous DTB", result.stderr)
                self.assertEqual(
                    b"active-kernel", (self.boot / "vmlinux.uImage").read_bytes()
                )
                self.assertEqual(b"active-dtb", (self.boot / "dtb.bin").read_bytes())
                self.assertFalse((self.boot / "vmlinux.uImage.prev").exists())
                self.assertEqual(
                    b"older-dtb", (self.boot / "dtb_prev.bin").read_bytes()
                )

    def test_active_kernel_publish_failure_leaves_previous_fallback_coherent(self):
        package = self.build_package({
            "vmlinux.uImage": b"new-kernel",
            "dtb.bin": b"new-dtb",
        })
        for source in PRISM_SOURCES:
            with self.subTest(source=source):
                for path in self.boot.iterdir():
                    path.unlink()
                self.seed_boot_pairs()
                result = self.install(
                    source, package, fail_mv_suffix="vmlinux.uImage.new"
                )
                self.assertNotEqual(0, result.returncode)
                self.assertIn("cannot activate kernel", result.stderr)
                self.assertFalse((self.boot / "vmlinux.uImage").exists())
                self.assertEqual(b"new-dtb", (self.boot / "dtb.bin").read_bytes())
                self.assertEqual(
                    b"active-kernel",
                    (self.boot / "vmlinux.uImage.prev").read_bytes(),
                )
                self.assertEqual(
                    b"active-dtb", (self.boot / "dtb_prev.bin").read_bytes()
                )

    def test_previous_kernel_publish_failure_keeps_active_pair_coherent(self):
        package = self.build_package({
            "vmlinux.uImage": b"new-kernel",
            "dtb.bin": b"new-dtb",
        })
        for source in PRISM_SOURCES:
            with self.subTest(source=source):
                for path in self.boot.iterdir():
                    path.unlink()
                self.seed_boot_pairs()
                result = self.install(
                    source, package, fail_mv_suffix="vmlinux.uImage.prev.new"
                )
                self.assertNotEqual(0, result.returncode)
                self.assertIn("cannot activate previous kernel", result.stderr)
                self.assertEqual(
                    b"active-kernel", (self.boot / "vmlinux.uImage").read_bytes()
                )
                self.assertEqual(b"active-dtb", (self.boot / "dtb.bin").read_bytes())
                self.assertFalse((self.boot / "vmlinux.uImage.prev").exists())
                self.assertEqual(
                    b"active-dtb", (self.boot / "dtb_prev.bin").read_bytes()
                )


if __name__ == "__main__":
    unittest.main()
