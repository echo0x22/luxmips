#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Package an AirPlay staging installation with its matching sources and static link inputs."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile

APP = Path("luxmips/src/luxairplay")
LIB = Path("usr/local/lib/luxairplay")
LANG = Path("usr/share/luxmips/lang/luxairplay")   # the receiver's catalogs (make install)
GO_RECEIVER = "luxairvideo"
TARGETS = {
    "luxairgroup": Path("usr/local/bin/luxairgroup"),
    **{name: LIB / name for name in (
        "luxairplay", "shairport-sync", "luxairannounce", GO_RECEIVER, "luxairvideo-player",
        "luxairmirror", "luxairmirror-render",
    )},
}
# Exact project sources shared with other VF320 programs. The generated font is included
# separately, so rebuilding the binaries need not depend on the host's installed font.
SHARED = {
    "luxmips/src/luxcast": "lxrx.c lxrx.h lxscreen.c lxscreen.h lxui.c lxui.h vplane.h vplane_coef.h mkfont.py",
    "luxmips/src/luxplay": "faad-dependency.sh luxplay.c player_rx.h video_soft.h vplane.h vplane_coef.h",
    "luxmips/src/luxterm": "qrcodegen.c qrcodegen.h",
    "luxmips/src": "luxpadmap.h dma_window.h luxi18n.h",
    "clean_dev/linux_modern/vfrt": "libvfrt.h vfrt.h vfrt_audio.h vfrt_audio_client.h",
    "clean_dev/linux_modern/vfh264": "vfh264.c vfh264.h",
}


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def write_hashes(root, name):
    files = sorted(p for p in root.rglob("*") if p.is_file() and not p.is_symlink()
                   and p != root / name)
    (root / name).write_text("".join(f"{sha(p)}  {p.relative_to(root)}\n" for p in files))


def source_copy(root, dest):
    def copy(path, name=None):
        target = dest / (name or path.relative_to(root))
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)

    for folder, names in SHARED.items():
        for name in names.split():
            copy(root / folder / name)
    # Only source types shipped by the project. Ignore local builds, Python caches and
    # VCS metadata, even if invoked in a checkout previously used for testing.
    for directory, dirs, names in os.walk(root / APP):
        dirs[:] = sorted(d for d in dirs if d not in ("build", "__pycache__", "out")
                         and not d.startswith("."))
        for name in sorted(names):
            path = Path(directory, name)
            source = (path.suffix in {".c", ".h", ".go", ".mod", ".py", ".sh", ".md", ".mk",
                                      ".patch", ".txt", ".tsv", ".json", ".app", ".inc"}
                      or "release-sources" in path.relative_to(root / APP).parts
                      or name in {"LICENSE", "Makefile", "CMakeLists.txt", "Apache-2.0", "GPL-2", "LGPL-2.1"})
            if source and not path.is_symlink():
                copy(path)
    for name in ("LICENSE", "THIRD_PARTY.md", "licenses/OFL-1.1-Inter.txt"):
        p = root / name
        copy(p if p.exists() else root / "oss/linux" / name, name)
    font = root / "luxmips/src/luxcast/lxfont.h"
    if not font.exists():
        font = root / APP / "build/include/lxfont.h"
    copy(font, "luxmips/src/luxcast/lxfont.h")


def check_stage(root, captures):
    """The package accepts a receiver install, never a dump of an installed projector."""
    expected_files = set(TARGETS.values()) | {
        LIB / "NOTICES", LIB / "VIDEO-NOTICES", Path("usr/share/luxmips/apps/airplay.app"),
    }
    links = {Path("usr/local/bin") / name: "../lib/luxairplay/" + name
             for name in ("luxairplay", "luxairannounce")}
    notice_dir = Path("usr/local/share/doc/luxairmirror")
    wanted_notices = {
        "Apache-2.0", "GPL-2", "LGPL-2.1", "LuxMIPS-pairing-changes.txt", "OFL-1.1-Inter.txt",
        "QR-Code-generator.txt", "README.md", "upstream-pin-session.patch",
        "upstream-mirror-audio.patch", "upstream-lifecycle.patch", "UxPlay-GPL-3",
        "UxPlay-README.md", "llhttp-MIT", "PlayFair-LICENSE.md", "libplist-LGPL",
        "libplist-AUTHORS", "libcnary-COPYING", "OpenSSL-copyright", "UxPlay-attribution.txt",
        "FFmpeg-LGPL-2.1",
    }
    supplied = {p.name for p in (root / notice_dir).iterdir() if p.is_file() and not p.is_symlink()}
    if supplied != wanted_notices:
        raise ValueError(f"unexpected notice inventory: {sorted(supplied ^ wanted_notices)}")
    for path in root.rglob("*"):
        rel = path.relative_to(root)
        if path.is_symlink():
            if rel not in links or os.readlink(path) != links[rel]:
                raise ValueError(f"unexpected installation link: {rel}")
        elif (path.is_file() and rel not in expected_files and rel.parent != notice_dir
              and not (rel.parent == LANG and rel.suffix == ".lang")):
            raise ValueError(f"unexpected file in receiver staging tree: {rel}")
        elif not (path.is_dir() or path.is_file()):
            raise ValueError(f"unexpected special file: {rel}")
    for rel in expected_files:
        if not (root / rel).is_file() or (root / rel).is_symlink():
            raise ValueError(f"missing installed file: {rel}")
    for rel in links:
        if not (root / rel).is_symlink():
            raise ValueError(f"missing installation link: {rel}")
    if {p.name for p in captures.iterdir()} != TARGETS.keys() - {GO_RECEIVER}:
        raise ValueError("expected exactly the seven static C/C++ link captures")
    for name, rel in TARGETS.items():
        path = root / rel
        with path.open("rb") as f:
            elf = f.read(20)
        if elf[:6] != b"\x7fELF\x01\x01" or elf[18:20] != b"\x08\x00" or not path.stat().st_mode & stat.S_IXUSR:
            raise ValueError(f"{rel} is not an executable ELF32 little-endian MIPS target")
        if name == GO_RECEIVER:
            settings = subprocess.check_output(["go", "version", "-m", path], text=True)
            data = {item.strip().split("\t", 1)[1] for item in settings.splitlines()
                    if item.strip().startswith("build\t")}
            if not {"CGO_ENABLED=0", "GOOS=linux", "GOARCH=mipsle", "GOMIPS=softfloat"} <= data:
                raise ValueError(f"{name}: expected a pure Go MIPS soft-float executable")
            continue
        bundle = captures / name
        manifest = json.loads((bundle / "manifest.json").read_text())
        if manifest["target"] != name or manifest["sha256"] != sha(path):
            raise ValueError(f"{name}: installation and relink manifest come from different builds")
        if not (bundle / "replay.py").is_file() or not manifest["inputs"]:
            raise ValueError(f"{name}: incomplete replay materials")
        for key, checksum in manifest["inputs"].items():
            inp = bundle / key
            if not inp.resolve().is_relative_to(bundle.resolve()) or sha(inp) != checksum:
                raise ValueError(f"{name}: invalid link input {key}")


def archive(folder, destination):
    subprocess.run(["tar", "--sort=name", "--mtime=@0", "--owner=0", "--group=0",
                    "--numeric-owner", "-I", "xz -T2 -3", "-cf", destination,
                    "-C", folder.parent, folder.name], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stage", required=True, type=Path)
    parser.add_argument("--relink", required=True, type=Path)
    parser.add_argument("--sources", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path, help="new directory for the paired release artifacts")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    stage, captures, sources, output = (p.resolve() for p in
                                        (args.stage, args.relink, args.sources, args.output))
    if output.exists():
        raise ValueError(f"output already exists: {output}")
    output.parent.mkdir(parents=True, exist_ok=True)
    check_stage(stage, captures)
    subprocess.run([sys.executable, root / APP / "release-sources/prepare.py", "verify", sources,
                    "--build-tree", root, "--stage", stage], check=True)
    with tempfile.TemporaryDirectory(prefix=".airplay-release-", dir=output.parent) as tmp:
        work = Path(tmp)
        artifacts = work / "artifacts"
        artifacts.mkdir()
        binary = work / "luxmips-airplay-rootfs"
        shutil.copytree(stage, binary, symlinks=True)
        binary_doc = binary / "usr/local/share/doc/luxairplay"
        binary_doc.mkdir(parents=True)
        shutil.copyfile(root / APP / "RELINK.md", binary_doc / "RELINK.md")
        shutil.copytree(sources / "licenses", binary_doc / "licenses")
        source = work / "luxmips-airplay-source"
        source.mkdir()
        source_copy(root, source / "project")
        shutil.copytree(captures, source / "relink")
        shutil.copytree(sources, source / "upstream")
        shutil.copyfile(root / APP / "RELINK.md", source / "README.md")
        (source / "installed.sha256").write_text("".join(
            f"{sha(stage / rel)}  {rel}\n" for rel in sorted(TARGETS.values())))
        write_hashes(source, "SHA256SUMS")
        for tree in (binary, source):
            archive(tree, artifacts / f"{tree.name}.tar.xz")
        write_hashes(artifacts, "SHA256SUMS")
        artifacts.rename(output)
    print(output)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"AirPlay release: {error}")
