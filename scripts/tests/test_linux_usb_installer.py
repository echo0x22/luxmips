"""Fixture integration tests for the VF320 modern USB installer.

Copies, hashes, renames and backups use real temporary files.  Only the
host's block/mount inventory is represented by a temporary Layout object.
"""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zlib


SCRIPTS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SCRIPTS))

import install_linux_usb_bundle as installer  # noqa: E402


RELEASE = "7.2.9-vf320+"


def make_uimage(payload: bytes = b"fixture-kernel") -> bytes:
    dcrc = zlib.crc32(payload) & 0xFFFFFFFF
    header = struct.pack(
        ">7I4B32s",
        0x27051956,
        0,
        1,
        len(payload),
        0x80000000,
        0x8091B150,
        dcrc,
        5,
        5,
        2,
        1,
        b"VF320 fixture".ljust(32, b"\0"),
    )
    hcrc = zlib.crc32(header) & 0xFFFFFFFF
    return header[:4] + struct.pack(">I", hcrc) + header[8:] + payload


def make_dtb() -> bytes:
    data = bytearray(40)
    struct.pack_into(">II", data, 0, 0xD00DFEED, len(data))
    struct.pack_into(">IIIIIIII", data, 8, 40, 40, 40, 17, 16, 0, 0, 0)
    return bytes(data)


class FailingOps(installer.FileOps):
    def __init__(self, needle: str):
        self.needle = needle

    def copy_file(self, source: Path, target: Path) -> None:
        if self.needle in target.name:
            raise OSError("injected copy failure")
        super().copy_file(source, target)


class LinuxUsbInstallerTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="vf320-usb-installer-")
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.bundle_dir = self.base / "bundle"
        self.boot = self.base / "vfboot"
        self.root = self.base / "vf320root"
        self.host_backups = self.base / "host-backups"
        self.swap_sentinel = self.base / "LUXSWAP-untouched"
        self.boot.mkdir()
        (self.root / "luxmips/lib/modules").mkdir(parents=True)
        (self.root / "usr/lib/modules").mkdir(parents=True)
        (self.root / "lib").symlink_to("usr/lib")
        self.swap_sentinel.write_bytes(b"swap-partition-must-not-change")
        self.seed_pairs()
        self.make_bundle()
        self.layout = installer.Layout(
            disk="/dev/testusb",
            transport="usb",
            boot=installer.Partition(
                path="/dev/testusb1", fstype="vfat", label="VFBOOT",
                mountpoint=self.boot,
            ),
            swap=installer.Partition(
                path="/dev/testusb2", fstype="swap", label="LUXSWAP",
                mountpoint=None,
            ),
            root=installer.Partition(
                path="/dev/testusb3", fstype="f2fs", label="vf320root",
                mountpoint=self.root,
            ),
        )

    def seed_pairs(self):
        files = {
            "vmlinux.uImage": make_uimage(b"active-kernel"),
            "dtb.bin": make_dtb() + b"active",
            "vmlinux.uImage.prev": make_uimage(b"older-kernel"),
            "dtb_prev.bin": make_dtb() + b"older",
        }
        for name, data in files.items():
            (self.boot / name).write_bytes(data)
        self.original_pairs = files

    def make_bundle(self):
        module_dir = self.bundle_dir / "rootfs/lib/modules" / RELEASE
        module_dir.mkdir(parents=True)
        (self.bundle_dir / "vmlinux.uImage").write_bytes(make_uimage())
        (self.bundle_dir / "dtb.bin").write_bytes(make_dtb())
        (module_dir / "modules.dep").write_text("kernel/8733bu.ko:\n")
        (module_dir / "kernel").mkdir()
        source = self.base / "module.c"
        source.write_text(
            'const char v[] __attribute__((section(".modinfo"))) = '
            f'"vermagic={RELEASE} mod_unload MIPS32_R2";\n'
        )
        subprocess.run(
            ["cc", "-c", str(source), "-o", str(module_dir / "kernel/8733bu.ko")],
            check=True,
        )
        hashes = {}
        for path in sorted(self.bundle_dir.rglob("*")):
            if path.is_file():
                hashes[path.relative_to(self.bundle_dir).as_posix()] = hashlib.sha256(
                    path.read_bytes()
                ).hexdigest()
        manifest = {
            "kernel_release": RELEASE,
            "uimage_load": "0x80000000",
            "uimage_entry": "0x8091b150",
            "wifi_module_included": True,
            "sha256": hashes,
        }
        (self.bundle_dir / "manifest.json").write_text(json.dumps(manifest) + "\n")

    def deploy(self, **kwargs):
        bundle = installer.validate_bundle(self.bundle_dir)
        return installer.deploy(
            bundle=bundle,
            layout=self.layout,
            disk="/dev/testusb",
            backup_dir=self.host_backups,
            root_subdir="luxmips",
            require_root=False,
            sync_fn=lambda: None,
            **kwargs,
        )

    def test_rejects_wrong_mount_metadata_before_any_write(self):
        wrong = installer.Layout(
            disk=self.layout.disk,
            transport=self.layout.transport,
            boot=installer.Partition("/dev/testusb1", "vfat", "NOT-VFBOOT", self.boot),
            swap=self.layout.swap,
            root=self.layout.root,
        )
        bundle = installer.validate_bundle(self.bundle_dir)
        with self.assertRaisesRegex(installer.InstallError, "VFBOOT"):
            installer.deploy(
                bundle, wrong, "/dev/testusb", self.host_backups, "luxmips",
                require_root=False, sync_fn=lambda: None,
            )
        self.assertFalse(self.host_backups.exists())
        self.assertEqual(self.original_pairs["vmlinux.uImage"], (self.boot / "vmlinux.uImage").read_bytes())

    def test_rejects_luxmips_root_symlink_escape(self):
        shutil.rmtree(self.root / "luxmips")
        outside = self.base / "outside-root"
        (outside / "lib/modules").mkdir(parents=True)
        (self.root / "luxmips").symlink_to(outside)
        with self.assertRaisesRegex(installer.InstallError, "escapes mounted root"):
            self.deploy()
        self.assertFalse(self.host_backups.exists())

    def test_rejects_module_parent_symlink_escape(self):
        modules = self.root / "luxmips/lib/modules"
        shutil.rmtree(modules)
        outside = self.base / "outside-modules"
        outside.mkdir()
        modules.symlink_to(outside)
        with self.assertRaisesRegex(installer.InstallError, "modules directory escapes mounted root"):
            self.deploy(dry_run=True)
        self.assertFalse(self.host_backups.exists())

    def test_discovery_rejects_findmnt_target_mismatch(self):
        lsblk = {
            "blockdevices": [{
                "path": "/dev/testusb", "type": "disk", "tran": "usb",
                "children": [
                    {"path": "/dev/testusb1", "type": "part", "fstype": "vfat", "label": "VFBOOT", "mountpoints": [str(self.boot)]},
                    {"path": "/dev/testusb2", "type": "part", "fstype": "swap", "label": "LUXSWAP", "mountpoints": []},
                    {"path": "/dev/testusb3", "type": "part", "fstype": "f2fs", "label": "vf320root", "mountpoints": [str(self.root)]},
                ],
            }],
        }

        def metadata(argv):
            if argv[0] == "lsblk":
                return lsblk
            target = argv[argv.index("--target") + 1]
            source = "/dev/testusb1" if target == str(self.boot) else "/dev/testusb3"
            fstype = "vfat" if target == str(self.boot) else "f2fs"
            return {"filesystems": [{"source": source, "target": "/wrong/mount", "fstype": fstype}]}

        with mock.patch.object(installer, "command_json", side_effect=metadata):
            with self.assertRaisesRegex(installer.InstallError, "mount target mismatch"):
                installer.discover_layout("/dev/testusb")

    def test_rejects_corrupt_bundle_hash(self):
        (self.bundle_dir / "dtb.bin").write_bytes(b"corrupt after manifest")
        with self.assertRaisesRegex(installer.InstallError, "sha256 mismatch"):
            installer.validate_bundle(self.bundle_dir)

    def test_rejects_partial_active_pair(self):
        (self.boot / "dtb.bin").unlink()
        with self.assertRaisesRegex(installer.InstallError, "active boot pair is incomplete"):
            self.deploy()
        self.assertFalse(self.host_backups.exists())
        self.assertEqual(b"swap-partition-must-not-change", self.swap_sentinel.read_bytes())

    def test_copy_failure_leaves_existing_viable_pair(self):
        with self.assertRaisesRegex(OSError, "injected copy failure"):
            self.deploy(ops=FailingOps("vmlinux.uImage.incoming"))
        self.assertEqual(self.original_pairs["vmlinux.uImage"], (self.boot / "vmlinux.uImage").read_bytes())
        self.assertEqual(self.original_pairs["dtb.bin"], (self.boot / "dtb.bin").read_bytes())
        self.assertEqual(b"swap-partition-must-not-change", self.swap_sentinel.read_bytes())

    def test_installs_both_module_trees_and_publishes_matching_pair(self):
        old_release = "6.2.0-old"
        for base in (self.root / "luxmips/lib/modules", self.root / "usr/lib/modules"):
            (base / old_release).mkdir()
            (base / old_release / "keep.ko").write_bytes(b"old")

        receipt = self.deploy()

        for installed in (
            self.root / "luxmips/lib/modules" / RELEASE,
            self.root / "usr/lib/modules" / RELEASE,
        ):
            self.assertEqual("kernel/8733bu.ko:\n", (installed / "modules.dep").read_text())
            self.assertTrue((installed.parent / old_release / "keep.ko").is_file())
        self.assertEqual((self.bundle_dir / "vmlinux.uImage").read_bytes(), (self.boot / "vmlinux.uImage").read_bytes())
        self.assertEqual((self.bundle_dir / "dtb.bin").read_bytes(), (self.boot / "dtb.bin").read_bytes())
        self.assertEqual(self.original_pairs["vmlinux.uImage"], (self.boot / "vmlinux.uImage.prev").read_bytes())
        self.assertEqual(self.original_pairs["dtb.bin"], (self.boot / "dtb_prev.bin").read_bytes())
        host_snapshot = self.host_backups / receipt["stamp"] / "vfboot"
        self.assertEqual(self.original_pairs["vmlinux.uImage.prev"], (host_snapshot / "previous/vmlinux.uImage.prev").read_bytes())
        usb_snapshot = self.boot / ".vf320-backups" / receipt["stamp"] / "vfboot"
        self.assertEqual(self.original_pairs["dtb_prev.bin"], (usb_snapshot / "previous/dtb_prev.bin").read_bytes())
        self.assertEqual(b"swap-partition-must-not-change", self.swap_sentinel.read_bytes())
        self.assertEqual(RELEASE, receipt["kernel_release"])

    def test_dry_run_reports_hashes_without_creating_backups(self):
        before = {path.name: path.read_bytes() for path in self.boot.iterdir()}
        receipt = self.deploy(dry_run=True)
        self.assertEqual("dry-run", receipt["mode"])
        self.assertIn("current", receipt["boot_pairs"])
        self.assertIn("planned", receipt["boot_pairs"])
        self.assertFalse(self.host_backups.exists())
        self.assertEqual(before, {path.name: path.read_bytes() for path in self.boot.iterdir()})


if __name__ == "__main__":
    unittest.main()
