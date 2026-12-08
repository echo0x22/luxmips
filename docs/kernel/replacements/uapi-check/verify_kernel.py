#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Recompile the exported framebuffer objects twice, entirely in a temporary directory."""
import argparse
import hashlib
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
DRIVER = Path("drivers/video/fbdev/hc16xx-fb")


def check_clients(cc, source):
    checks = []
    for path in sorted(source.rglob("*")):
        if path.suffix not in {".c", ".cpp", ".h"}:
            continue
        body = path.read_text(errors="replace")
        scale = re.search(r"^#define HCFBIOSET_SCALE\s+([^/\n]+)", body, re.M)
        if not scale:
            continue
        name = re.search(r"struct (\w+)", scale[1])[1]
        record = re.search(r"struct " + name + r"\s*\{[^}]+\}\s*;", body)[0]
        record = re.sub(r"\b" + name + r"\b", "client_scale", record)
        cache = re.search(r"^#define HCFBIOSET_MMAP_CACHE\s+([^/\n]+)", body, re.M)[1]
        client_scale = scale[1].replace("struct " + name, "struct client_scale")
        fields = ("hd", "vd", "hm", "vm") if name == "hc_scale" else ("h_div", "v_div", "h_mul", "v_mul")
        code = ["#include <stdint.h>", "#include <stddef.h>", "#include <sys/ioctl.h>",
                "#include <hcuapi/fb.h>", record,
                f"_Static_assert(HCFBIOSET_SCALE == ({client_scale}), \"scale request\");",
                f"_Static_assert(HCFBIOSET_MMAP_CACHE == ({cache}), \"cache request\");",
                '_Static_assert(sizeof(struct client_scale) == sizeof(hcfb_scale_t), "size");']
        for a, b in zip(fields, ("h_div", "v_div", "h_mul", "v_mul")):
            code.append(f'_Static_assert(offsetof(struct client_scale, {a}) == '
                        f'offsetof(hcfb_scale_t, {b}), "offset");')
            code.append(f'_Static_assert(__builtin_types_compatible_p(typeof(((struct client_scale *)0)->{a}), '
                        f'typeof(((hcfb_scale_t *)0)->{b})), "field type");')
        subprocess.run([cc, "-I" + str(HERE), "-std=gnu11", "-x", "c", "-fsyntax-only", "-"],
                       input="\n".join(code), text=True, check=True)
        checks.append(str(path.relative_to(source)))
    assert len(checks) >= 10, checks
    print(f"{len(checks)} userspace source ABI checks matched: {', '.join(checks)}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("reference", type=Path, help="SDK include/uapi")
    ap.add_argument("kernel", type=Path, help="exported Linux source tree")
    ap.add_argument("kbuild", type=Path, help="prepared VF320 in-tree build with Kbuild .cmd files")
    ap.add_argument("--headers", type=Path, help="override the headers from the supplied kernel")
    ap.add_argument("--cc", required=True, type=Path)
    ap.add_argument("--luxmips-src", type=Path, help="also check local ioctl definitions in exported apps")
    opts = ap.parse_args()
    cc = str(opts.cc.absolute())
    if opts.luxmips_src:
        check_clients(cc, opts.luxmips_src)
    source = opts.kernel.resolve() / DRIVER
    build = opts.kbuild.resolve()
    with tempfile.TemporaryDirectory() as scratch:
        folder = Path(scratch)
        shutil.copytree(source, folder, dirs_exist_ok=True, ignore=shutil.ignore_patterns("hcuapi"))
        snapshots = []
        for root in (opts.reference.resolve(), opts.headers.resolve() if opts.headers else source):
            include = folder / "hcuapi"
            include.symlink_to(root / "hcuapi", target_is_directory=True)
            snapshot = {}
            for stem in ("hcfb", "hc16xx_fb_filter"):
                recipe = (build / DRIVER / f".{stem}.o.cmd").read_text().splitlines()[0]
                args = shlex.split(recipe.split(":=", 1)[1])
                assert args[0].endswith("gcc") and args[-4:-2] == ["-c", "-o"]
                obj = folder / f"{stem}.o"
                deps = folder / f"{stem}.d"
                flags = []
                for arg in args[1:-4]:
                    if arg.startswith("-Wp,-MMD,"):
                        arg = "-Wp,-MMD," + str(deps)
                    elif arg.startswith("-I./" + str(DRIVER)):
                        arg = arg.replace("./" + str(DRIVER), str(folder), 1)
                    flags.append(arg)
                subprocess.run([cc, *flags, f"-ffile-prefix-map={folder}={DRIVER}", "-c", "-o", str(obj), str(folder / f"{stem}.c")],
                               cwd=build, check=True)
                used = sorted(set(re.findall(r"/hcuapi/([A-Za-z0-9_/-]+\.h)\b", deps.read_text())))
                snapshot[stem] = (hashlib.sha256(obj.read_bytes()).hexdigest(), used)
            snapshots.append(snapshot)
            include.unlink()
        assert snapshots[0] == snapshots[1], snapshots
        for stem, (digest, used) in snapshots[0].items():
            print(f"{stem}.o {digest}  {', '.join(used)}")


if __name__ == "__main__":
    main()
