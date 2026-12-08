#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Replay the seven static native AirPlay links and compare them to an installed stage."""
import argparse
import filecmp
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


TARGETS = ("luxairplay", "luxairannounce", "shairport-sync", "luxairgroup",
           "luxairvideo-player", "luxairmirror", "luxairmirror-render")


def replace_member(bundle, tools, command, archive, member, temp):
    """Mark a member used by the executable and verify it reached the new ELF."""
    manifest = json.loads((bundle / "manifest.json").read_text())
    key, = [key for key in manifest["inputs"] if Path(key).name == archive]
    library = temp / archive
    shutil.copyfile(bundle / key, library)
    subprocess.run([tools + "ar", "x", library, member], cwd=temp, check=True)
    marker = temp / "marker"
    marker.write_bytes(f"relinked {archive}({member})".encode())
    section = ".lux_relink_test"
    subprocess.run([tools + "objcopy", "--add-section", f"{section}={marker}",
                    temp / member], check=True)
    subprocess.run([tools + "ar", "rs", library, member], cwd=temp, check=True)
    output = temp / "replaced"
    subprocess.run([*command, "--replace", f"{archive}={library}", "--output", output], check=True)
    dumped = temp / "dumped"
    subprocess.run([tools + "objcopy", "--dump-section", f"{section}={dumped}",
                    output, temp / "inspected"], check=True)
    if dumped.read_bytes() != marker.read_bytes():
        raise ValueError(f"missing replacement marker in {output}")
    print(f"{bundle.name}: replacement of {archive}({member}) verified", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kit", type=Path)
    parser.add_argument("stage", type=Path)
    parser.add_argument("--tc", default="mipsel-linux-", help="glibc binutils prefix")
    parser.add_argument("--soft-tc", default="mipsel-linux-muslsf-", help="musl binutils prefix")
    parser.add_argument("--test-replacements", action="store_true",
                        help="verify changed glibc, musl and Avahi archive members")
    args = parser.parse_args()
    replacements = {
        "luxairgroup": ("libc.a", "libc-start.o"),
        "luxairmirror-render": ("libc.a", "__libc_start_main.lo"),
        "luxairannounce": ("libavahi-core.a", "libavahi_core_la-server.o")
    }
    for name in TARGETS:
        bundle = args.kit.resolve() / name
        tools = args.soft_tc if name == "luxairmirror-render" else args.tc
        command = [sys.executable, bundle / "replay.py", "--ld", tools + "ld",
                   "--strip", tools + "strip"]
        directory = "bin" if name == "luxairgroup" else "lib/luxairplay"
        staged = args.stage / "usr/local" / directory / name
        with tempfile.TemporaryDirectory(prefix=name + "-") as work:
            temp = Path(work).resolve()
            output = temp / name
            subprocess.run([*command, "--output", output], check=True)
            if not filecmp.cmp(output, staged, shallow=False):
                raise ValueError(f"replay differs from staged {name}")
            print(f"{name}: identical to staged ELF", flush=True)
            if args.test_replacements and name in replacements:
                replace_member(bundle, tools, command, *replacements[name], temp)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
