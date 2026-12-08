#!/usr/bin/env python3
"""Safely deploy a VF320 kernel/DTB/modules bundle to an existing USB disk."""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
from typing import Callable
import zlib


class InstallError(RuntimeError):
    pass


@dataclass(frozen=True)
class Partition:
    path: str
    fstype: str
    label: str
    mountpoint: Path | None


@dataclass(frozen=True)
class Layout:
    disk: str
    transport: str
    boot: Partition
    swap: Partition
    root: Partition


@dataclass(frozen=True)
class Bundle:
    root: Path
    release: str
    kernel: Path
    dtb: Path
    modules: Path
    manifest: dict
    hashes: dict[str, str]


def fail(message: str) -> None:
    raise InstallError(message)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def parse_int(value: object, name: str) -> int:
    if isinstance(value, int):
        return value
    if isinstance(value, str):
        try:
            return int(value, 0)
        except ValueError:
            pass
    fail(f"manifest {name} is not an integer: {value!r}")


def within(path: Path, root: Path) -> bool:
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def validate_relative_path(name: str) -> Path:
    rel = Path(name)
    if not name or rel.is_absolute() or ".." in rel.parts or name != rel.as_posix():
        fail(f"unsafe manifest path: {name!r}")
    return rel


def validate_uimage(path: Path, manifest: dict) -> dict[str, object]:
    data = path.read_bytes()
    if len(data) < 64:
        fail("vmlinux.uImage is shorter than its 64-byte header")
    fields = struct.unpack(">7I4B32s", data[:64])
    magic, header_crc, stamp, size, load, entry, data_crc, os_id, arch, kind, comp, name = fields
    if magic != 0x27051956:
        fail("vmlinux.uImage has invalid U-Boot magic")
    header = bytearray(data[:64])
    header[4:8] = b"\0\0\0\0"
    if zlib.crc32(header) & 0xFFFFFFFF != header_crc:
        fail("vmlinux.uImage header CRC mismatch")
    if len(data) != 64 + size:
        fail(f"vmlinux.uImage length mismatch: header says {size}, file has {len(data) - 64}")
    if zlib.crc32(data[64:]) & 0xFFFFFFFF != data_crc:
        fail("vmlinux.uImage data CRC mismatch")
    if (os_id, arch, kind) != (5, 5, 2):
        fail(f"vmlinux.uImage is not a Linux/MIPS/kernel image: {(os_id, arch, kind)}")
    expected_load = parse_int(manifest.get("uimage_load"), "uimage_load")
    expected_entry = parse_int(manifest.get("uimage_entry"), "uimage_entry")
    if (load, entry) != (expected_load, expected_entry):
        fail(
            "vmlinux.uImage load/entry do not match manifest: "
            f"image=0x{load:08x}/0x{entry:08x} manifest=0x{expected_load:08x}/0x{expected_entry:08x}"
        )
    return {
        "bytes": len(data),
        "load": f"0x{load:08x}",
        "entry": f"0x{entry:08x}",
        "name": name.rstrip(b"\0").decode("ascii", "replace"),
        "timestamp": stamp,
        "compression": comp,
    }


def validate_dtb(path: Path) -> None:
    data = path.read_bytes()
    if len(data) < 40:
        fail("dtb.bin is too short for an FDT header")
    magic, total = struct.unpack(">II", data[:8])
    if magic != 0xD00DFEED:
        fail("dtb.bin has invalid FDT magic")
    if total < 40 or total > len(data):
        fail(f"dtb.bin has invalid totalsize {total} for {len(data)}-byte file")


def validate_bundle(bundle_path: Path | str, *, allow_sha256sums: bool = False) -> Bundle:
    root = Path(bundle_path).expanduser().resolve(strict=True)
    if not root.is_dir():
        fail(f"bundle is not a directory: {root}")
    manifest_path = root / "manifest.json"
    if not manifest_path.is_file() or manifest_path.is_symlink():
        fail(f"bundle lacks regular manifest.json: {root}")
    try:
        manifest = json.loads(manifest_path.read_text())
    except (OSError, json.JSONDecodeError) as exc:
        fail(f"cannot read manifest.json: {exc}")
    hashes = manifest.get("sha256")
    if not isinstance(hashes, dict) or not hashes:
        fail("manifest sha256 must be a non-empty path-to-hash object")
    normalized: dict[str, str] = {}
    for name, expected in hashes.items():
        if not isinstance(name, str) or not isinstance(expected, str) or not re.fullmatch(r"[0-9a-fA-F]{64}", expected):
            fail(f"invalid manifest sha256 entry: {name!r}")
        rel = validate_relative_path(name)
        path = root / rel
        if not path.exists():
            fail(f"manifest file is missing: {name}")
        resolved = path.resolve(strict=True)
        if not within(resolved, root):
            fail(f"bundle symlink escapes bundle root: {name} -> {resolved}")
        if not resolved.is_file():
            fail(f"manifest path is not a file: {name}")
        actual = sha256(path)
        if actual != expected.lower():
            fail(f"sha256 mismatch for {name}: expected {expected.lower()}, got {actual}")
        normalized[name] = actual
    actual_files = {
        path.relative_to(root).as_posix()
        for path in root.rglob("*")
        if (path.is_file() or path.is_symlink()) and path != manifest_path
    }
    listed = set(normalized)
    # Audio1 releases carry a canonical checksum sidecar including manifest.json.
    # This is deliberately opt-in; no arbitrary unlisted files are accepted.
    sums = root / "SHA256SUMS"
    if allow_sha256sums and "SHA256SUMS" in actual_files and "SHA256SUMS" not in listed:
        expected_sums = dict(normalized, **{"manifest.json": sha256(manifest_path)})
        expected_bytes = "".join(
            f"{digest}  {name}\n" for name, digest in sorted(expected_sums.items())
        ).encode("utf-8")
        if sums.is_symlink() or sums.read_bytes() != expected_bytes:
            fail("SHA256SUMS must exactly match manifest hashes plus manifest.json")
        actual_files.remove("SHA256SUMS")
    if actual_files != listed:
        missing = sorted(actual_files - listed)
        extra = sorted(listed - actual_files)
        fail(f"manifest must hash every bundle file exactly; unlisted={missing}, nonexistent={extra}")

    release = manifest.get("kernel_release")
    if not isinstance(release, str) or not re.fullmatch(r"[A-Za-z0-9._+~-]+", release):
        fail(f"invalid manifest kernel_release: {release!r}")
    kernel = root / "vmlinux.uImage"
    dtb = root / "dtb.bin"
    modules_root = root / "rootfs/lib/modules"
    modules = modules_root / release
    for label, path in (("vmlinux.uImage", kernel), ("dtb.bin", dtb)):
        if not path.is_file() or path.is_symlink():
            fail(f"bundle {label} must be a regular non-symlink file")
    if not modules.is_dir() or modules.is_symlink():
        fail(f"bundle lacks rootfs/lib/modules/{release}")
    releases = sorted(path.name for path in modules_root.iterdir() if path.is_dir())
    if releases != [release]:
        fail(f"bundle module release directories must be exactly [{release!r}], got {releases}")
    validate_uimage(kernel, manifest)
    validate_dtb(dtb)
    module_files = sorted(modules.rglob("*.ko"))
    if not module_files:
        fail(f"bundle has no .ko files under rootfs/lib/modules/{release}")
    for module in module_files:
        result = subprocess.run(
            ["modinfo", "-F", "vermagic", str(module)],
            text=True, capture_output=True,
        )
        vermagic = result.stdout.strip()
        if result.returncode or not vermagic:
            fail(f"cannot read module ABI from {module.relative_to(root)}: {result.stderr.strip()}")
        if vermagic.split()[0] != release:
            fail(f"module ABI mismatch for {module.relative_to(root)}: {vermagic!r} != {release!r}")
    if manifest.get("wifi_module_included") is True:
        if not any(path.name == "8733bu.ko" for path in module_files):
            # Older candidate fixtures and out-of-tree builds may use a prefixed name.
            if not any("8733bu" in path.name for path in module_files):
                fail("manifest says wifi_module_included but no 8733bu module is present")
    return Bundle(root, release, kernel, dtb, modules, manifest, normalized)


def command_json(argv: list[str]) -> dict:
    result = subprocess.run(argv, text=True, capture_output=True)
    if result.returncode:
        fail(f"command failed ({' '.join(argv)}): {result.stderr.strip()}")
    try:
        return json.loads(result.stdout)
    except json.JSONDecodeError as exc:
        fail(f"command returned invalid JSON ({' '.join(argv)}): {exc}")


def partition_path(disk: str, number: int) -> str:
    suffix = "p" if re.search(r"(?:nvme\d+n\d+|mmcblk\d+|loop\d+)$", disk) else ""
    return f"{disk}{suffix}{number}"


def discover_layout(disk: str) -> Layout:
    disk = str(Path(disk).resolve())
    data = command_json([
        "lsblk", "--json", "--tree", "--paths", "--output",
        "NAME,PATH,TYPE,FSTYPE,LABEL,MOUNTPOINTS,TRAN", disk,
    ])
    roots = data.get("blockdevices", [])
    if len(roots) != 1 or roots[0].get("path") != disk or roots[0].get("type") not in ("disk", "loop"):
        fail(f"{disk} is not one whole disk in lsblk output")
    node = roots[0]
    by_path = {child.get("path"): child for child in node.get("children", [])}

    def part(number: int) -> Partition:
        path = partition_path(disk, number)
        item = by_path.get(path)
        if item is None or item.get("type") != "part":
            fail(f"required partition is missing: {path}")
        mounts = [Path(value) for value in (item.get("mountpoints") or []) if value]
        if len(mounts) > 1:
            fail(f"partition has multiple mountpoints: {path}: {mounts}")
        return Partition(
            path=path,
            fstype=(item.get("fstype") or "").lower(),
            label=item.get("label") or "",
            mountpoint=mounts[0] if mounts else None,
        )

    layout = Layout(disk, (node.get("tran") or "").lower(), part(1), part(2), part(3))
    for partition in (layout.boot, layout.root):
        if partition.mountpoint is None:
            continue
        mounted = command_json([
            "findmnt", "--json", "--target", str(partition.mountpoint),
            "--output", "SOURCE,TARGET,FSTYPE",
        ]).get("filesystems", [])
        if len(mounted) != 1:
            fail(f"cannot resolve one mount record for {partition.mountpoint}")
        record = mounted[0]
        if record.get("target") != str(partition.mountpoint):
            fail(f"mount target mismatch for {partition.path}: {record.get('target')} != {partition.mountpoint}")
        reported_target = Path(record.get("target", ""))
        try:
            reported_target = reported_target.resolve(strict=True)
            expected_target = partition.mountpoint.resolve(strict=True)
        except OSError as exc:
            fail(f"cannot resolve mount target for {partition.path}: {exc}")
        if reported_target != expected_target:
            fail(f"mount target mismatch for {partition.path}: {reported_target} != {expected_target}")
        source = record.get("source", "")
        try:
            source = str(Path(source).resolve(strict=True))
        except OSError:
            pass
        if source != partition.path:
            fail(f"mount source mismatch at {partition.mountpoint}: {source} != {partition.path}")
        if (record.get("fstype") or "").lower() != partition.fstype:
            fail(f"mount filesystem mismatch at {partition.mountpoint}: {record.get('fstype')} != {partition.fstype}")
    return layout


def safe_target(root: Path, relative: str) -> Path:
    base = root.resolve(strict=True)
    target = root / relative
    parent = target.parent.resolve(strict=True)
    if not within(parent, base):
        fail(f"target path escapes mounted root: {target} -> {parent / target.name}")
    return parent / target.name


def validate_layout(layout: Layout, disk: str, root_subdir: str) -> tuple[Path, Path, Path]:
    disk = str(Path(disk).resolve()) if Path(disk).exists() else disk
    if layout.disk != disk:
        fail(f"layout disk mismatch: requested {disk}, discovered {layout.disk}")
    if layout.transport != "usb":
        fail(f"target disk transport is {layout.transport!r}, expected 'usb'")
    expected = (partition_path(disk, 1), partition_path(disk, 2), partition_path(disk, 3))
    actual = (layout.boot.path, layout.swap.path, layout.root.path)
    if actual != expected:
        fail(f"partition source mismatch: expected {expected}, got {actual}")
    if layout.boot.fstype not in ("vfat", "fat", "fat32") or layout.boot.label != "VFBOOT":
        fail(f"partition 1 must be mounted VFBOOT vfat; got {layout.boot.fstype!r}/{layout.boot.label!r}")
    if layout.swap.fstype != "swap" or layout.swap.label != "LUXSWAP" or layout.swap.mountpoint is not None:
        fail(f"partition 2 must be unmounted LUXSWAP swap; got {layout.swap}")
    if layout.root.fstype != "f2fs" or layout.root.label != "vf320root":
        fail(f"partition 3 must be mounted vf320root f2fs; got {layout.root.fstype!r}/{layout.root.label!r}")
    if layout.boot.mountpoint is None or layout.root.mountpoint is None:
        fail("VFBOOT and vf320rootf2fs must already be mounted")
    boot = layout.boot.mountpoint.resolve(strict=True)
    root = layout.root.mountpoint.resolve(strict=True)
    if not boot.is_dir() or not root.is_dir():
        fail("VFBOOT/root mountpoint is not a directory")
    if not re.fullmatch(r"[A-Za-z0-9._-]+", root_subdir) or root_subdir in (".", ".."):
        fail(f"invalid --root-subdir: {root_subdir!r}")
    lux_root = safe_target(root, root_subdir)
    if not lux_root.is_dir():
        fail(f"LuxMIPS root does not exist: {lux_root}")
    resolved_lux_root = lux_root.resolve(strict=True)
    if not within(resolved_lux_root, root):
        fail(f"LuxMIPS root escapes mounted root: {lux_root} -> {resolved_lux_root}")
    lux_root = resolved_lux_root
    return boot, root, lux_root


def tree_bytes(path: Path) -> int:
    return sum(item.stat().st_size for item in path.rglob("*") if item.is_file())


def existing_ancestor(path: Path) -> Path:
    current = path.expanduser().absolute()
    while not current.exists():
        if current.parent == current:
            fail(f"cannot find existing ancestor for {path}")
        current = current.parent
    return current


def require_space(path: Path, needed: int, purpose: str) -> None:
    free = shutil.disk_usage(existing_ancestor(path)).free
    reserve = 4 * 1024 * 1024
    if free < needed + reserve:
        fail(f"insufficient free space for {purpose}: need {needed + reserve}, have {free}")


def pair_state(boot: Path) -> dict[str, dict[str, object] | None]:
    pairs = {
        "current": ("vmlinux.uImage", "dtb.bin"),
        "previous": ("vmlinux.uImage.prev", "dtb_prev.bin"),
    }
    result: dict[str, dict[str, object] | None] = {}
    for label, names in pairs.items():
        paths = [boot / name for name in names]
        exists = [path.exists() for path in paths]
        if any(exists) and not all(exists):
            display = "active" if label == "current" else label
            fail(f"{display} boot pair is incomplete: {names}")
        if not any(exists):
            result[label] = None
            continue
        if any(path.is_symlink() or not path.is_file() for path in paths):
            fail(f"{label} boot pair must contain regular non-symlink files")
        result[label] = {
            names[0]: {"bytes": paths[0].stat().st_size, "sha256": sha256(paths[0])},
            names[1]: {"bytes": paths[1].stat().st_size, "sha256": sha256(paths[1])},
        }
    if result["current"] is None:
        fail("current boot pair is absent; refusing non-recovery install")
    return result


class FileOps:
    def copy_file(self, source: Path, target: Path) -> None:
        target.parent.mkdir(parents=True, exist_ok=True)
        with source.open("rb") as incoming, target.open("xb") as outgoing:
            shutil.copyfileobj(incoming, outgoing, 1024 * 1024)
            outgoing.flush()
            os.fsync(outgoing.fileno())
        shutil.copystat(source, target, follow_symlinks=False)

    def copy_tree(self, source: Path, target: Path) -> None:
        shutil.copytree(source, target, symlinks=True)

    def replace(self, source: Path, target: Path) -> None:
        os.replace(source, target)


def verified_copy(ops: FileOps, source: Path, target: Path) -> None:
    ops.copy_file(source, target)
    expected = sha256(source)
    actual = sha256(target)
    if actual != expected:
        fail(f"write-back sha256 mismatch for {target}: expected {expected}, got {actual}")


def copy_snapshot(ops: FileOps, boot: Path, destination: Path, names: tuple[str, str]) -> None:
    destination.mkdir(parents=True, exist_ok=False)
    for name in names:
        verified_copy(ops, boot / name, destination / name)


def verify_module_tree(source: Path, target: Path) -> None:
    source_files = {
        path.relative_to(source).as_posix(): sha256(path)
        for path in source.rglob("*") if path.is_file()
    }
    target_files = {
        path.relative_to(target).as_posix(): sha256(path)
        for path in target.rglob("*") if path.is_file()
    }
    if source_files != target_files:
        fail(f"module tree write-back mismatch at {target}")


def install_module_tree(
    ops: FileOps, source: Path, modules_parent: Path, release: str,
    backup: Path, stamp: str, sync_fn: Callable[[], None],
) -> None:
    target = modules_parent / release
    stage = modules_parent / f".{release}.incoming.{stamp}"
    hidden = modules_parent / f".{release}.replaced.{stamp}"
    if stage.exists() or hidden.exists():
        fail(f"stale module transaction path exists under {modules_parent}")
    if target.exists():
        backup.parent.mkdir(parents=True, exist_ok=True)
        ops.copy_tree(target, backup)
        verify_module_tree(target, backup)
    ops.copy_tree(source, stage)
    verify_module_tree(source, stage)
    hidden_live = False
    try:
        if target.exists():
            ops.replace(target, hidden)
            hidden_live = True
        ops.replace(stage, target)
        sync_fn()
        verify_module_tree(source, target)
    except Exception:
        if not target.exists() and hidden_live and hidden.exists():
            ops.replace(hidden, target)
            sync_fn()
        raise
    if hidden.exists():
        shutil.rmtree(hidden)


def hash_plan(bundle: Bundle, current: dict) -> dict:
    return {
        "current": current["current"],
        "previous": current["previous"],
        "planned": {
            "vmlinux.uImage": {"bytes": bundle.kernel.stat().st_size, "sha256": sha256(bundle.kernel)},
            "dtb.bin": {"bytes": bundle.dtb.stat().st_size, "sha256": sha256(bundle.dtb)},
        },
    }


def resolve_module_dirs(bundle: Bundle, root: Path, lux_root: Path) -> tuple[Path, Path]:
    """The LuxMIPS and Debian lib/modules directories, resolved and checked to stay inside
    their mounted roots; the release directory in each must not be a symlink."""
    module_locations = (
        (safe_target(lux_root, "lib/modules"), "LuxMIPS modules", lux_root),
        (safe_target(root, "lib/modules"), "Debian modules", root),
    )
    resolved_modules = []
    for path, label, allowed_root in module_locations:
        if not path.is_dir():
            fail(f"{label} directory does not exist: {path}")
        resolved = path.resolve(strict=True)
        if not within(resolved, allowed_root):
            fail(f"{label} directory escapes mounted root: {path} -> {resolved}")
        target = path / bundle.release
        if target.is_symlink():
            fail(f"{label} release target must not be a symlink: {target}")
        resolved_modules.append(resolved)
    lux_modules, debian_modules = resolved_modules
    return lux_modules, debian_modules


def require_deploy_space(
    bundle: Bundle, pairs: dict, boot: Path, root: Path, backup_dir: Path,
    module_dirs: tuple[Path, Path],
) -> None:
    """Room for staging plus backups: VFBOOT keeps both pairs and stages the new one, the
    root holds two module trees plus the replaced ones, the host keeps a copy of VFBOOT."""
    module_size = tree_bytes(bundle.modules)
    boot_existing = sum(
        value["bytes"]
        for pair in pairs.values() if pair
        for value in pair.values()
    )
    incoming_size = bundle.kernel.stat().st_size + bundle.dtb.stat().st_size
    require_space(boot, boot_existing + incoming_size * 2, "VFBOOT staging and USB backup")
    replaced_size = sum(
        tree_bytes(path / bundle.release)
        for path in module_dirs
        if (path / bundle.release).is_dir()
    )
    require_space(root, module_size * 2 + replaced_size + boot_existing, "dual-root modules and root backup")
    require_space(backup_dir, boot_existing, "host boot-pair backup")


def publish_pair(
    ops: FileOps, kernel: Path, dtb: Path, new_kernel: Path, new_dtb: Path,
    hidden: Path, hide_old: bool, sync_fn: Callable[[], None],
) -> None:
    """Rename a staged kernel/DTB pair into place. FAT cannot rename two files as one, so the
    old kernel is hidden first and the new kernel name is published last: after every step the
    loader sees a matching pair or no kernel at that name."""
    if hide_old:
        ops.replace(kernel, hidden)
        sync_fn()
    ops.replace(new_dtb, dtb)
    sync_fn()
    ops.replace(new_kernel, kernel)
    sync_fn()
    if hidden.exists():
        hidden.unlink()


def deploy(
    bundle: Bundle,
    layout: Layout,
    disk: str,
    backup_dir: Path | str,
    root_subdir: str,
    *,
    dry_run: bool = False,
    require_root: bool = True,
    sync_fn: Callable[[], None] = os.sync,
    ops: FileOps | None = None,
) -> dict:
    boot, root, lux_root = validate_layout(layout, disk, root_subdir)
    pairs = pair_state(boot)
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ") + f"-{os.getpid()}"
    backup_dir = Path(backup_dir).expanduser().absolute()
    lux_modules, debian_modules = resolve_module_dirs(bundle, root, lux_root)
    require_deploy_space(bundle, pairs, boot, root, backup_dir, (lux_modules, debian_modules))

    receipt = {
        "schema": 1,
        "mode": "dry-run" if dry_run else "installed",
        "stamp": stamp,
        "disk": disk,
        "layout": {
            "boot": vars(layout.boot) | {"mountpoint": str(layout.boot.mountpoint)},
            "swap": vars(layout.swap) | {"mountpoint": None},
            "root": vars(layout.root) | {"mountpoint": str(layout.root.mountpoint)},
        },
        "bundle": str(bundle.root),
        "kernel_release": bundle.release,
        "manifest_sha256": sha256(bundle.root / "manifest.json"),
        "boot_pairs": hash_plan(bundle, pairs),
        "module_targets": [str(lux_modules / bundle.release), str(debian_modules / bundle.release)],
        "swap_action": "validated-only; no reads or writes",
    }
    print(json.dumps(receipt, indent=2, sort_keys=True, default=str))
    if dry_run:
        return receipt
    if require_root and os.geteuid() != 0:
        fail("modern install requires root; rerun the same command through sudo -A")

    ops = ops or FileOps()
    host_snapshot = backup_dir / stamp / "vfboot"
    usb_boot_snapshot = boot / ".vf320-backups" / stamp / "vfboot"
    root_module_snapshot = root / ".vf320-backups" / stamp / "modules"
    for path, mount_root in ((usb_boot_snapshot, boot), (root_module_snapshot, root)):
        resolved = path.resolve(strict=False)
        if not within(resolved, mount_root):
            fail(f"backup path escapes mounted root: {path} -> {resolved}")
    for destination in (host_snapshot, usb_boot_snapshot):
        copy_snapshot(ops, boot, destination / "current", ("vmlinux.uImage", "dtb.bin"))
        if pairs["previous"] is not None:
            copy_snapshot(ops, boot, destination / "previous", ("vmlinux.uImage.prev", "dtb_prev.bin"))

    install_module_tree(
        ops, bundle.modules, lux_modules, bundle.release,
        root_module_snapshot / root_subdir / bundle.release, stamp, sync_fn,
    )
    install_module_tree(
        ops, bundle.modules, debian_modules, bundle.release,
        root_module_snapshot / "debian" / bundle.release, stamp, sync_fn,
    )

    incoming_kernel = boot / f".vmlinux.uImage.incoming.{stamp}"
    incoming_dtb = boot / f".dtb.bin.incoming.{stamp}"
    previous_kernel_new = boot / f".vmlinux.uImage.prev.incoming.{stamp}"
    previous_dtb_new = boot / f".dtb_prev.bin.incoming.{stamp}"
    for path in (incoming_kernel, incoming_dtb, previous_kernel_new, previous_dtb_new):
        if path.exists():
            fail(f"stale boot transaction file exists: {path}")
    # Read back every staged file before changing a loader-visible name.
    verified_copy(ops, bundle.kernel, incoming_kernel)
    verified_copy(ops, bundle.dtb, incoming_dtb)
    verified_copy(ops, boot / "vmlinux.uImage", previous_kernel_new)
    verified_copy(ops, boot / "dtb.bin", previous_dtb_new)

    # The old active pair becomes the previous pair first, then the new pair goes live.
    publish_pair(ops, boot / "vmlinux.uImage.prev", boot / "dtb_prev.bin",
                 previous_kernel_new, previous_dtb_new,
                 boot / f".vmlinux.uImage.prev.old.{stamp}", pairs["previous"] is not None, sync_fn)
    publish_pair(ops, boot / "vmlinux.uImage", boot / "dtb.bin", incoming_kernel, incoming_dtb,
                 boot / f".vmlinux.uImage.old.{stamp}", True, sync_fn)

    final_pairs = pair_state(boot)
    receipt["boot_pairs_after"] = final_pairs
    receipt_text = json.dumps(receipt, indent=2, sort_keys=True, default=str) + "\n"
    (backup_dir / stamp / "receipt.json").write_text(receipt_text)
    (boot / ".vf320-backups" / stamp / "receipt.json").write_text(receipt_text)
    sync_fn()
    print(f"installed {bundle.release}; receipt: {backup_dir / stamp / 'receipt.json'}")
    return receipt


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", required=True, type=Path)
    parser.add_argument("--disk", required=True)
    parser.add_argument("--backup-dir", required=True, type=Path)
    parser.add_argument("--root-subdir", default="luxmips")
    parser.add_argument("--dry-run", action="store_true")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        bundle = validate_bundle(args.bundle)
        layout = discover_layout(args.disk)
        deploy(
            bundle, layout, args.disk, args.backup_dir, args.root_subdir,
            dry_run=args.dry_run,
        )
    except (InstallError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
