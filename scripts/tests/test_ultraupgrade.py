"""ultraupgrade.py: release manifest, HCFOTA, prism and Linux-bundle validation, atomic fetch from
a local HTTP repository, and the HTTP/Telnet apply routes against fake projector servers."""
import hashlib
import gzip
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import importlib.util
import io
import json
from pathlib import Path, PurePosixPath
import re
import struct
import tarfile
import tempfile
import threading
import unittest
from unittest import mock
import zlib


spec = importlib.util.spec_from_file_location(
    "ultraupgrade", Path(__file__).resolve().parents[1] / "ultraupgrade.py")
ultra = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ultra)


def make_hcfota(*, flash_offset=0x7E0000, version=2601010000,
                ignore_version=False, corrupt_crc=False):
    payload = b"firmware-payload"
    data = bytearray(0x440 + len(payload))
    data[5] = 0
    data[6] = int(ignore_version)
    struct.pack_into("<I", data, 8, version)
    struct.pack_into("<I", data, 0x0C, len(data) - 0x40)
    data[0x10:0x20] = b"HC16D3100V10\0\0\0\0"
    struct.pack_into("<I", data, 0x20, len(data) - 0x40)
    struct.pack_into("<I", data, 0x44, 1)
    entry = 0x60
    data[entry:entry + 4] = bytes((0, 0, 0, 1))
    struct.pack_into("<III", data, entry + 4, 0, len(payload),
                     0x800000 if flash_offset == 0x7E0000 else 0x96000)
    data[entry + 0x10] = 0
    struct.pack_into("<I", data, entry + 0x14, flash_offset)
    data[0x440:] = payload
    struct.pack_into("<I", data, 0x40, zlib.crc32(data[0x40:]) & 0xFFFFFFFF)
    struct.pack_into("<I", data, 0, zlib.crc32(data) & 0xFFFFFFFF)
    if corrupt_crc:
        data[-1] ^= 1
    return bytes(data)


def hcfota_recrc(data):
    data = bytearray(data)
    data[0x40:0x44] = b"\0" * 4
    struct.pack_into("<I", data, 0x40, zlib.crc32(data[0x40:]) & 0xFFFFFFFF)
    data[0:4] = b"\0" * 4
    struct.pack_into("<I", data, 0, zlib.crc32(data) & 0xFFFFFFFF)
    return bytes(data)


def make_elf_module(kernel_release):
    shstr = b"\0.shstrtab\0.modinfo\0"
    modinfo = f"vermagic={kernel_release} mod_unload MIPS32_R2\0depends=\0".encode()
    shstr_offset = 52
    modinfo_offset = shstr_offset + len(shstr)
    section_offset = (modinfo_offset + len(modinfo) + 3) & ~3
    header = bytearray(52)
    header[:16] = b"\x7fELF\x01\x01\x01" + b"\0" * 9
    struct.pack_into("<HHIIIIIHHHHHH", header, 16,
                     1, 8, 1, 0, 0, section_offset, 0, 52, 0, 0, 40, 3, 1)
    sections = bytearray(120)
    struct.pack_into("<IIIIIIIIII", sections, 40,
                     1, 3, 0, 0, shstr_offset, len(shstr), 0, 0, 1, 0)
    struct.pack_into("<IIIIIIIIII", sections, 80,
                     11, 1, 0, 0, modinfo_offset, len(modinfo), 0, 0, 1, 0)
    return bytes(header) + shstr + modinfo + b"\0" * (section_offset - modinfo_offset - len(modinfo)) + bytes(sections)


def make_uimage(kernel_release="7.2.9-vf320+", *, load=0x80000000, entry=0x80000008):
    payload = gzip.compress(f"prefix Linux version {kernel_release} (builder) # 1\n suffix".encode())
    name = b"vmlinux-debian-switchroot".ljust(32, b"\0")
    header = bytearray(struct.pack(
        ">7I4B32s", 0x27051956, 0, 0, len(payload), load, entry,
        zlib.crc32(payload) & 0xFFFFFFFF, 5, 5, 2, 1, name))
    struct.pack_into(">I", header, 4, zlib.crc32(header) & 0xFFFFFFFF)
    return bytes(header) + payload


def make_dtb():
    return struct.pack(">10I", 0xD00DFEED, 40, 40, 40, 40, 17, 16, 0, 0, 0)


def make_outer_prism(manifest, data, *, duplicate_manifest=False, extra=None):
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode="w") as archive:
        for name, body in [("manifest", manifest), ("data.tar.gz", data)]:
            info = tarfile.TarInfo(name)
            info.size = len(body)
            archive.addfile(info, io.BytesIO(body))
        if duplicate_manifest:
            info = tarfile.TarInfo("manifest")
            info.size = len(manifest)
            archive.addfile(info, io.BytesIO(manifest))
        for name, body in extra or []:
            info = tarfile.TarInfo(name)
            info.size = len(body)
            archive.addfile(info, io.BytesIO(body))
    return output.getvalue()


def make_prism(package_class, name="pkg", *, kernel_release=None, requires=(), files=None):
    if kernel_release is None and package_class in ("kernel", "driver"):
        kernel_release = "7.2.9-vf320+"
    if files is None:
        if package_class == "kernel":
            files = {"/dtb.bin": make_dtb(),
                     "/vmlinux.uImage": make_uimage(kernel_release)}
        elif package_class == "driver":
            files = {
                f"/lib/modules/{kernel_release}/extra/wifi.ko": make_elf_module(kernel_release),
            }
        else:
            files = {f"/usr/bin/{name}": name.encode()}
    directories = set()
    for path in files:
        parent = PurePosixPath(path).parent
        while parent.as_posix() != "/":
            directories.add(parent.as_posix())
            parent = parent.parent

    data = io.BytesIO()
    with tarfile.open(fileobj=data, mode="w:gz") as archive:
        root = tarfile.TarInfo(".")
        root.type = tarfile.DIRTYPE
        root.mode = 0o755
        archive.addfile(root)
        for path in sorted(directories):
            info = tarfile.TarInfo("." + path)
            info.type = tarfile.DIRTYPE
            info.mode = 0o755
            archive.addfile(info)
        for path, body in sorted(files.items()):
            info = tarfile.TarInfo("." + path)
            info.size = len(body)
            info.mode = 0o644
            archive.addfile(info, io.BytesIO(body))
    data_bytes = data.getvalue()
    entries = [f"D 755 {path}" for path in sorted(directories)]
    entries += [f"F 644 {hashlib.sha256(body).hexdigest()} {path}"
                for path, body in sorted(files.items())]
    fields = [
        f"Name: {name}", "Version: 1", "Arch: mipsel", f"Class: {package_class}",
    ]
    if kernel_release is not None:
        fields.append(f"Kernel-Release: {kernel_release}")
    if requires:
        fields.append("Requires: " + " ".join(requires))
    fields += [
        f"Data-SHA256: {hashlib.sha256(data_bytes).hexdigest()}",
        f"Payload-Bytes: {len(data_bytes)}", f"Files: {len(files)}",
        "Built: 2026-10-10T00:00:00Z",
    ]
    manifest = ("\n".join(fields + entries) + "\n").encode()
    return make_outer_prism(manifest, data_bytes)


def make_bundle(*, malicious=False):
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode="w") as archive:
        entries = {
            "modules/wifi.prism": make_prism("driver", "wifi"),
            "packages/tool.prism": make_prism("tool", "tool"),
            "kernel.prism": make_prism("kernel", "linux-vf320"),
        }
        for name, body in entries.items():
            info = tarfile.TarInfo(name)
            info.size = len(body)
            archive.addfile(info, io.BytesIO(body))
        if malicious:
            info = tarfile.TarInfo("../escape")
            info.size = 1
            archive.addfile(info, io.BytesIO(b"x"))
    return output.getvalue()


def make_bundle_entries(entries):
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode="w") as archive:
        for name, body in entries.items():
            info = tarfile.TarInfo(name)
            info.size = len(body)
            archive.addfile(info, io.BytesIO(body))
    return output.getvalue()


def prism_parts(package):
    with tarfile.open(fileobj=io.BytesIO(package), mode="r:*") as archive:
        return (archive.extractfile("manifest").read(),
                archive.extractfile("data.tar.gz").read())


def write_manifest(root, components, release_id="2026.10.10-test"):
    serialized = []
    for name, kind, relative, body in components:
        path = root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(body)
        serialized.append({
            "name": name, "kind": kind, "path": relative,
            "sha256": hashlib.sha256(body).hexdigest(), "size": len(body),
        })
    manifest = {
        "schema": 1, "release_id": release_id, "channel": "testing",
        "board": "HC16D3100V10", "components": serialized,
    }
    path = root / "release.json"
    path.write_text(json.dumps(manifest))
    return path


class OtaHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.requests.append(("GET", self.path))
        self.send_response(200)
        self.end_headers()
        self.wfile.write(json.dumps(self.server.settings).encode())

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.requests.append(("POST", self.path, body))
        self.send_response(200)
        self.end_headers()
        self.wfile.write(b'{"status":0}')

    def log_message(self, *_args):
        pass


class RepositoryHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        body = self.server.files.get(self.path)
        self.send_response(200 if body is not None else 404)
        self.end_headers()
        if body is not None:
            self.wfile.write(body)

    def log_message(self, *_args):
        pass


class UltraUpgradeTests(unittest.TestCase):
    def test_kernel_uimage_accepts_aligned_entries_within_decompressed_image(self):
        for entry in (0x80000000, 0x80000010):
            with self.subTest(entry=hex(entry)):
                ultra._validate_kernel_uimage(make_uimage(entry=entry),
                                               "7.2.9-vf320+", "kernel")

    def test_kernel_uimage_rejects_entries_outside_image_or_unaligned(self):
        for entry in (0x7FFFFFFC, 0x80000100, 0x80000009):
            with self.subTest(entry=hex(entry)):
                with self.assertRaisesRegex(ultra.ReleaseError, "entry"):
                    ultra._validate_kernel_uimage(make_uimage(entry=entry),
                                                   "7.2.9-vf320+", "kernel")

    def test_kernel_uimage_rejects_entry_without_full_instruction_span(self):
        image = make_uimage()
        raw_size = len(gzip.decompress(image[64:]))
        entry = 0x80000000 + ((raw_size - 1) & ~3)
        self.assertLess(0x80000000 + raw_size - entry, 4)
        with self.assertRaisesRegex(ultra.ReleaseError, "entry"):
            ultra._validate_kernel_uimage(make_uimage(entry=entry),
                                           "7.2.9-vf320+", "kernel")

    def test_prism_validation_rejects_duplicate_outer_members_and_bad_inner_hash(self):
        package = make_prism("tool", "tool")
        manifest, data = prism_parts(package)
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "bad.prism"
            path.write_bytes(make_outer_prism(manifest, data, duplicate_manifest=True))
            with self.assertRaisesRegex(ultra.ReleaseError, "unsafe|duplicate|exactly one"):
                ultra.validate_prism_package(path)

            bad_manifest = manifest.replace(
                hashlib.sha256(b"tool").hexdigest().encode(), b"0" * 64)
            path.write_bytes(make_outer_prism(bad_manifest, data))
            with self.assertRaisesRegex(ultra.ReleaseError, "file hash"):
                ultra.validate_prism_package(path)

    def test_prism_validation_rejects_unsafe_or_unlisted_inner_members(self):
        package = make_prism("tool", "tool")
        manifest, _data = prism_parts(package)
        inner = io.BytesIO()
        with tarfile.open(fileobj=inner, mode="w:gz") as archive:
            info = tarfile.TarInfo("../escape")
            info.size = 1
            archive.addfile(info, io.BytesIO(b"x"))
        inner_bytes = inner.getvalue()
        manifest = re.sub(
            rb"Data-SHA256: [0-9a-f]{64}",
            b"Data-SHA256: " + hashlib.sha256(inner_bytes).hexdigest().encode(), manifest)
        manifest = re.sub(rb"Payload-Bytes: [0-9]+",
                          f"Payload-Bytes: {len(inner_bytes)}".encode(), manifest)
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "unsafe.prism"
            path.write_bytes(make_outer_prism(manifest, inner_bytes))
            with self.assertRaisesRegex(ultra.ReleaseError, "unsafe"):
                ultra.validate_prism_package(path)

    def test_linux_bundle_binds_driver_path_and_vermagic_to_kernel_release(self):
        bad_driver = make_prism("driver", "wifi", kernel_release="7.2.8-old")
        bundle = make_bundle_entries({
            "modules/wifi.prism": bad_driver,
            "kernel.prism": make_prism("kernel", "linux"),
        })
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "mismatch.tar"
            path.write_bytes(bundle)
            with self.assertRaisesRegex(ultra.ReleaseError, "Kernel-Release"):
                ultra.validate_linux_bundle(path)

            release = "7.2.9-vf320+"
            wrong_vermagic = make_prism(
                "driver", "wifi", kernel_release=release,
                files={f"/lib/modules/{release}/extra/wifi.ko": make_elf_module("7.2.8-old")})
            path.write_bytes(make_bundle_entries({
                "modules/wifi.prism": wrong_vermagic,
                "kernel.prism": make_prism("kernel", "linux"),
            }))
            with self.assertRaisesRegex(ultra.ReleaseError, "vermagic"):
                ultra.validate_linux_bundle(path)

    def test_linux_bundle_rejects_foreign_module_elf_and_invalid_boot_pair(self):
        release = "7.2.9-vf320+"
        foreign = bytearray(make_elf_module(release))
        foreign[4] = 2  # ELF64 is not the VF320's ELF32 module ABI.
        cases = {
            "foreign module": {
                "modules/wifi.prism": make_prism(
                    "driver", "wifi", kernel_release=release,
                    files={f"/lib/modules/{release}/extra/wifi.ko": bytes(foreign)}),
                "kernel.prism": make_prism("kernel", "linux"),
            },
            "bad uImage": {
                "modules/wifi.prism": make_prism("driver", "wifi"),
                "kernel.prism": make_prism(
                    "kernel", "linux", files={"/dtb.bin": make_dtb(),
                                                "/vmlinux.uImage": b"not-uimage"}),
            },
            "wrong kernel release": {
                "modules/wifi.prism": make_prism("driver", "wifi"),
                "kernel.prism": make_prism(
                    "kernel", "linux", files={"/dtb.bin": make_dtb(),
                                                "/vmlinux.uImage": make_uimage("7.2.8-old")}),
            },
            "bad DTB": {
                "modules/wifi.prism": make_prism("driver", "wifi"),
                "kernel.prism": make_prism(
                    "kernel", "linux", files={"/dtb.bin": b"not-dtb",
                                                "/vmlinux.uImage": make_uimage()}),
            },
        }
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "bad.tar"
            for name, entries in cases.items():
                with self.subTest(name=name):
                    path.write_bytes(make_bundle_entries(entries))
                    with self.assertRaises(ultra.ReleaseError):
                        ultra.validate_linux_bundle(path)

    def test_linux_bundle_toposorts_bundled_dependencies_and_rejects_cycles(self):
        entries = {
            "modules/wifi.prism": make_prism("driver", "wifi"),
            "packages/a-app.prism": make_prism("tool", "app", requires=("base",)),
            "packages/z-base.prism": make_prism("core", "base"),
            "kernel.prism": make_prism("kernel", "linux"),
        }
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "deps.tar"
            path.write_bytes(make_bundle_entries(entries))
            details = ultra.validate_linux_bundle(path)
            self.assertEqual(details["packages"],
                             ["packages/z-base.prism", "packages/a-app.prism"])

            entries["packages/z-base.prism"] = make_prism(
                "core", "base", requires=("app",))
            path.write_bytes(make_bundle_entries(entries))
            with self.assertRaisesRegex(ultra.ReleaseError, "cycle"):
                ultra.validate_linux_bundle(path)

    def test_crc_valid_unsafe_hcfota_fields_fail_plan_and_apply_before_http(self):
        cases = {
            "erase-nor-chip": (0x30, 1, "whole-chip erase"),
            "erase-nand-chip": (0x31, 1, "whole-chip erase"),
            "ignore-version-check": (0x06, 1, "version check"),
            "ignore-version-update": (0x07, 1, "version update"),
            "enabled-remap": (0x60 + 0x10, 4, "non-NORMAL"),
            "enabled-nand": (0x60 + 0x02, 1, "SPI NOR"),
        }
        for name, (offset, value, error) in cases.items():
            with self.subTest(name=name), tempfile.TemporaryDirectory() as td:
                root = Path(td)
                image = bytearray(make_hcfota())
                image[offset] = value
                image = hcfota_recrc(image)
                manifest = write_manifest(root, [
                    ("factory", "hcfota", "factory.bin", image),
                ])
                with self.assertRaisesRegex(ultra.ReleaseError, error):
                    ultra.plan_release(manifest)
                with mock.patch.object(ultra.vf320sh, "http_request") as request:
                    with self.assertRaisesRegex(ultra.ReleaseError, error):
                        ultra.apply_component(manifest, "factory", "http", host="projector")
                request.assert_not_called()
                with mock.patch.object(ultra.vf320sh, "TelnetTransport") as constructor:
                    with self.assertRaisesRegex(ultra.ReleaseError, error):
                        ultra.apply_component(manifest, "factory", "telnet", host="projector")
                constructor.assert_not_called()

    def test_fetch_downloads_same_directory_release_atomically(self):
        package = make_prism("tool")
        release = {
            "schema": 1, "release_id": "rolling-1", "channel": "testing",
            "board": "HC16D3100V10", "components": [{
                "name": "tool", "kind": "prism-package", "path": "packages/tool.prism",
                "sha256": hashlib.sha256(package).hexdigest(), "size": len(package),
            }],
        }
        server = ThreadingHTTPServer(("127.0.0.1", 0), RepositoryHandler)
        server.files = {
            "/releases/testing/release.json": json.dumps(release).encode(),
            "/releases/testing/packages/tool.prism": package,
        }
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with tempfile.TemporaryDirectory() as td:
                out = Path(td) / "rolling-1"
                url = f"http://127.0.0.1:{server.server_port}/releases/testing/release.json"
                result = ultra.fetch_release(url, out)
                self.assertEqual(result, out / "release.json")
                self.assertEqual((out / "packages/tool.prism").read_bytes(), package)
                self.assertEqual(ultra.plan_release(result)[0]["name"], "tool")
        finally:
            server.shutdown()
            server.server_close()
            thread.join()

    def test_fetch_hash_failure_leaves_no_complete_directory(self):
        package = make_prism("tool")
        release = {
            "schema": 1, "release_id": "rolling-bad", "channel": "testing",
            "board": "HC16D3100V10", "components": [{
                "name": "tool", "kind": "prism-package", "path": "tool.prism",
                "sha256": "0" * 64, "size": len(package),
            }],
        }
        server = ThreadingHTTPServer(("127.0.0.1", 0), RepositoryHandler)
        server.files = {
            "/release.json": json.dumps(release).encode(),
            "/tool.prism": package,
        }
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with tempfile.TemporaryDirectory() as td:
                out = Path(td) / "rolling-bad"
                url = f"http://127.0.0.1:{server.server_port}/release.json"
                with self.assertRaisesRegex(ultra.ReleaseError, "sha256"):
                    ultra.fetch_release(url, out)
                self.assertFalse(out.exists())
                self.assertEqual(list(Path(td).iterdir()), [])
        finally:
            server.shutdown()
            server.server_close()
            thread.join()

    def test_plan_verifies_artifacts_and_routes(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = write_manifest(root, [
                ("factory", "hcfota", "artifacts/factory.bin", make_hcfota()),
                ("linux", "linux-prism-bundle", "artifacts/linux.tar", make_bundle()),
                ("tool", "prism-package", "artifacts/tool.prism", make_prism("tool")),
            ])
            plan = ultra.plan_release(manifest)
        self.assertEqual([item["name"] for item in plan], ["factory", "linux", "tool"])
        self.assertEqual(plan[0]["route"], "hcrtos:http-or-telnet")
        self.assertEqual(plan[1]["route"], "linux:ssh-or-uart")

    def test_manifest_rejects_hash_mismatch_and_unsafe_path(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = write_manifest(root, [
                ("tool", "prism-package", "tool.prism", make_prism("tool")),
            ])
            changed = bytearray((root / "tool.prism").read_bytes())
            changed[-1] ^= 1
            (root / "tool.prism").write_bytes(changed)
            with self.assertRaisesRegex(ultra.ReleaseError, "sha256"):
                ultra.plan_release(manifest)
            data = json.loads(manifest.read_text())
            data["components"][0]["path"] = "../tool.prism"
            manifest.write_text(json.dumps(data))
            with self.assertRaisesRegex(ultra.ReleaseError, "path"):
                ultra.plan_release(manifest)

    def test_hcfota_rejects_crc_and_entry_outside_payload(self):
        with tempfile.TemporaryDirectory() as td:
            bad_crc = Path(td) / "bad.bin"
            bad_crc.write_bytes(make_hcfota(corrupt_crc=True))
            with self.assertRaisesRegex(ultra.ReleaseError, "CRC"):
                ultra.validate_hcfota(bad_crc)
            bad_bounds = bytearray(make_hcfota())
            struct.pack_into("<I", bad_bounds, 0x64, 0x10000000)
            bad_bounds[0x40:0x44] = b"\0" * 4
            struct.pack_into("<I", bad_bounds, 0x40,
                             zlib.crc32(bad_bounds[0x40:]) & 0xFFFFFFFF)
            bad_bounds[0:4] = b"\0" * 4
            struct.pack_into("<I", bad_bounds, 0, zlib.crc32(bad_bounds) & 0xFFFFFFFF)
            bad_file = Path(td) / "bounds.bin"
            bad_file.write_bytes(bad_bounds)
            with self.assertRaisesRegex(ultra.ReleaseError, "payload"):
                ultra.validate_hcfota(bad_file)

    def test_linux_bundle_rejects_escape_and_wrong_module_class(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            escaped = root / "escaped.tar"
            escaped.write_bytes(make_bundle(malicious=True))
            with self.assertRaisesRegex(ultra.ReleaseError, "unsafe"):
                ultra.validate_linux_bundle(escaped)

            wrong = io.BytesIO()
            with tarfile.open(fileobj=wrong, mode="w") as archive:
                for name, body in {
                    "modules/wifi.prism": make_prism("tool", "wifi"),
                    "kernel.prism": make_prism("kernel", "linux"),
                }.items():
                    info = tarfile.TarInfo(name)
                    info.size = len(body)
                    archive.addfile(info, io.BytesIO(body))
            wrong_file = root / "wrong.tar"
            wrong_file.write_bytes(wrong.getvalue())
            with self.assertRaisesRegex(ultra.ReleaseError, "driver"):
                ultra.validate_linux_bundle(wrong_file)

    def test_linux_bundle_requires_paired_kernel_and_dtb_payload(self):
        bundle = io.BytesIO()
        with tarfile.open(fileobj=bundle, mode="w") as archive:
            for name, body in {
                "modules/wifi.prism": make_prism("driver"),
                "kernel.prism": make_prism(
                    "kernel", "linux", files={"/vmlinux.uImage": make_uimage()}),
            }.items():
                info = tarfile.TarInfo(name)
                info.size = len(body)
                archive.addfile(info, io.BytesIO(body))
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "linux.tar"
            path.write_bytes(bundle.getvalue())
            with self.assertRaisesRegex(ultra.ReleaseError, "paired"):
                ultra.validate_linux_bundle(path)

    def test_http_apply_validates_device_then_uploads_once(self):
        server = ThreadingHTTPServer(("127.0.0.1", 0), OtaHandler)
        server.settings = {"product": "HC16D3100V10", "version": 2506161647}
        server.requests = []
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                ota = make_hcfota()
                manifest = write_manifest(root, [("factory", "hcfota", "f.bin", ota)])
                ultra.apply_component(manifest, "factory", "http",
                                      host="127.0.0.1", http_port=server.server_port)
            self.assertEqual(server.requests,
                             [("GET", "/setting_get"), ("POST", "/upload_submit", ota)])
        finally:
            server.shutdown()
            server.server_close()
            thread.join()

    def test_http_apply_requires_bootloader_flag_before_device_contact(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = write_manifest(root, [
                ("factory", "hcfota", "boot.bin", make_hcfota(flash_offset=0)),
            ])
            with mock.patch.object(ultra.vf320sh, "http_request") as request:
                with self.assertRaisesRegex(ultra.ReleaseError, "allow-bootloader"):
                    ultra.apply_component(manifest, "factory", "http", host="projector")
            request.assert_not_called()

    def test_auto_http_available_uploads_once_without_telnet(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ota = make_hcfota()
            manifest = write_manifest(root, [("factory", "hcfota", "f.bin", ota)])
            settings = json.dumps({"product": "HC16D3100V10",
                                   "version": 2506161647}).encode()
            with mock.patch.object(ultra.vf320sh, "http_request",
                                   side_effect=[settings, b"ok"]) as req, \
                 mock.patch.object(ultra.vf320sh, "TelnetTransport") as telnet:
                ultra.apply_component(manifest, "factory", "auto", host="projector")
            self.assertEqual(req.call_count, 2)
            self.assertEqual(req.call_args_list[0].args[1], "/setting_get")
            self.assertEqual(req.call_args_list[1].args[1], "/upload_submit")
            self.assertEqual(req.call_args_list[1].kwargs["body"], ota)
            telnet.assert_not_called()

    def test_auto_http_unavailable_falls_back_to_verified_telnet(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ota = make_hcfota()
            manifest = write_manifest(root, [("factory", "hcfota", "f.bin", ota)])
            transport = mock.MagicMock()
            with mock.patch.object(ultra.vf320sh, "http_request",
                                   side_effect=ConnectionRefusedError()) as http, \
                 mock.patch.object(ultra.vf320sh, "TelnetTransport",
                                   return_value=transport), \
                 mock.patch.object(ultra.vf320sh, "agent_exec",
                                   return_value=b"HCRTOS HC16D3100V10 build\r\nvf320> "), \
                 mock.patch.object(ultra.vf320sh, "hcrtos_checked_ota") as ota_call:
                ultra.apply_component(manifest, "factory", "auto", host="projector")
            http.assert_called_once()
            ota_call.assert_called_once_with(transport, manifest.parent / "f.bin")

    def test_auto_invalid_http_settings_never_falls_back(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = write_manifest(root, [(
                "factory", "hcfota", "f.bin", make_hcfota())])
            with mock.patch.object(ultra.vf320sh, "http_request",
                                   return_value=b'{"product":"UNKNOWN","version":1}') as http, \
                 mock.patch.object(ultra.vf320sh, "TelnetTransport") as telnet:
                with self.assertRaisesRegex(ultra.ReleaseError, "product"):
                    ultra.apply_component(manifest, "factory", "auto", host="projector")
            http.assert_called_once()
            telnet.assert_not_called()

    def test_auto_http_upload_failure_never_retries_with_telnet(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = write_manifest(root, [(
                "factory", "hcfota", "f.bin", make_hcfota())])
            settings = b'{"product":"HC16D3100V10","version":2506161647}'
            with mock.patch.object(ultra.vf320sh, "http_request",
                                   side_effect=[settings, TimeoutError("post timed out")]) as http, \
                 mock.patch.object(ultra.vf320sh, "TelnetTransport") as telnet:
                with self.assertRaises(TimeoutError):
                    ultra.apply_component(manifest, "factory", "auto", host="projector")
            self.assertEqual(http.call_count, 2)
            telnet.assert_not_called()

    def test_telnet_apply_checks_hcrtos_board_then_runs_one_checked_ota(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ota = make_hcfota()
            manifest = write_manifest(root, [("factory", "hcfota", "f.bin", ota)])
            events = []

            class FakeTransport:
                name = "telnet"

                def __init__(self, host, port):
                    events.append(("construct", host, port))

                def connect(self):
                    events.append(("connect",))

                def close(self):
                    events.append(("close",))

            def uname(_transport, command, **_kwargs):
                events.append(("command", command))
                return b"HCRTOS HC16D3100V10 build 20261010\r\nvf320> "

            def checked_ota(_transport, path, **_kwargs):
                events.append(("ota", Path(path).read_bytes()))

            with mock.patch.object(ultra.vf320sh, "TelnetTransport", FakeTransport), \
                 mock.patch.object(ultra.vf320sh, "agent_exec", side_effect=uname), \
                 mock.patch.object(ultra.vf320sh, "hcrtos_checked_ota", side_effect=checked_ota):
                ultra.apply_component(manifest, "factory", "telnet",
                                      host="projector", telnet_port=2323)

        self.assertEqual(events, [
            ("construct", "projector", 2323), ("connect",), ("command", "uname"),
            ("ota", ota), ("close",),
        ])

    def test_telnet_apply_rejects_wrong_board_without_starting_ota(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = write_manifest(root, [
                ("factory", "hcfota", "f.bin", make_hcfota()),
            ])

            class FakeTransport:
                name = "telnet"

                def __init__(self, _host, _port):
                    self.closed = False

                def connect(self):
                    pass

                def close(self):
                    self.closed = True

            transport = FakeTransport("projector", 23)
            with mock.patch.object(ultra.vf320sh, "TelnetTransport", return_value=transport), \
                 mock.patch.object(ultra.vf320sh, "agent_exec",
                                   return_value=b"HCRTOS OTHERBOARD\r\nvf320> "), \
                 mock.patch.object(ultra.vf320sh, "hcrtos_checked_ota") as ota:
                with self.assertRaisesRegex(ultra.ReleaseError, "HC16D3100V10"):
                    ultra.apply_component(manifest, "factory", "telnet", host="projector")
            ota.assert_not_called()
            self.assertTrue(transport.closed)

    def test_telnet_bootloader_gate_precedes_device_contact(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = write_manifest(root, [
                ("factory", "hcfota", "boot.bin", make_hcfota(flash_offset=0)),
            ])
            with mock.patch.object(ultra.vf320sh, "TelnetTransport") as constructor:
                with self.assertRaisesRegex(ultra.ReleaseError, "allow-bootloader"):
                    ultra.apply_component(manifest, "factory", "telnet", host="projector")
            constructor.assert_not_called()

    def test_linux_apply_checks_uname_before_transfer_and_installs_in_order(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = write_manifest(root, [
                ("linux", "linux-prism-bundle", "linux.tar", make_bundle()),
            ], release_id="release-1")
            events = []

            def command(_host, value, **_kwargs):
                events.append(("command", value))
                if value == "uname -s":
                    return ultra.vf320sh.CheckedResult(b"Linux\n", 0)
                return ultra.vf320sh.CheckedResult(b"", 0)

            def transfer(_host, _local, remote, **_kwargs):
                events.append(("transfer", remote))

            with mock.patch.object(ultra.vf320sh, "ssh_checked_command", side_effect=command), \
                 mock.patch.object(ultra.vf320sh, "ssh_verified_put_file", side_effect=transfer):
                ultra.apply_component(manifest, "linux", "ssh", host="projector")

        self.assertEqual(events[0], ("command", "uname -s"))
        self.assertEqual(events[2][0], "transfer")
        install = "\n".join(value for kind, value in events if kind == "command")
        self.assertLess(install.index("packages/tool.prism"), install.index("modules/wifi.prism"))
        self.assertLess(install.index("modules/wifi.prism"), install.index("kernel-install"))
        self.assertIn("/var/lib/prism/ultraupgrade/release-1", install)
        self.assertNotIn("/tmp/", install)

    def test_uart_apply_uses_vf320_transport_and_checks_linux_before_transfer(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = write_manifest(root, [
                ("tool", "prism-package", "tool.prism", make_prism("userland")),
            ])
            events = []

            class FakeTransport:
                def __init__(self, port, baud):
                    events.append(("construct", port, baud))

                def connect(self):
                    events.append(("connect",))

                def close(self):
                    events.append(("close",))

            def command(_transport, value, **_kwargs):
                events.append(("command", value))
                output = b"Linux\n" if value == "uname -s" else b""
                return ultra.vf320sh.CheckedResult(output, 0)

            def transfer(_transport, _local, remote, **_kwargs):
                events.append(("transfer", remote))

            with mock.patch.object(ultra.vf320sh, "UartTransport", FakeTransport), \
                 mock.patch.object(ultra.vf320sh, "agent_checked_command", side_effect=command), \
                 mock.patch.object(ultra.vf320sh, "agent_verified_put_file", side_effect=transfer):
                ultra.apply_component(manifest, "tool", "uart",
                                      uart_port="/dev/fake-uart", baud=115200)

        uname_index = events.index(("command", "uname -s"))
        transfer_index = next(i for i, event in enumerate(events) if event[0] == "transfer")
        self.assertLess(uname_index, transfer_index)
        self.assertEqual(events[-1], ("close",))


if __name__ == "__main__":
    unittest.main()
