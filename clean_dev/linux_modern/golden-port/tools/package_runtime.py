#!/usr/bin/env python3
"""Create a private-workspace staging bundle; never install or access a device."""
import argparse
import gzip
import hashlib
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import tarfile
import tempfile

PORT = pathlib.Path(__file__).resolve().parents[1]
REPO = PORT.parents[2]
PROGRAMS = ("vf320-ui", "vf320-net", "vf320-capture", "vf320-edid")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def static_mips(path):
    data = path.read_bytes()
    if data[:7] != b"\x7fELF\x01\x01\x01" or len(data) < 52:
        raise ValueError(f"not a 32-bit little-endian ELF: {path}")
    kind, machine = struct.unpack_from("<HH", data, 16)
    flags = struct.unpack_from("<I", data, 36)[0]
    phoff = struct.unpack_from("<I", data, 28)[0]
    phsize, phcount = struct.unpack_from("<HH", data, 42)
    if kind != 2 or machine != 8 or flags & 0xf0000000 != 0x70000000:
        raise ValueError(f"not a MIPS32r2 executable: {path}")
    if phsize < 32 or phoff + phsize * phcount > len(data):
        raise ValueError("invalid program-header bounds")
    if any(struct.unpack_from("<I", data, phoff + index * phsize)[0] in (2, 3)
           for index in range(phcount)):
        raise ValueError(f"dynamic executable is not allowed: {path}")
    return {"elf": "ELF32 little endian MIPS32r2", "flags": f"0x{flags:08x}", "static": True}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", required=True)
    parser.add_argument("--strip", type=pathlib.Path,
                        default=PORT.parent / "toolchains/current/bin/mipsel-linux-strip")
    parser.add_argument("--qemu", default="qemu-mipsel")
    args = parser.parse_args()
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", args.version):
        raise ValueError("invalid bundle version")
    destination = PORT / "package" / ("golden-runtime-" + args.version)
    archive = destination.with_suffix(destination.suffix + ".tar.gz")
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.exists() or archive.exists():
        raise FileExistsError("bundle already exists; choose a new version")
    with tempfile.TemporaryDirectory(prefix=".runtime-", dir=destination.parent) as temporary:
        work = pathlib.Path(temporary)
        payload = work / "payload"
        payload.mkdir()
        entries = []

        def copy(source, install_path, executable=False):
            target = payload / "rootfs" / install_path.lstrip("/")
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
            target.chmod(0o755 if executable else 0o644)
            entry = {"source": str(source.relative_to(REPO)), "source_sha256": sha(source),
                     "install_path": install_path, "bundle_path": str(target.relative_to(payload))}
            if executable:
                entry["abi"] = static_mips(target)
                subprocess.run([str(args.strip), "--strip-unneeded", str(target)], check=True)
                static_mips(target)
                result = subprocess.run([args.qemu, str(target), "--help"], capture_output=True, timeout=10)
                if result.returncode:
                    raise RuntimeError(f"MIPS help smoke failed: {source.name}")
                entry["qemu_help_exit"] = result.returncode
            entry.update(sha256=sha(target), bytes=target.stat().st_size,
                         mode="0755" if executable else "0644")
            entries.append(entry)
            return target

        for name in PROGRAMS:
            copy(PORT / "build/mips" / name, "/usr/local/bin/" + name, True)
        reference = REPO / "analysis/golden_reverse/porting/hdmi/golden-default-edid.bin"
        edid = copy(reference, "/usr/local/share/vf320-port/reference/golden-default-edid.bin")
        copy(reference.with_suffix(".json"), "/usr/local/share/vf320-port/reference/golden-default-edid.json")
        for name in ("RUNTIME_STAGING.md", "NETWORK.md", "CAPTURE.md", "DDC.md"):
            copy(PORT / name, "/usr/local/share/vf320-port/" + name)
        smoke = subprocess.run([args.qemu, str(payload / "rootfs/usr/local/bin/vf320-edid"), str(edid)],
                               check=True, capture_output=True, text=True, timeout=10)
        manifest = {"schema": 1, "version": args.version,
                    "golden_sha256": "9aff0f31853c6f003dd3b74d50190027a31561e01e22d886f8c0a7d7d9b9c98a",
                    "installation_performed": False, "autoload": False, "private_identity_included": False,
                    "files": entries, "edid_qemu_result": json.loads(smoke.stdout),
                    "notes": ["Userspace only; no active device tree, startup configuration or kernel replacement",
                              "IR modules are already in audio1-r3; DDC module remains a separate disabled candidate",
                              "EDID is a public reference, never a Linux default advertisement",
                              "Physical HDMI, input, display, Wi-Fi and audio acceptance are separate from host tests"]}
        (payload / "installation.json").write_text(json.dumps(manifest, indent=2) + "\n")
        files = sorted(path for path in payload.rglob("*") if path.is_file())
        (payload / "SHA256SUMS").write_text("".join(f"{sha(path)}  {path.relative_to(payload)}\n" for path in files))
        with (work / "runtime.tar.gz").open("wb") as raw:
            with gzip.GzipFile(filename="", mode="wb", fileobj=raw, mtime=0) as compressed:
                with tarfile.open(mode="w", fileobj=compressed) as tar:
                    for path in sorted(payload.rglob("*")):
                        if not path.is_file():
                            continue
                        info = tar.gettarinfo(str(path), arcname=str(path.relative_to(payload)))
                        info.uid = info.gid = info.mtime = 0
                        info.uname = info.gname = ""
                        with path.open("rb") as source:
                            tar.addfile(info, source)
        # Hard-link fails instead of replacing an existing archive.
        os.link(work / "runtime.tar.gz", archive)
        payload.rename(destination)
    print(json.dumps({"directory": str(destination), "archive": str(archive),
                      "archive_sha256": sha(archive), "archive_bytes": archive.stat().st_size,
                      "runtime_files": len(entries), "installed_bytes": sum(row["bytes"] for row in entries)}))


if __name__ == "__main__":
    main()
