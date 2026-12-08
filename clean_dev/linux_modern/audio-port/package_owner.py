#!/usr/bin/env python3
"""Package only the optional companion binaries; never open or install a device."""
import argparse
import gzip
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
spec = importlib.util.spec_from_file_location(
    "vf320_runtime_pack", HERE.parent / "golden-port/tools/package_runtime.py")
common = importlib.util.module_from_spec(spec)
spec.loader.exec_module(common)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", required=True)
    args = parser.parse_args()
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", args.version):
        raise ValueError("invalid version")
    destination = HERE / "package" / ("companion-owner-" + args.version)
    archive = destination.with_suffix(destination.suffix + ".tar.gz")
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.exists() or archive.exists():
        raise FileExistsError("addon already exists; choose a new version")
    with tempfile.TemporaryDirectory(prefix=".owner-", dir=destination.parent) as temp:
        work = Path(temp)
        payload = work / "payload"
        payload.mkdir()
        entries = []
        for name in ("vf-companiond", "vf-companionctl", "COMPANION_RUNTIME.md"):
            executable = name != "COMPANION_RUNTIME.md"
            source = HERE / "build/owner-mips" / name if executable else HERE / name
            install = "/usr/local/bin/" + name if executable else "/usr/local/share/vf320-audio/" + name
            target = payload / "rootfs" / install.lstrip("/")
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
            target.chmod(0o755 if executable else 0o644)
            entry = {"source": str(source.relative_to(ROOT)), "source_sha256": sha(source),
                     "install_path": install, "bundle_path": str(target.relative_to(payload)),
                     "mode": "0755" if executable else "0644"}
            if executable:
                common.static_mips(target)
                subprocess.run([str(HERE.parent / "toolchains/current/bin/mipsel-linux-strip"),
                                "--strip-unneeded", str(target)], check=True)
                entry["abi"] = common.static_mips(target)
                smoke = subprocess.run(["qemu-mipsel", str(target), "--help"],
                                       capture_output=True, timeout=5)
                if smoke.returncode:
                    raise RuntimeError(f"target help smoke failed: {name}")
                entry["qemu_help_exit"] = 0
            entry.update(sha256=sha(target), bytes=target.stat().st_size)
            entries.append(entry)
        sources = sorted(list((HERE / "src").glob("companion*.c")) +
                         list((HERE / "include").glob("vfcompanion*.h")) +
                         [HERE / "package_owner.py", HERE / "Makefile"])
        manifest = {"schema": 1, "version": args.version, "installation_performed": False,
                    "autoload": False, "private_identity_included": False,
                    "requires_kernel": "7.4.0-rc2-vf320-audio1",
                    "hardware_validated": False, "production_wire_control_enabled": False,
                    "startup_epoch": "unresolved-hardware-epoch",
                    "audio1_r3_manifest_sha256": "2ef68d3165720a7e3f341e6f083fa7bc2882b6b6b1d91232d38d44aa49db84eb",
                    "files": entries,
                    "source_sha256": {str(path.relative_to(ROOT)): sha(path) for path in sources},
                    "notes": ["Optional userspace only; no kernel, DTB, modules, selector or init changes",
                              "No fixture or force-fresh option is installed; C7/C8 remain quarantined",
                              "local-mute reports ALSA Switch readback, never DMA stop or acoustic acceptance"]}
        (payload / "installation.json").write_text(json.dumps(manifest, indent=2) + "\n")
        files = sorted(path for path in payload.rglob("*") if path.is_file())
        (payload / "SHA256SUMS").write_text("".join(f"{sha(path)}  {path.relative_to(payload)}\n" for path in files))
        with (work / "owner.tar.gz").open("wb") as raw:
            with gzip.GzipFile(filename="", fileobj=raw, mode="wb", mtime=0) as compressed:
                with tarfile.open(fileobj=compressed, mode="w") as tar:
                    for path in sorted(payload.rglob("*")):
                        if not path.is_file():
                            continue
                        info = tar.gettarinfo(str(path), arcname=str(path.relative_to(payload)))
                        info.uid = info.gid = info.mtime = 0
                        info.uname = info.gname = ""
                        with path.open("rb") as stream:
                            tar.addfile(info, stream)
        os.link(work / "owner.tar.gz", archive)
        payload.rename(destination)
    print(json.dumps({"directory": str(destination), "archive": str(archive),
                      "sha256": sha(archive), "bytes": archive.stat().st_size,
                      "installed_bytes": sum(row["bytes"] for row in entries)}))


if __name__ == "__main__":
    main()
