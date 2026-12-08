#!/usr/bin/env python3
"""Validate, fetch, plan, and apply complete VF320 release components."""

import argparse
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import shlex
import struct
import tarfile
import tempfile
import urllib.error
import urllib.parse
import urllib.request
import zlib

try:
    import vf320sh
except ModuleNotFoundError:  # Support import-by-path in the repository test suite.
    import importlib.util
    _vf_spec = importlib.util.spec_from_file_location(
        "vf320sh", Path(__file__).resolve().with_name("vf320sh.py"))
    vf320sh = importlib.util.module_from_spec(_vf_spec)
    _vf_spec.loader.exec_module(vf320sh)


BOARD = "HC16D3100V10"
CHANNELS = {"stable", "testing"}
KINDS = {"hcfota", "linux-prism-bundle", "prism-package"}
RESERVED_PRISM_CLASSES = {"bootloader", "driver", "dtb", "firmware", "kernel"}
VF320_PARTS = {
    0x000000: 0x096000,
    0x096000: 0x010000,
    0x0A6000: 0x73A000,
    0x7E0000: 0x800000,
    0xFE0000: 0x020000,
}
DATA_OFFSET = 0x440
MAX_MANIFEST_BYTES = 1024 * 1024
MAX_ARTIFACT_BYTES = 256 * 1024 * 1024
MAX_PRISM_UNPACKED_BYTES = 512 * 1024 * 1024
MAX_KERNEL_UNCOMPRESSED_BYTES = 64 * 1024 * 1024
VF320_LINUX_LOAD = 0x80000000
SAFE_ID = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,95}$")
SHA256 = re.compile(r"^[0-9a-f]{64}$")
PRISM_TOKEN = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]*$")


class ReleaseError(RuntimeError):
    pass


def _safe_relative(value):
    if not isinstance(value, str) or "\\" in value or "\0" in value:
        raise ReleaseError("component path must be a safe relative POSIX path")
    path = PurePosixPath(value)
    if path.is_absolute() or not path.parts or any(part in ("", ".", "..") for part in path.parts):
        raise ReleaseError(f"unsafe component path: {value!r}")
    return path


def _sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _read_json(path):
    try:
        if path.stat().st_size > MAX_MANIFEST_BYTES:
            raise ReleaseError("release manifest exceeds 1 MiB")
        return json.loads(path.read_text(encoding="utf-8"))
    except ReleaseError:
        raise
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        raise ReleaseError(f"cannot read release manifest: {exc}") from exc


def load_manifest(manifest_path):
    manifest_path = Path(manifest_path).resolve()
    value = _read_json(manifest_path)
    if not isinstance(value, dict) or value.get("schema") != 1:
        raise ReleaseError("release manifest schema must be 1")
    release_id = value.get("release_id")
    if not isinstance(release_id, str) or not SAFE_ID.fullmatch(release_id):
        raise ReleaseError("release_id must be a safe slug")
    if value.get("channel") not in CHANNELS:
        raise ReleaseError("channel must be stable or testing")
    if value.get("board") != BOARD:
        raise ReleaseError(f"release board must be {BOARD}")
    components = value.get("components")
    if not isinstance(components, list) or not components:
        raise ReleaseError("components must be a non-empty list")

    names = set()
    root = manifest_path.parent
    normalized = []
    for component in components:
        if not isinstance(component, dict):
            raise ReleaseError("each component must be an object")
        name = component.get("name")
        if not isinstance(name, str) or not SAFE_ID.fullmatch(name) or name in names:
            raise ReleaseError("component names must be unique safe slugs")
        names.add(name)
        kind = component.get("kind")
        if kind not in KINDS:
            raise ReleaseError(f"unsupported component kind for {name}: {kind!r}")
        relative = _safe_relative(component.get("path"))
        digest = component.get("sha256")
        size = component.get("size")
        if not isinstance(digest, str) or not SHA256.fullmatch(digest):
            raise ReleaseError(f"invalid sha256 for {name}")
        if not isinstance(size, int) or isinstance(size, bool) or size < 0 or size > MAX_ARTIFACT_BYTES:
            raise ReleaseError(f"invalid size for {name}")
        artifact = root.joinpath(*relative.parts)
        try:
            resolved = artifact.resolve(strict=True)
            resolved.relative_to(root)
        except (OSError, ValueError) as exc:
            raise ReleaseError(f"component path escapes or is missing for {name}") from exc
        if not resolved.is_file() or resolved.stat().st_size != size:
            raise ReleaseError(f"size mismatch for {name}")
        if _sha256_file(resolved) != digest:
            raise ReleaseError(f"sha256 mismatch for {name}")
        normalized.append({**component, "file": resolved, "relative": relative})
    return {**value, "manifest_path": manifest_path, "components": normalized}


def validate_hcfota(path):
    data = Path(path).read_bytes()
    if len(data) < DATA_OFFSET:
        raise ReleaseError("HCFOTA is shorter than its header and entry table")
    total_payload = len(data) - 0x40
    unpack = lambda offset: struct.unpack_from("<I", data, offset)[0]
    if unpack(0x0C) != total_payload or unpack(0x20) != total_payload:
        raise ReleaseError("HCFOTA payload length fields do not match file size")
    if data[5] != 0:
        raise ReleaseError("compressed HCFOTA is unsupported")
    if data[6] != 0:
        raise ReleaseError("HCFOTA may not bypass the device version check")
    if data[7] != 0:
        raise ReleaseError("HCFOTA may not suppress the persistent version update")
    if data[0x30] != 0 or data[0x31] != 0:
        raise ReleaseError("HCFOTA whole-chip erase flags must be zero")
    board = data[0x10:0x20].split(b"\0", 1)[0].decode("ascii", "replace")
    if board != BOARD:
        raise ReleaseError(f"HCFOTA board is {board!r}, expected {BOARD}")
    entries = unpack(0x44)
    if entries < 1 or entries > 31:
        raise ReleaseError("HCFOTA entry count must be between 1 and 31")
    whole = bytearray(data)
    whole[0:4] = b"\0" * 4
    payload = bytearray(data[0x40:])
    payload[0:4] = b"\0" * 4
    if zlib.crc32(whole) & 0xFFFFFFFF != unpack(0):
        raise ReleaseError("HCFOTA outer CRC is invalid")
    if zlib.crc32(payload) & 0xFFFFFFFF != unpack(0x40):
        raise ReleaseError("HCFOTA payload CRC is invalid")

    bootloader = False
    enabled = 0
    for index in range(entries):
        offset = 0x60 + index * 0x20
        upgrade_enable = data[offset + 3]
        payload_offset, length, erase_length = struct.unpack_from("<III", data, offset + 4)
        entry_type = data[offset + 0x10]
        flash_offset = unpack(offset + 0x14)
        if payload_offset > len(data) - DATA_OFFSET or length > len(data) - DATA_OFFSET - payload_offset:
            raise ReleaseError(f"HCFOTA entry {index} payload extent is outside the file")
        if not upgrade_enable:
            continue
        if entry_type != 0:
            raise ReleaseError(f"HCFOTA enabled entry {index} is non-NORMAL")
        if data[offset + 2] != 0:
            raise ReleaseError(f"HCFOTA enabled entry {index} does not target SPI NOR")
        enabled += 1
        partition_size = VF320_PARTS.get(flash_offset)
        if (partition_size is None or length == 0 or erase_length == 0 or
                erase_length > partition_size or erase_length < length):
            raise ReleaseError(
                f"HCFOTA entry {index} is outside a known VF320 partition")
        if flash_offset == 0:
            bootloader = True
    if not enabled:
        raise ReleaseError("HCFOTA has no enabled normal flash entries")
    return {
        "version": unpack(8),
        "ignore_version_check": False,
        "bootloader": bootloader,
        "entries": enabled,
    }


def _safe_tar_members(archive, label):
    seen = set()
    members = []
    for member in archive.getmembers():
        name = PurePosixPath(member.name)
        if (name.is_absolute() or not name.parts or
                any(part in ("", ".", "..") for part in name.parts) or
                member.name in seen or not (member.isfile() or member.isdir())):
            raise ReleaseError(f"unsafe {label} member: {member.name!r}")
        seen.add(member.name)
        if member.isfile():
            members.append(member)
    return members


def _prism_path(value, label):
    if (not re.fullmatch(r"/[A-Za-z0-9._+/-]+", value) or
            any(part in ("", ".", "..") for part in value.split("/")[1:])):
        raise ReleaseError(f"unsafe {label} path: {value!r}")
    return value


def _parse_prism_manifest(text, label):
    fields = {}
    entries = {}
    for line_number, line in enumerate(text.splitlines(), 1):
        if not line:
            continue
        field = re.fullmatch(r"([A-Za-z][A-Za-z0-9-]*):(?: (.*))?", line)
        if field:
            key, value = field.group(1), field.group(2) or ""
            if key in fields:
                raise ReleaseError(f"{label} has duplicate manifest field {key}")
            fields[key] = value
            continue
        parts = line.split()
        if not parts or parts[0] not in ("F", "D", "L"):
            raise ReleaseError(f"{label} has malformed manifest line {line_number}")
        kind = parts[0]
        expected = 4 if kind == "F" else 3
        if len(parts) != expected:
            raise ReleaseError(f"{label} has malformed {kind} entry on line {line_number}")
        if kind in ("F", "D"):
            mode = parts[1]
            if not re.fullmatch(r"[0-7]{3,4}", mode):
                raise ReleaseError(f"{label} has invalid mode on line {line_number}")
        path = _prism_path(parts[-1], label)
        if path in entries:
            raise ReleaseError(f"{label} has duplicate payload path {path}")
        if kind == "F" and not SHA256.fullmatch(parts[2]):
            raise ReleaseError(f"{label} has invalid file hash on line {line_number}")
        if kind == "L" and (not parts[1] or any(c.isspace() for c in parts[1]) or "\0" in parts[1]):
            raise ReleaseError(f"{label} has invalid symlink target on line {line_number}")
        entries[path] = tuple(parts)

    required = {"Name", "Version", "Arch", "Class", "Data-SHA256", "Payload-Bytes", "Files"}
    missing = required - fields.keys()
    if missing:
        raise ReleaseError(f"{label} manifest lacks: {', '.join(sorted(missing))}")
    allowed = required | {"Built", "Requires", "Kernel-Release"}
    unknown = fields.keys() - allowed
    if unknown:
        raise ReleaseError(f"{label} has unknown manifest field: {', '.join(sorted(unknown))}")
    for key in ("Name", "Version"):
        if not PRISM_TOKEN.fullmatch(fields[key]):
            raise ReleaseError(f"{label} has invalid {key}")
    if fields["Arch"] != "mipsel":
        raise ReleaseError(f"{label} Arch must be mipsel")
    if not re.fullmatch(r"[a-z][a-z0-9._-]*", fields["Class"]):
        raise ReleaseError(f"{label} has invalid Class")
    if not SHA256.fullmatch(fields["Data-SHA256"]):
        raise ReleaseError(f"{label} has invalid Data-SHA256")
    try:
        payload_bytes = int(fields["Payload-Bytes"])
        file_count = int(fields["Files"])
    except ValueError as exc:
        raise ReleaseError(f"{label} has non-numeric payload counts") from exc
    if payload_bytes < 0 or file_count < 0:
        raise ReleaseError(f"{label} has negative payload counts")
    actual_files = sum(1 for entry in entries.values() if entry[0] == "F")
    if file_count != actual_files:
        raise ReleaseError(f"{label} Files does not match manifest F entries")
    requires = fields.get("Requires", "").split()
    if len(requires) != len(set(requires)) or any(not PRISM_TOKEN.fullmatch(dep) for dep in requires):
        raise ReleaseError(f"{label} has invalid Requires")
    kernel_release = fields.get("Kernel-Release")
    if kernel_release is not None and not PRISM_TOKEN.fullmatch(kernel_release):
        raise ReleaseError(f"{label} has invalid Kernel-Release")
    return fields, entries, requires, kernel_release, payload_bytes


def _inner_member_path(name, label):
    if name in (".", "./"):
        return None
    if name.startswith("./"):
        name = name[2:]
    path = PurePosixPath(name)
    if (path.is_absolute() or not path.parts or
            any(part in ("", ".", "..") for part in path.parts)):
        raise ReleaseError(f"unsafe {label} payload member: {name!r}")
    return _prism_path("/" + path.as_posix(), label)


def _elf_module_release(data, label):
    if (len(data) < 52 or data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1 or
            struct.unpack_from("<H", data, 18)[0] != 8):
        raise ReleaseError(f"{label} is not an ELF32 little-endian MIPS kernel module")
    endian = "<" if data[5] == 1 else ">"
    if data[4] == 1:
        shoff = struct.unpack_from(endian + "I", data, 0x20)[0]
        shentsize, shnum, shstrndx = struct.unpack_from(endian + "HHH", data, 0x2E)
        offset_at, size_at, word = 16, 20, "I"
    else:
        if len(data) < 64:
            raise ReleaseError(f"{label} has a truncated ELF header")
        shoff = struct.unpack_from(endian + "Q", data, 0x28)[0]
        shentsize, shnum, shstrndx = struct.unpack_from(endian + "HHH", data, 0x3A)
        offset_at, size_at, word = 24, 32, "Q"
    minimum = 40 if data[4] == 1 else 64
    if (shentsize < minimum or shnum < 2 or shstrndx >= shnum or
            shoff > len(data) or shnum > (len(data) - shoff) // shentsize):
        raise ReleaseError(f"{label} has an invalid ELF section table")

    def section(index):
        start = shoff + index * shentsize
        name = struct.unpack_from(endian + "I", data, start)[0]
        section_type = struct.unpack_from(endian + "I", data, start + 4)[0]
        offset = struct.unpack_from(endian + word, data, start + offset_at)[0]
        size = struct.unpack_from(endian + word, data, start + size_at)[0]
        if section_type != 8 and (offset > len(data) or size > len(data) - offset):
            raise ReleaseError(f"{label} has an out-of-bounds ELF section")
        return name, section_type, offset, size

    _name, _type, strings_offset, strings_size = section(shstrndx)
    strings = data[strings_offset:strings_offset + strings_size]
    modinfo = None
    for index in range(shnum):
        name_offset, section_type, offset, size = section(index)
        if name_offset >= len(strings):
            raise ReleaseError(f"{label} has an invalid ELF section name")
        name = strings[name_offset:].split(b"\0", 1)[0]
        if name == b".modinfo":
            if modinfo is not None:
                raise ReleaseError(f"{label} has duplicate .modinfo sections")
            if section_type == 8:
                raise ReleaseError(f"{label} has a non-file .modinfo section")
            modinfo = data[offset:offset + size]
    if modinfo is None:
        raise ReleaseError(f"{label} has no .modinfo section")
    values = [item[len(b"vermagic="):] for item in modinfo.split(b"\0")
              if item.startswith(b"vermagic=")]
    if len(values) != 1:
        raise ReleaseError(f"{label} must contain one vermagic")
    try:
        value = values[0].decode("ascii")
    except UnicodeDecodeError as exc:
        raise ReleaseError(f"{label} has non-ASCII vermagic") from exc
    release = value.split(None, 1)[0] if value else ""
    if not PRISM_TOKEN.fullmatch(release):
        raise ReleaseError(f"{label} has invalid vermagic")
    return release


def _validate_kernel_uimage(data, kernel_release, label):
    if len(data) < 64:
        raise ReleaseError(f"{label} is shorter than the U-Boot header")
    fields = struct.unpack(">7I4B32s", data[:64])
    magic, header_crc, _stamp, size, load, entry, data_crc, os_id, arch, kind, comp, name = fields
    if magic != 0x27051956:
        raise ReleaseError(f"{label} has invalid U-Boot magic")
    header = bytearray(data[:64])
    header[4:8] = b"\0" * 4
    if zlib.crc32(header) & 0xFFFFFFFF != header_crc:
        raise ReleaseError(f"{label} has invalid U-Boot header CRC")
    if size != len(data) - 64:
        raise ReleaseError(f"{label} U-Boot payload length does not match")
    payload = data[64:]
    if zlib.crc32(payload) & 0xFFFFFFFF != data_crc:
        raise ReleaseError(f"{label} has invalid U-Boot data CRC")
    if (os_id, arch, kind, comp) != (5, 5, 2, 1):
        raise ReleaseError(f"{label} must be a gzip Linux/MIPS kernel uImage")
    if load != VF320_LINUX_LOAD:
        raise ReleaseError(f"{label} has unexpected VF320 load address")
    image_name = name.split(b"\0", 1)[0]
    if not image_name.startswith(b"vmlinux"):
        raise ReleaseError(f"{label} has unexpected U-Boot image name")
    try:
        decompressor = zlib.decompressobj(16 + zlib.MAX_WBITS)
        raw = decompressor.decompress(payload, MAX_KERNEL_UNCOMPRESSED_BYTES + 1)
        if len(raw) > MAX_KERNEL_UNCOMPRESSED_BYTES or decompressor.unconsumed_tail:
            raise ReleaseError(f"{label} uncompressed kernel exceeds limit")
        raw += decompressor.flush(MAX_KERNEL_UNCOMPRESSED_BYTES + 1 - len(raw))
    except zlib.error as exc:
        raise ReleaseError(f"{label} gzip payload is invalid: {exc}") from exc
    if not decompressor.eof or decompressor.unused_data or len(raw) > MAX_KERNEL_UNCOMPRESSED_BYTES:
        raise ReleaseError(f"{label} gzip payload is incomplete or oversized")
    if entry & 3 or not load <= entry <= load + len(raw) - 4:
        raise ReleaseError(f"{label} has unaligned or out-of-image VF320 entry address")
    marker = b"Linux version " + kernel_release.encode("ascii") + b" "
    if marker not in raw:
        raise ReleaseError(f"{label} does not contain Linux release {kernel_release!r}")


def _validate_kernel_dtb(data, label):
    if len(data) < 40:
        raise ReleaseError(f"{label} is shorter than an FDT header")
    magic, total = struct.unpack_from(">II", data)
    if magic != 0xD00DFEED or total < 40 or total > len(data):
        raise ReleaseError(f"{label} has invalid FDT magic or totalsize")


def prism_metadata(data, label="Prism package"):
    try:
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:*") as archive:
            members = _safe_tar_members(archive, label)
            manifests = [m for m in members if m.name == "manifest"]
            payloads = [m for m in members if m.name == "data.tar.gz"]
            allowed = {"manifest", "data.tar.gz", "hooks/post-install"}
            unexpected = [member.name for member in members if member.name not in allowed]
            if unexpected:
                raise ReleaseError(f"{label} has unexpected outer member {unexpected[0]!r}")
            if len(manifests) != 1 or len(payloads) != 1:
                raise ReleaseError(f"{label} must contain exactly one manifest and data.tar.gz")
            if manifests[0].size > MAX_MANIFEST_BYTES:
                raise ReleaseError(f"{label} manifest exceeds 1 MiB")
            text = archive.extractfile(manifests[0]).read().decode("utf-8")
            payload = archive.extractfile(payloads[0]).read()
    except ReleaseError:
        raise
    except (tarfile.TarError, OSError, UnicodeError) as exc:
        raise ReleaseError(f"invalid {label}: {exc}") from exc
    fields, entries, requires, kernel_release, payload_bytes = _parse_prism_manifest(text, label)
    if len(payload) != payload_bytes:
        raise ReleaseError(f"{label} Payload-Bytes does not match data.tar.gz")
    if hashlib.sha256(payload).hexdigest() != fields["Data-SHA256"]:
        raise ReleaseError(f"{label} Data-SHA256 does not match data.tar.gz")

    inner = {}
    unpacked_bytes = 0
    try:
        with tarfile.open(fileobj=io.BytesIO(payload), mode="r:gz") as archive:
            for member in archive.getmembers():
                path = _inner_member_path(member.name, label)
                if path is None:
                    if not member.isdir():
                        raise ReleaseError(f"unsafe {label} payload root type")
                    continue
                if path in inner:
                    raise ReleaseError(f"{label} has duplicate inner member {path}")
                if not (member.isfile() or member.isdir() or member.issym()):
                    raise ReleaseError(f"unsafe {label} payload type for {path}")
                if member.isfile():
                    unpacked_bytes += member.size
                    if unpacked_bytes > MAX_PRISM_UNPACKED_BYTES:
                        raise ReleaseError(f"{label} unpacked payload exceeds limit")
                inner[path] = member
            if set(inner) != set(entries):
                missing = sorted(set(entries) - set(inner))
                extra = sorted(set(inner) - set(entries))
                raise ReleaseError(f"{label} inner members do not match manifest F/D/L "
                                   f"(missing={missing[:1]}, extra={extra[:1]})")
            ko_files = {}
            boot_files = {}
            for path, entry in entries.items():
                member = inner[path]
                kind = entry[0]
                if ((kind == "F" and not member.isfile()) or
                        (kind == "D" and not member.isdir()) or
                        (kind == "L" and not member.issym())):
                    raise ReleaseError(f"{label} payload type mismatch for {path}")
                if kind in ("F", "D") and (member.mode & 0o7777) != int(entry[1], 8):
                    raise ReleaseError(f"{label} payload mode mismatch for {path}")
                if kind == "F":
                    extracted = archive.extractfile(member)
                    body = extracted.read()
                    if hashlib.sha256(body).hexdigest() != entry[2]:
                        raise ReleaseError(f"{label} file hash mismatch for {path}")
                    if path.endswith(".ko"):
                        ko_files[path] = body
                    if path in ("/vmlinux.uImage", "/dtb.bin"):
                        boot_files[path] = body
                elif kind == "L" and member.linkname != entry[1]:
                    raise ReleaseError(f"{label} symlink target mismatch for {path}")
    except ReleaseError:
        raise
    except (tarfile.TarError, OSError) as exc:
        raise ReleaseError(f"invalid {label} data.tar.gz: {exc}") from exc
    return {
        "class": fields["Class"], "name": fields["Name"], "files": set(entries),
        "entries": entries, "requires": requires, "kernel_release": kernel_release,
        "ko_files": ko_files, "boot_files": boot_files,
    }


def prism_class(data, label="Prism package"):
    return prism_metadata(data, label)["class"]


def validate_prism_package(path):
    package_class = prism_class(Path(path).read_bytes())
    if (not re.fullmatch(r"[a-z][a-z0-9._-]*", package_class) or
            package_class in RESERVED_PRISM_CLASSES):
        raise ReleaseError(f"prism-package Class must be a normal userspace class, got {package_class!r}")
    return package_class


def validate_linux_bundle(path):
    try:
        with tarfile.open(path, mode="r:*") as archive:
            members = _safe_tar_members(archive, "Linux bundle")
            files = {member.name: member for member in members}
            allowed = []
            for name in files:
                if name == "kernel.prism" or (name.startswith("modules/") and name.endswith(".prism")) or (
                        name.startswith("packages/") and name.endswith(".prism")):
                    allowed.append(name)
                else:
                    raise ReleaseError(f"unexpected Linux bundle member: {name}")
            if "kernel.prism" not in files:
                raise ReleaseError("Linux bundle must contain exactly kernel.prism")
            metadata = {}
            for name in allowed:
                extracted = archive.extractfile(files[name])
                metadata[name] = prism_metadata(extracted.read(), f"Linux bundle {name}")
    except ReleaseError:
        raise
    except (tarfile.TarError, OSError) as exc:
        raise ReleaseError(f"invalid Linux bundle: {exc}") from exc
    if not any(name.startswith("modules/") for name in metadata):
        raise ReleaseError("Linux bundle must contain at least one modules/*.prism package")
    names = {}
    for member, package in metadata.items():
        if package["name"] in names:
            raise ReleaseError(f"duplicate Prism package name {package['name']!r}")
        names[package["name"]] = member
    kernel_package = metadata["kernel.prism"]
    if kernel_package["class"] != "kernel":
        raise ReleaseError("kernel.prism must have Class: kernel")
    if kernel_package["files"] != {"/dtb.bin", "/vmlinux.uImage"}:
        raise ReleaseError("kernel.prism must contain exactly the paired DTB and kernel payload")
    kernel_release = kernel_package["kernel_release"]
    if not kernel_release:
        raise ReleaseError("kernel.prism must declare Kernel-Release")
    _validate_kernel_uimage(metadata["kernel.prism"]["boot_files"]["/vmlinux.uImage"],
                            kernel_release, "kernel.prism:/vmlinux.uImage")
    _validate_kernel_dtb(metadata["kernel.prism"]["boot_files"]["/dtb.bin"],
                         "kernel.prism:/dtb.bin")
    for name, package in metadata.items():
        package_class = package["class"]
        if name.startswith("modules/") and package_class != "driver":
            raise ReleaseError(f"{name} must have Class: driver")
        if name.startswith("modules/"):
            if package["kernel_release"] != kernel_release:
                raise ReleaseError(f"{name} Kernel-Release does not match kernel.prism")
            roots = (f"/lib/modules/{kernel_release}/", f"/usr/lib/modules/{kernel_release}/")
            file_paths = [path for path, entry in package["entries"].items() if entry[0] == "F"]
            if not package["ko_files"]:
                raise ReleaseError(f"{name} contains no .ko modules")
            if any(not path.startswith(roots) for path in file_paths):
                raise ReleaseError(f"{name} has a file outside Kernel-Release module paths")
            for path, body in package["ko_files"].items():
                vermagic = _elf_module_release(body, f"{name}:{path}")
                if vermagic != kernel_release:
                    raise ReleaseError(f"{name}:{path} vermagic {vermagic!r} does not match "
                                       f"Kernel-Release {kernel_release!r}")
        if (name.startswith("packages/") and
                (not re.fullmatch(r"[a-z][a-z0-9._-]*", package_class) or
                 package_class in RESERVED_PRISM_CLASSES)):
            raise ReleaseError(f"{name} must have a normal userspace Class")
    if metadata["kernel.prism"]["requires"]:
        raise ReleaseError("kernel.prism may not declare Requires")

    def topo(members, phase):
        member_set = set(members)
        dependencies = {}
        for member in members:
            deps = set()
            for dependency in metadata[member]["requires"]:
                target = names.get(dependency)
                if target is None:
                    continue  # Device Prism verifies already-installed external dependencies.
                if target not in member_set:
                    if phase == "packages" and target.startswith("modules/"):
                        raise ReleaseError(f"ordinary package {member} depends on a driver")
                    if target == "kernel.prism":
                        raise ReleaseError(f"{member} depends on kernel.prism")
                    continue
                deps.add(target)
            dependencies[member] = deps
        ordered = []
        while dependencies:
            ready = sorted(member for member, deps in dependencies.items() if not deps)
            if not ready:
                raise ReleaseError(f"dependency cycle in bundled {phase}")
            for member in ready:
                ordered.append(member)
                dependencies.pop(member)
            for deps in dependencies.values():
                deps.difference_update(ready)
        return ordered

    package_members = [name for name in metadata if name.startswith("packages/")]
    module_members = [name for name in metadata if name.startswith("modules/")]
    return {
        "modules": topo(module_members, "drivers"),
        "packages": topo(package_members, "packages"),
        "kernel": "kernel.prism",
        "kernel_release": kernel_release,
    }


def _validate_component(component):
    if component["kind"] == "hcfota":
        return validate_hcfota(component["file"])
    if component["kind"] == "linux-prism-bundle":
        return validate_linux_bundle(component["file"])
    return {"class": validate_prism_package(component["file"])}


def plan_release(manifest_path, component_names=None):
    release = load_manifest(manifest_path)
    wanted = set(component_names or [])
    known = {component["name"] for component in release["components"]}
    missing = wanted - known
    if missing:
        raise ReleaseError(f"unknown component(s): {', '.join(sorted(missing))}")
    result = []
    for component in release["components"]:
        if wanted and component["name"] not in wanted:
            continue
        details = _validate_component(component)
        result.append({
            "name": component["name"],
            "kind": component["kind"],
            "path": component["path"],
            "size": component["size"],
            "sha256": component["sha256"],
            "route": "hcrtos:http-or-telnet" if component["kind"] == "hcfota" else "linux:ssh-or-uart",
            "details": details,
        })
    return result


def _require_linux(result):
    text = result.stdout.decode("utf-8", "replace")
    if not any(line.strip() == "Linux" for line in text.splitlines()):
        raise ReleaseError("remote uname -s did not identify Linux")


def _ssh_backend(host, user, port, identity):
    def command(value, timeout=30.0):
        return vf320sh.ssh_checked_command(host, value, user=user, port=port,
                                           identity=identity, timeout=timeout)

    def transfer(local, remote):
        return vf320sh.ssh_verified_put_file(host, local, remote, user=user, port=port,
                                             identity=identity)
    return command, transfer, lambda: None


def _uart_backend(port, baud):
    if port == "auto":
        ports = vf320sh.detect_uart_ports()
        if len(ports) != 1:
            raise ReleaseError("--uart-port auto requires exactly one detected UART")
        port = ports[0]
    transport = vf320sh.UartTransport(port, baud)
    try:
        transport.connect()
    except Exception as exc:
        raise ReleaseError(f"UART connect failed: {exc}") from exc

    def command(value, timeout=30.0):
        return vf320sh.agent_checked_command(transport, value, timeout=timeout)

    def transfer(local, remote):
        return vf320sh.agent_verified_put_file(transport, local, remote)
    return command, transfer, transport.close


def _linux_apply(release, component, transport, *, host=None, ssh_user="root", ssh_port=22,
                 identity=None, uart_port="auto", baud=115200):
    if transport == "ssh":
        if not host:
            raise ReleaseError("SSH apply requires --host")
        command, transfer, close = _ssh_backend(host, ssh_user, ssh_port, identity)
    elif transport == "uart":
        command, transfer, close = _uart_backend(uart_port, baud)
    else:
        raise ReleaseError("Linux components require --transport ssh or uart")
    stage = f"/var/lib/prism/ultraupgrade/{release['release_id']}"
    quoted_stage = shlex.quote(stage)
    try:
        _require_linux(command("uname -s"))
        command(f"mkdir -p {quoted_stage} && chmod 700 {quoted_stage}")
        remote = f"{stage}/{component['name']}"
        if component["kind"] == "prism-package":
            remote += ".prism"
            transfer(component["file"], remote)
            command(f"prism install-file {shlex.quote(remote)}", timeout=180.0)
            return

        details = validate_linux_bundle(component["file"])
        remote += ".tar"
        unpacked = f"{stage}/{component['name']}.d"
        transfer(component["file"], remote)
        command(f"rm -rf {shlex.quote(unpacked)} && mkdir -p {shlex.quote(unpacked)} && "
                f"tar -xf {shlex.quote(remote)} -C {shlex.quote(unpacked)}")
        for member in details["packages"] + details["modules"]:
            command(f"prism install-file {shlex.quote(unpacked + '/' + member)}", timeout=180.0)
        command(f"prism kernel-install {shlex.quote(unpacked + '/kernel.prism')}", timeout=300.0)
    finally:
        close()


def apply_component(manifest_path, component_name, transport, *, host=None, http_port=80,
                    telnet_port=23,
                    ssh_user="root", ssh_port=22, identity=None, uart_port="auto", baud=115200,
                    allow_bootloader=False):
    release = load_manifest(manifest_path)
    selected = [c for c in release["components"] if c["name"] == component_name]
    if len(selected) != 1:
        raise ReleaseError(f"unknown component: {component_name}")
    component = selected[0]
    details = _validate_component(component)
    if component["kind"] == "hcfota":
        if transport not in ("auto", "http", "telnet") or not host:
            raise ReleaseError("HCFOTA requires --transport auto, http or telnet and --host")
        if details["bootloader"] and not allow_bootloader:
            raise ReleaseError("bootloader HCFOTA requires --allow-bootloader")

        # On stock/custom HCRTOS the cast-screen HTTP server is transient;
        # the native vsh/Telnet updater remains available in normal menus.
        # Choose BEFORE any upload: never switch transports after a possible
        # upload, disconnect or ambiguous flash result.
        preflight_http = None
        if transport == "auto":
            try:
                preflight_http = vf320sh.http_request(
                    host, "/setting_get", port=http_port, timeout=3)
            except OSError:
                transport = "telnet"
            else:
                transport = "http"
        if transport == "telnet":
            connection = vf320sh.TelnetTransport(host, telnet_port)
            try:
                try:
                    connection.connect()
                    uname = vf320sh.agent_exec(connection, "uname", timeout=20.0)
                except Exception as exc:
                    raise ReleaseError(f"HCRTOS Telnet preflight failed: {exc}") from exc
                if not re.search(rb"(?<![A-Za-z0-9])" + BOARD.encode("ascii") +
                                 rb"(?![A-Za-z0-9])", uname):
                    raise ReleaseError(f"HCRTOS uname did not identify {BOARD}")
                # The native HCFOTA updater enforces the image version. HCRTOS uname
                # does not expose a separately trustworthy installed-version value.
                vf320sh.hcrtos_checked_ota(connection, component["file"])
            finally:
                connection.close()
            return
        try:
            raw_settings = (
                preflight_http if preflight_http is not None else
                vf320sh.http_request(host, "/setting_get", port=http_port))
            settings = json.loads(raw_settings)
        except Exception as exc:
            raise ReleaseError(f"cannot validate projector settings: {exc}") from exc
        if not isinstance(settings, dict) or settings.get("product") != BOARD:
            raise ReleaseError("projector product does not match release board")
        try:
            device_version = int(settings["version"])
        except (KeyError, TypeError, ValueError) as exc:
            raise ReleaseError("projector settings contain no valid version") from exc
        if not details["ignore_version_check"] and details["version"] <= device_version:
            raise ReleaseError(
                f"HCFOTA version {details['version']} does not exceed device version {device_version}")
        body = component["file"].read_bytes()
        # Deliberately one upload attempt and no post-upload request: the device may
        # reboot after accepting the body, so an ambiguous result must not be retried.
        vf320sh.http_request(host, "/upload_submit", body=body, port=http_port, timeout=120)
        return
    _linux_apply(release, component, transport, host=host, ssh_user=ssh_user,
                 ssh_port=ssh_port, identity=identity, uart_port=uart_port, baud=baud)


def _download(url, destination, max_bytes, timeout):
    request = urllib.request.Request(url, headers={"User-Agent": "vf320-ultraupgrade/1"})
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response, destination.open("wb") as output:
            total = 0
            while True:
                chunk = response.read(min(1024 * 1024, max_bytes + 1 - total))
                if not chunk:
                    break
                total += len(chunk)
                if total > max_bytes:
                    raise ReleaseError(f"download exceeds {max_bytes} bytes: {url}")
                output.write(chunk)
    except ReleaseError:
        raise
    except (OSError, urllib.error.URLError) as exc:
        raise ReleaseError(f"download failed for {url}: {exc}") from exc


def fetch_release(manifest_url, output_dir, *, timeout=30.0, max_artifact_bytes=MAX_ARTIFACT_BYTES):
    parsed = urllib.parse.urlsplit(manifest_url)
    if parsed.scheme not in ("http", "https") or not parsed.netloc:
        raise ReleaseError("manifest URL must use HTTP or HTTPS")
    output_dir = Path(output_dir).resolve()
    if output_dir.exists():
        raise ReleaseError("fetch output directory already exists")
    output_dir.parent.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix=f".{output_dir.name}.part-", dir=output_dir.parent))
    try:
        manifest_path = staging / "release.json"
        _download(manifest_url, manifest_path, MAX_MANIFEST_BYTES, timeout)
        raw = _read_json(manifest_path)
        components = raw.get("components") if isinstance(raw, dict) else None
        if not isinstance(components, list):
            raise ReleaseError("downloaded manifest has no components list")
        base_url = urllib.parse.urljoin(manifest_url, "./")
        for component in components:
            if not isinstance(component, dict):
                raise ReleaseError("downloaded manifest component is not an object")
            relative = _safe_relative(component.get("path"))
            size = component.get("size")
            if not isinstance(size, int) or size < 0 or size > max_artifact_bytes:
                raise ReleaseError("downloaded component has invalid size")
            destination = staging.joinpath(*relative.parts)
            destination.parent.mkdir(parents=True, exist_ok=True)
            encoded_path = urllib.parse.quote(relative.as_posix(), safe="/-._~")
            _download(urllib.parse.urljoin(base_url, encoded_path), destination,
                      min(size, max_artifact_bytes), timeout)
        # Full schema, path, size, hash, HCFOTA, and Prism validation happens before
        # the staging directory becomes visible at its requested final name.
        plan_release(manifest_path)
        os.rename(staging, output_dir)
    except Exception:
        shutil.rmtree(staging, ignore_errors=True)
        raise
    return output_dir / "release.json"


def _parser():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    fetch = sub.add_parser("fetch", help="fetch and atomically validate a hosted release")
    fetch.add_argument("manifest_url")
    fetch.add_argument("--out", required=True, type=Path)
    fetch.add_argument("--timeout", type=float, default=30.0)
    fetch.add_argument("--max-artifact-bytes", type=int, default=MAX_ARTIFACT_BYTES)

    plan = sub.add_parser("plan", help="verify local artifacts and print exact routes")
    plan.add_argument("manifest", type=Path)
    plan.add_argument("--component", action="append", default=[])

    apply = sub.add_parser("apply", help="apply one explicitly selected component")
    apply.add_argument("manifest", type=Path)
    apply.add_argument("--component", required=True)
    apply.add_argument("--transport", choices=("auto", "http", "telnet", "ssh", "uart"), required=True)
    apply.add_argument("--host")
    apply.add_argument("--http-port", type=int, default=80)
    apply.add_argument("--telnet-port", type=int, default=23)
    apply.add_argument("--ssh-user", default="root")
    apply.add_argument("--ssh-port", type=int, default=22)
    apply.add_argument("--identity", type=Path)
    apply.add_argument("--uart-port", default="auto")
    apply.add_argument("--baud", type=int, default=115200)
    apply.add_argument("--allow-bootloader", action="store_true")
    return parser


def main(argv=None):
    args = _parser().parse_args(argv)
    try:
        if args.action == "fetch":
            path = fetch_release(args.manifest_url, args.out, timeout=args.timeout,
                                 max_artifact_bytes=args.max_artifact_bytes)
            print(path)
        elif args.action == "plan":
            plan = plan_release(args.manifest, args.component)
            print(json.dumps(plan, indent=2, sort_keys=True))
        else:
            apply_component(args.manifest, args.component, args.transport, host=args.host,
                            http_port=args.http_port, telnet_port=args.telnet_port,
                            ssh_user=args.ssh_user,
                            ssh_port=args.ssh_port, identity=args.identity,
                            uart_port=args.uart_port, baud=args.baud,
                            allow_bootloader=args.allow_bootloader)
            print(f"applied {args.component}")
    except (ReleaseError, vf320sh.RemoteCommandError,
            vf320sh.RemoteTransferError, OSError) as exc:
        _parser().exit(1, f"ultraupgrade: {exc}\n")


if __name__ == "__main__":
    main()
