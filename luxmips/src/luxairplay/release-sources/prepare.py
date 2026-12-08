#!/usr/bin/env python3
"""Materialize or verify the pinned source closure for the eight AirPlay executables."""
import argparse
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
LOCK = HERE / "manifest.json"
if not LOCK.is_file():
    LOCK = HERE.parent / "MANIFEST.json"


def digest(path):
    with path.open("rb") as data:
        return hashlib.file_digest(data, "sha256").hexdigest()


def archive_content_hash(path):
    """GNU ar including order, index and all member data, with header timestamps cleared."""
    h = hashlib.sha256()
    with path.open("rb") as f:
        magic = f.read(8)
        if magic != b"!<arch>\n":
            raise ValueError(f"expected a regular ar archive: {path}")
        h.update(magic)
        while header := f.read(60):
            if len(header) != 60 or header[58:] != b"`\n":
                raise ValueError(f"invalid ar member: {path}")
            size = int(header[48:58])
            h.update(header[:16] + b" " * 12 + header[28:])
            data = f.read(size + size % 2)
            if len(data) != size + size % 2:
                raise ValueError(f"truncated ar member: {path}")
            h.update(data)
    return h.hexdigest()


def output(*args, data=None):
    return subprocess.run(args, input=data, stdout=subprocess.PIPE, check=True).stdout


def deb_member(deb, kind, name):
    member, = [n for n in output("ar", "t", deb).decode().splitlines() if n.startswith(kind + ".tar.")]
    return output("bsdtar", "-xOf", "-", "./" + name, data=output("ar", "p", deb, member))


def archive_git(repo, rev, prefix, destination):
    with tempfile.TemporaryFile() as raw:
        subprocess.run(["git", "-C", repo, "-c", "tar.umask=0002", "archive", "--format=tar",
                        "--prefix=" + prefix + "/", rev], stdout=raw, check=True)
        raw.seek(0)
        with destination.open("wb") as f, gzip.GzipFile(filename="", mode="wb", compresslevel=9, fileobj=f, mtime=0) as gz:
            shutil.copyfileobj(raw, gz)


def materialize(entry, target, args, root):
    name = Path(entry["path"]).name
    for cache in args.cache:
        for path in (cache / entry["path"], cache / name):
            if path.is_file() and digest(path) == entry["sha256"]:
                shutil.copyfile(path, target)
                return
    for key, base in (("project", args.project), ("workspace", args.workspace), ("system", Path("/"))):
        if key in entry:
            src = base / entry[key]
            if src.is_file() and digest(src) == entry["sha256"]:
                shutil.copyfile(src, target)
                return
    if "recipe" in entry and (HERE / entry["recipe"]).is_file():
        shutil.copyfile(HERE / entry["recipe"], target)
        return
    if "archive" in entry:
        archive = root / entry["archive"]
        if entry["archive"].endswith(".deb"):
            target.write_bytes(deb_member(archive, "data", entry["member"]))
        else:
            # Extract one regular file by exact archive path, never unpack a tree here.
            with tarfile.open(archive, mode="r|*") as tar:
                member = next((m for m in tar if m.name == entry["member"]), None)
                if member is None or not member.isfile():
                    raise ValueError(f"not a regular source member: {entry['member']}")
                with tar.extractfile(member) as source, target.open("wb") as dest:
                    shutil.copyfileobj(source, dest)
        return
    if "git" in entry:
        repo = args.workspace / entry["git"]
        if (repo / ".git").exists():
            archive_git(repo, entry["commit"], entry["prefix"], target)
            return
        if args.fetch:
            with tempfile.TemporaryDirectory() as tmp:
                subprocess.run(["git", "init", "-q", tmp], check=True)
                subprocess.run(["git", "-C", tmp, "fetch", "-q", "--depth=1", entry["repository"], entry["commit"]], check=True)
                archive_git(tmp, entry["commit"], entry["prefix"], target)
            return
    if args.fetch and "url" in entry:
        subprocess.run(["curl", "-fLsS", "--retry", "2", "--connect-timeout", "20",
                        "--output", target, entry["url"]], check=True)
        return
    raise ValueError(f"missing pinned input {entry['path']}; supply a source cache or --fetch")


def inventory(root):
    paths = set()
    for path in root.rglob("*"):
        if path.is_symlink() or not (path.is_file() or path.is_dir()):
            raise ValueError(f"unexpected non-regular entry: {path}")
        if path.is_file():
            paths.add(path.relative_to(root).as_posix())
    return paths


def source_descriptor(path):
    text = path.read_text()
    block = re.search(r"^Checksums-Sha256:\n((?: [^\n]+\n)+)", text, re.M)
    if not block:
        raise ValueError(f"missing source checksums: {path}")
    for line in block[1].splitlines():
        sha, size, name = line.split()
        if Path(name).name != name:
            raise ValueError(f"invalid source member: {name}")
        target = path.with_name(name)
        if target.stat().st_size != int(size) or digest(target) != sha:
            raise ValueError(f"source descriptor mismatch: {target}")


def verify(root, manifest, stage, build_tree=None):
    records = manifest["files"]
    expected = {r["path"] for r in records} | {"MANIFEST.json", "SHA256SUMS"}
    found = inventory(root)
    if expected != found:
        raise ValueError(f"inventory differs: missing={sorted(expected-found)}, extra={sorted(found-expected)}")
    if (root / "MANIFEST.json").read_bytes() != LOCK.read_bytes():
        raise ValueError("packaged manifest differs from the release lock")
    for r in records:
        p = root / r["path"]
        if p.stat().st_size != r["bytes"] or digest(p) != r["sha256"]:
            raise ValueError(f"SHA-256 or size mismatch: {p}")
        if bool(p.stat().st_mode & 0o111) != bool(r.get("executable")):
            raise ValueError(f"executable permission differs: {p}")
        if p.suffix == ".dsc":
            source_descriptor(p)
        if "commit" in r:
            with gzip.open(p) as raw:
                rev = output("git", "get-tar-commit-id", data=raw.read(1024)).decode().strip()
            if rev != r["commit"]:
                raise ValueError(f"git archive commit mismatch: {p}")
    if (root / "SHA256SUMS").read_text() != checksums(records, root):
        raise ValueError("checksum list differs from the release lock")
    for d in manifest["debian_binaries"]:
        p = root / d["deb"]
        control = deb_member(p, "control", "control").decode()
        fields = dict(re.findall(r"^(Package|Version|Architecture|Source): (.+)$", control, re.M))
        if fields != d["fields"]:
            raise ValueError(f"Debian control mismatch: {p}")
        descriptor = (root / d["source"]).read_text()
        source = re.fullmatch(r"([^ ]+)(?: \(([^)]+)\))?", fields.get("Source", fields["Package"]))
        if not source:
            raise ValueError(f"unexpected Debian source field: {p}")
        for key, value in (("Source", source[1]), ("Version", source[2] or fields["Version"])):
            if f"{key}: {value}" not in descriptor.splitlines():
                raise ValueError(f"Debian {key} differs between binary and source: {p}")
        for name, sha in d["libraries"].items():
            if hashlib.sha256(deb_member(p, "data", "usr/lib/mipsel-linux-gnu/" + name)).hexdigest() != sha:
                raise ValueError(f"Debian static archive mismatch: {name}")
    if build_tree:
        for entry in records:
            if "project" in entry and digest(build_tree / entry["project"]) != entry["sha256"]:
                raise ValueError(f"build input differs: {entry['project']}")
        for path, expected in manifest["built_archives"].items():
            if archive_content_hash(build_tree / path) != expected["ar_without_timestamps"]:
                raise ValueError(f"built archive differs: {path}")
    if stage:
        for name, item in manifest["executables"].items():
            if digest(stage / item["path"]) != item["sha256"]:
                raise ValueError(f"target executable differs: {name}")
    print(f"Verified {len(records)} source inputs, {len(manifest['debian_binaries'])} Debian binary/source mappings"
          + (f", {len(manifest['built_archives'])} built archives and reference tree inputs" if build_tree else "")
          + (f", {len(manifest['executables'])} target ELF hashes" if stage else ""))


def checksums(records, root):
    hashes = {e["path"]: e["sha256"] for e in records}
    hashes["MANIFEST.json"] = digest(root / "MANIFEST.json")
    return "".join(f"{sha}  {name}\n" for name, sha in sorted(hashes.items()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    build = sub.add_parser("prepare")
    build.add_argument("--workspace", type=Path, default=HERE.parents[3] if HERE.name == "release-sources" and len(HERE.parents) > 3 else Path.cwd())
    build.add_argument("--project", type=Path, help="the audited public build tree, or an identical public export")
    build.add_argument("--cache", action="append", type=Path, default=[])
    build.add_argument("--fetch", action="store_true", help="allow retrieval of locked public inputs")
    for cmd in (build, sub.add_parser("verify")):
        cmd.add_argument("directory", type=Path)
        cmd.add_argument("--build-tree", type=Path, help="also compare the reference public source, generated configs and built libraries")
        cmd.add_argument("--stage", type=Path, help="also compare the eight staged target programs")
    args = parser.parse_args()
    manifest = json.loads(LOCK.read_text())
    root = args.directory.absolute()
    if root.is_symlink():
        raise ValueError("output directory is a symlink")
    if args.command == "prepare":
        args.project = args.project or args.workspace
        if root.exists():
            verify(root, manifest, args.stage, args.build_tree)
            return
        root.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=root.parent, prefix=".release-sources-") as tmp:
            tree = Path(tmp) / "tree"
            # Archive-backed notices follow their source archives.
            for entry in sorted(manifest["files"], key=lambda r: "archive" in r):
                target = tree / entry["path"]
                target.parent.mkdir(parents=True, exist_ok=True)
                materialize(entry, target, args, tree)
                if digest(target) != entry["sha256"]:
                    raise ValueError(f"source mismatch: {entry['path']}")
                target.chmod(0o755 if entry.get("executable") else 0o644)
            shutil.copyfile(LOCK, tree / "MANIFEST.json")
            (tree / "SHA256SUMS").write_text(checksums(manifest["files"], tree))
            verify(tree, manifest, args.stage, args.build_tree)
            os.rename(tree, root)
    else:
        verify(root, manifest, args.stage, args.build_tree)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
