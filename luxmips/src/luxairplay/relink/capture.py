#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run a final GCC link and capture all native GNU ld inputs for offline replay."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from replay import digest, replay


def tool(driver, name):
    program = subprocess.check_output([driver, "-print-prog-name=" + name], text=True).strip()
    if not os.path.isabs(program):
        program = shutil.which(program)
    if not program:
        raise ValueError(f"cannot resolve GCC tool {name}")
    return program


def describe(program, command):
    version = subprocess.check_output([program, "--version"], text=True).splitlines()[0]
    return {"command": command, "version": version}


def collect(args):
    """Runs in GCC's temporary ld search directory, before it unlinks cc*.o."""
    work = Path(os.environ["LUX_CAPTURE_WORK"])
    # GCC adds its -B executable directory to -L as well. Keep the original
    # library search order: GNU MIPS ld's GOT layout depends on archive probes.
    args = [arg for arg in args if arg.rstrip("/") != "-L" + str(work / "shim")]
    run = subprocess.run([os.environ["LUX_CAPTURE_LD"], "--trace", *args],
                         stdout=subprocess.PIPE, text=True, check=True)
    traced = {Path(line).resolve(strict=True) for line in run.stdout.splitlines() if line}
    inputs = {}
    sources = {}
    bundle = work / "bundle"
    directories = []
    libraries = {}

    def add(path):
        path = path.resolve(strict=True)
        if path not in traced:
            raise ValueError(f"input absent from linker trace: {path.name}")
        if path not in sources:
            with path.open("rb") as stream:
                magic = stream.read(8)
            if not (magic.startswith(b"\x7fELF") or magic == b"!<arch>\n"):
                raise ValueError(f"expected ELF object or self-contained archive: {path.name}")
            rel = f"inputs/{len(sources):03d}/{path.name}"
            dest = bundle / rel
            dest.parent.mkdir(parents=True)
            shutil.copyfile(path, dest)
            inputs[rel] = digest(dest)
            sources[path] = rel
        return sources[path]

    portable = []
    iterator = iter(args)
    for arg in iterator:
        if arg == "-L" or arg.startswith("-L"):
            path = next(iterator) if arg == "-L" else arg[2:]
            if path.startswith(("=", "$SYSROOT")):
                raise ValueError(f"unsupported sysroot-relative library search: {path}")
            portable.append(f"@search:{len(directories)}")
            directories.append(Path(path))
        elif arg in ("-plugin", "--sysroot", "--dependency-file"):
            next(iterator)
        elif arg.startswith(("-plugin-opt=", "--sysroot=", "--dependency-file=")):
            continue
        elif arg == "-o":
            output = Path(next(iterator)).resolve()
            portable.extend(["-o", "@output"])
        elif arg.startswith("-l"):
            name = arg[3:] if arg.startswith("-l:") else "lib" + arg[2:] + ".a"
            matches = [p for p in traced if p.name == name]
            if len(matches) != 1:
                raise ValueError(f"cannot uniquely resolve {arg} from the static link trace")
            libraries[name] = matches[0]
            add(matches[0])
            portable.append(arg)
        elif arg in ("-m", "-z"):
            value = next(iterator)
            if not re.fullmatch(r"[A-Za-z0-9_-]+", value):
                raise ValueError(f"unsupported value for {arg}")
            portable.extend([arg, value])
        elif arg.startswith("-"):
            if not re.fullmatch(r"--?[a-zA-Z0-9_-]+(?:=[a-zA-Z0-9_-]+)?", arg):
                raise ValueError(f"unsupported linker option: {arg}")
            portable.append(arg)
        else:
            portable.append(add(Path(arg)))
    if set(sources) != traced or "@output" not in portable or "-static" not in portable:
        raise ValueError("incomplete or non-static link capture")
    search = [{} for _ in directories]
    for name, resolved in libraries.items():
        hits = [i for i, directory in enumerate(directories) if (directory / name).is_file()]
        if not hits or (directories[hits[0]] / name).resolve() != resolved:
            raise ValueError(f"archive {name} was resolved outside the recorded search paths")
        for i in hits:
            if (directories[i] / name).resolve() == resolved:
                search[i][name] = sources[resolved]
    (work / "link.json").write_text(json.dumps(
        {"inputs": inputs, "args": portable, "search": search, "output": str(output)}))


def capture(name, command, post_strip):
    root = Path(os.environ["LUX_RELINK_DIR"])
    if not root.is_absolute():
        raise ValueError("LUX_RELINK_DIR must be absolute for recursive builds")
    root.mkdir(parents=True, exist_ok=True)
    driver, *args = command
    ld = tool(driver, "ld")
    strip = tool(driver, "strip") if post_strip else None
    prefix = re.sub(r"(gcc|g\+\+)$", "", Path(driver).name)
    with tempfile.TemporaryDirectory(prefix="." + name + "-", dir=root) as tmp:
        work = Path(tmp)
        bundle = work / "bundle"
        bundle.mkdir()
        shim = work / "shim"
        shim.mkdir()
        (shim / "ld").symlink_to(Path(__file__).resolve())
        env = dict(os.environ, LUX_CAPTURE_WORK=tmp, LUX_CAPTURE_LD=ld)
        subprocess.run([driver, "-B" + str(shim) + "/", *args], env=env, check=True)
        manifest = json.loads((work / "link.json").read_text())
        output = Path(manifest.pop("output"))
        if strip:
            # Keep the original build's unstripped intermediate in place.
            subprocess.run([strip, "-o", work / "stripped", output], check=True)
            output = work / "stripped"
        manifest.update(format=1, target=name, sha256=digest(output),
                        ld=describe(ld, prefix + "ld"),
                        strip=describe(strip, prefix + "strip") if strip else None)
        replay(bundle, manifest, work / "verified", ld, strip, [])
        (bundle / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        shutil.copyfile(Path(__file__).with_name("replay.py"), bundle / "replay.py")
        dest = root / name
        try:
            bundle.rename(dest)
        except OSError:
            if not (dest / "manifest.json").is_file():
                raise
            previous = json.loads((dest / "manifest.json").read_text())
            if previous["sha256"] != manifest["sha256"]:
                raise ValueError(f"capture already exists for a different {name}; use a fresh LUX_RELINK_DIR")
            replay(dest, previous, work / "verified", ld, strip, [])
        print(f"captured {name}: {manifest['sha256']}", file=sys.stderr)


def file_version(path):
    try:
        st = path.stat()
    except FileNotFoundError:
        return None
    return st.st_ino, st.st_ctime_ns


def main():
    if Path(sys.argv[0]).name == "ld":
        collect(sys.argv[1:])
        return
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--strip-after", action="store_true")
    parser.add_argument("name")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command
    if command and command[0] == "--":
        command = command[1:]
    if not command or not re.fullmatch(r"[a-zA-Z0-9_-]+", args.name):
        parser.error("expected NAME -- GCC [arguments]")
    if not os.environ.get("LUX_RELINK_DIR"):
        os.execvp(command[0], command)
    if "-o" not in command or command[-1] == "-o":
        parser.error("capture requires an explicit -o FILE")
    output = Path(command[command.index("-o") + 1])
    initial = file_version(output)
    try:
        capture(args.name, command, args.strip_after)
    except BaseException:
        # A successful GCC link followed by a failed capture must be retried by make.
        current = file_version(output)
        if current is not None and current != initial:
            output.unlink()
        raise


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
