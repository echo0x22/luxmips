#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Relink one captured static ELF using only its inputs and GNU binutils."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def replay(bundle, manifest, output, ld, strip, replacements):
    files = manifest["inputs"]
    if manifest["format"] != 1:
        raise ValueError("unsupported relink manifest")
    paths = {}
    for spec in replacements:
        name, sep, path = spec.partition("=")
        matches = [key for key in files if key == name or Path(key).name == name]
        if not sep or len(matches) != 1 or matches[0] in paths:
            raise ValueError(f"unknown, duplicate or ambiguous replacement: {name}")
        paths[matches[0]] = Path(path).resolve(strict=True)
    for key, checksum in files.items():
        if key in paths:
            continue
        path = bundle / key
        if digest(path) != checksum:
            raise ValueError(f"input checksum mismatch: {key}")
        paths[key] = path

    output = output.absolute()
    with tempfile.TemporaryDirectory(prefix=".relink-", dir=output.parent) as tmp:
        linked = Path(tmp) / "linked"
        arguments = {**paths, "@output": linked}
        for i, libraries in enumerate(manifest.get("search", [])):
            directory = Path(tmp) / f"lib{i}"
            directory.mkdir()
            for name, key in libraries.items():
                (directory / name).symlink_to(paths[key])
            arguments[f"@search:{i}"] = "-L" + str(directory)
        args = [str(arguments.get(arg, arg)) for arg in manifest["args"]]
        subprocess.run([ld, *args], check=True)
        if manifest["strip"]:
            stripped = Path(tmp) / "stripped"
            subprocess.run([strip, "-o", stripped, linked], check=True)
            linked = stripped
        if not replacements and digest(linked) != manifest["sha256"]:
            raise ValueError("ELF checksum mismatch; check the binutils versions in manifest.json")
        os.replace(linked, output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--ld", help="GNU linker for this target")
    parser.add_argument("--strip", help="GNU strip for this target, if used in the original build")
    parser.add_argument("--replace", action="append", default=[], metavar="NAME=FILE",
                        help="replace a named input, e.g. libc.a=/path/to/libc.a")
    args = parser.parse_args()
    bundle = Path(__file__).resolve().parent
    manifest = json.loads((bundle / "manifest.json").read_text())
    ld = args.ld or manifest["ld"]["command"]
    strip = args.strip or (manifest["strip"] or {}).get("command")
    replay(bundle, manifest, args.output, ld, strip, args.replace)
    print(digest(args.output), args.output)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
