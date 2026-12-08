#!/usr/bin/env python3
"""Freeze the drain fix as an optional userspace-only probe artifact. No device I/O."""
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
DEST = HERE / "package/audio-probe-drain1-20261116"
spec = importlib.util.spec_from_file_location(
    "vf320_runtime_pack", HERE.parent / "golden-port/tools/package_runtime.py")
common = importlib.util.module_from_spec(spec)
spec.loader.exec_module(common)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    if DEST.exists():
        raise FileExistsError("completed drain1 artifact already exists; never overwrite")
    source = HERE / "build/probe-drain-mips/vf-audio-probe"
    common.static_mips(source)
    DEST.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".probe-", dir=DEST.parent) as temp:
        work = Path(temp) / "payload"
        work.mkdir()
        binary = work / "vf-audio-probe"
        shutil.copyfile(source, binary)
        binary.chmod(0o755)
        subprocess.run([str(HERE.parent / "toolchains/current/bin/mipsel-linux-strip"),
                        "--strip-unneeded", str(binary)], check=True)
        abi = common.static_mips(binary)
        smoke = subprocess.run(["qemu-mipsel", str(binary), "--selftest"],
                               capture_output=True, text=True, timeout=5, check=True)
        manifest = {
            "schema": 1, "version": "audio-probe-drain1-20261116",
            "kernel_release": "7.4.0-rc2-vf320-audio1", "hardware_validated": False,
            "installation_performed": False, "autoload": False,
            "r3_manifest_sha256": "2ef68d3165720a7e3f341e6f083fa7bc2882b6b6b1d91232d38d44aa49db84eb",
            "replaces_probe_sha256": "5b5fc7cfac47f8feb3b0b629554de9404d937aaa7bb70bc6b3421b3821165890",
            "files": [{"bundle_path": "vf-audio-probe", "install_path": "/usr/local/bin/vf-audio-probe",
                       "sha256": sha(binary), "bytes": binary.stat().st_size, "mode": "0755", "abi": abi}],
            "source_sha256": {str(p.relative_to(ROOT)): sha(p) for p in
                (HERE / "src/audio_probe.c", HERE / "src/audio_hw.c", HERE / "include/vfaudio_hw.h",
                 HERE / "tests/test_audio_probe.c", HERE / "package_probe.py")},
            "validation": {"native_fake_alsa_cases": 7, "asan_ubsan_cases": 7, "mips_qemu_cases": 7,
                           "qemu_selftest": smoke.stdout.strip(),
                           "independent_review": "scratchpad/boot-uart-sound-20261115/drain-independent-review"},
            "notes": ["Userspace drain completion fix only; kernel, DTB, modules, waveform, limiter and250ms duration unchanged",
                      "One DRAIN request, status polling1ms; requires DRAINING witness then SETUP and both pointers12000",
                      "Initial/late XRUN, immediate ambiguous SETUP, short pointers, status errors and deadline remain failure",
                      "Root tests the new binary from /tmp via vf320sh.py before backing up/replacing the installed probe"]}
        (work / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        (work / "SHA256SUMS").write_text("".join(f"{sha(path)}  {path.name}\n" for path in
                                               (work / "manifest.json", binary)))
        work.rename(DEST)
    print(json.dumps({"directory": str(DEST), "binary": str(DEST / "vf-audio-probe"),
                      "binary_sha256": sha(DEST / "vf-audio-probe"),
                      "manifest_sha256": sha(DEST / "manifest.json")}))


if __name__ == "__main__":
    main()
