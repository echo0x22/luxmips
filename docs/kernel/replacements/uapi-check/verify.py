#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare compiler-visible ABI facts against a supplied HiChip SDK checkout."""
import argparse
from collections import Counter
import hashlib
from pathlib import Path
import re
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile

HERE = Path(__file__).resolve().parent
PREFIX = "drivers/video/fbdev/hc16xx-fb/"
ORDER = ["chipid", "codec_id", "avsync", "snd", "tvtype", "dis", "viddec"]
NUTTX = {"i2c-master.h", "i2c-slave.h", "pwm.h"}
TYPE_TAGS = {"typedef", "structure_type", "enumeration_type", "union_type"}
LINEMARK = re.compile(r'^# \d+ "([^"]+)"')
DEFINE = re.compile(r'^#define (\w+)(\([^)]*\))?(?: (.*))?$')


def run(cmd, source=None):
    return subprocess.run(cmd, input=source, text=True, check=True,
                          stdout=subprocess.PIPE).stdout


def manifest(reference, headers):
    paths = []
    for row in (HERE / "manifest.tsv").read_text().splitlines():
        dest, rel, method, scope, desc, digest = row.split("\t")
        assert dest == PREFIX + rel, row
        if rel == "hcuapi/codec_id.h":
            assert method == "licensed-original-LGPL-2.1-or-later"
            assert (headers / rel).read_bytes() == (reference / rel).read_bytes()
        else:
            assert method == "abi-transcription", row
        assert hashlib.sha256((reference / rel).read_bytes()).hexdigest() == digest, rel
        paths.append(rel)
    assert len(paths) == len(set(paths)) == 57
    available = {str(p.relative_to(headers)) for p in (headers / "hcuapi").rglob("*.h")}
    marked = {"hcuapi/" + name for name in ("input.h", "input-event-codes.h", "rc-proto.h", "kumsgq.h")}
    assert set(paths) == available - marked
    return paths


def header_macros(text, root):
    values = {}
    active = False
    for line in text.splitlines():
        mark = LINEMARK.match(line)
        if mark:
            active = mark[1].startswith(str(root / "hcuapi") + "/")
        elif active and (match := DEFINE.fullmatch(line)):
            values[match[1]] = (match[2], match[3])
    return values


def probe(macros):
    values = []
    text = []
    for name, (arguments, value) in sorted(macros.items()):
        if arguments is not None or not value:
            continue
        if value.startswith('"'):
            text.append(f'const char value_{name}[] __attribute__((section(".strings"))) = {name};')
        elif name == "pinpad_e":
            values.extend(["sizeof(pinpad_e)", "__builtin_types_compatible_p(pinpad_e,unsigned int)"])
        else:
            values.append(name)
    function_samples = {
        "STANDBY_BOOTUP_SLOT": ["(0x285, 0x391)"],
        "STANDBY_BOOTUP_SLOT_NR": ["(0x185)"], "STANDBY_BOOTUP_SLOT_FEATURE": ["(0x185)"],
        "DIS_Q_FROM_FLOAT": ["(-0.625, 3)", "(1.625, 2)"],
        "DIS_Q8P8_FROM_FLOAT": ["(-0.625)", "(1.125)"],
        "DIS_DENH_CONTRAST": ["(-0.625)"], "DIS_DENH_CONT_SCALE": ["(1.125)"],
        "FF_PIX_FMT_NE": ["(ARGB, BGRA)"], "_SND_PCM_FMTBIT": ["(U8)", "(S24_LE)"],
        "SPI_MSGSIZE": ["(0)", "(1)", "(_IOC_SIZEMASK/sizeof(struct spi_ioc_transfer))",
                        "(_IOC_SIZEMASK/sizeof(struct spi_ioc_transfer)+1)"],
        "SPI_IOC_MESSAGE": ["(0)", "(1)", "(_IOC_SIZEMASK/sizeof(struct spi_ioc_transfer)+1)"],
        "gpio_is_valid": ["(-1)", "(0)", "(PINPAD_MAX)"],
    }
    funcs = {name for name, (args, _) in macros.items() if args is not None}
    assert funcs <= function_samples.keys() | {"DIS_DENH_HIST_VEC_FROM_FLOAT"}, funcs
    for name in sorted(funcs & function_samples.keys()):
        values.extend(name + args for args in function_samples[name])
    if "DIS_DENH_HIST_VEC_FROM_FLOAT" in funcs:
        text.append('const int vec[] __attribute__((section(".vector"))) = '
                    'DIS_DENH_HIST_VEC_FROM_FLOAT(-1.25, 0, .5, 1, 1.125);')
    text.append('const unsigned long long entries[] __attribute__((section(".facts"))) = {')
    for val in values:
        text.append(f'  (unsigned long long)({val}), sizeof({val}), '
                    f'__builtin_classify_type({val}), ((typeof({val}))-1 > (typeof({val}))0),')
    return "\n".join(text + ["};"]), len(values)


def dwarf_facts(elf, root):
    dwarf = elf.get_dwarf_info()
    cu = next(dwarf.iter_CUs())
    table = dwarf.line_program_for_CU(cu).header
    result = Counter()

    def describe(die, seen):
        tag = die.tag.removeprefix("DW_TAG_")
        name = die.attributes.get("DW_AT_name")
        if die.offset in seen:
            return (tag, name.value if name else None)
        seen = seen | {die.offset}
        facts = []
        for attr, v in die.attributes.items():
            if attr == "DW_AT_type":
                facts.append(("type", describe(die.get_DIE_from_attribute(attr), seen)))
            elif attr in {"DW_AT_name", "DW_AT_byte_size", "DW_AT_alignment", "DW_AT_encoding",
                          "DW_AT_const_value", "DW_AT_lower_bound", "DW_AT_upper_bound",
                          "DW_AT_bit_offset", "DW_AT_bit_size", "DW_AT_data_bit_offset",
                          "DW_AT_data_member_location", "DW_AT_prototyped"}:
                if tag != "formal_parameter" or attr != "DW_AT_name":
                    facts.append((attr, v.value))
        return (tag, tuple(sorted(facts)), tuple(describe(child, seen) for child in die.iter_children()))

    for die in cu.get_top_DIE().iter_children():
        index = die.attributes.get("DW_AT_decl_file")
        if not index or die.tag.removeprefix("DW_TAG_") not in TYPE_TAGS:
            continue
        file = table.file_entry[index.value - 1]
        if not file.dir_index:
            continue
        path = Path(table.include_directory[file.dir_index - 1].decode()) / file.name.decode()
        if path.is_relative_to(root / "hcuapi"):
            result[(str(path.relative_to(root)), describe(die, set()))] += 1
    return result


def compare(cc, flags, roots, includes, prelude, tmp, label):
    inputs = prelude + "".join(f"#include <{h}>\n" for h in includes)
    snapshots = []
    for root in roots:
        flags_here = [cc, "-std=gnu11", "-I" + str(root), *flags, "-x", "c"]
        macros = header_macros(run([*flags_here, "-E", "-dD", "-"], inputs), root)
        witness, num = probe(macros)
        obj = tmp / "probe.o"
        protos = tmp / "prototypes"
        run([*flags_here, "-g", "-gdwarf-4", "-fno-eliminate-unused-debug-types",
             "-aux-info", str(protos), "-c", "-", "-o", str(obj)], inputs + witness)
        funcs = set()
        for line in protos.read_text().splitlines():
            if line.startswith("/* " + str(root / "hcuapi") + "/"):
                funcs.add(line.split(" */ ", 1)[1])
        with obj.open("rb") as stream:
            elf = ELFFile(stream)
            types = dwarf_facts(elf, root)
            sections = {s.name: s.data() for s in elf.iter_sections()
                        if s.name in {".facts", ".strings", ".vector"}}
        snapshots.append((set(macros), types, funcs, sections))
    for part, old, new in zip(["macro names", "DWARF types", "function prototypes", "values"],
                              *snapshots):
        if old != new:
            diff = (list((old - new).items())[:1] if isinstance(old, Counter) else
                    sorted(old ^ new)[:4] if isinstance(old, set) else
                    [k for k in old if old[k] != new.get(k)])
            raise ValueError(f"{label} {part} mismatch: {str(diff)[:2000]}")
    print(f"{label}: {len(macros)} macros, {num} value probes, "
          f"{sum(types.values())} type declarations and {len(funcs)} prototypes matched")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("reference", type=Path, help="SDK include/uapi directory containing hcuapi/")
    ap.add_argument("--headers", type=Path, default=HERE, help="directory containing the replacement hcuapi headers")
    ap.add_argument("--cc", default="gcc", help="Linux host or target GCC")
    ap.add_argument("--linux-uapi", type=Path, help="optional Linux include/uapi fallback for older sysroots")
    ap.add_argument("--rtos-output", type=Path, help="optional built SDK AVP output directory")
    ap.add_argument("--rtos-cc", default="mips-mti-elf-gcc")
    args = ap.parse_args()
    ref = args.reference.resolve()
    headers = args.headers.resolve()
    paths = manifest(ref, headers)
    standard = ["stddef.h", "stdint.h", "stdbool.h", "sys/types.h"]
    seed = ["hcuapi/" + n + ".h" for n in ORDER]
    maps = [h for h in paths if "/pinmux/" in h]
    linux = standard + ["sys/ioctl.h", "poll.h"] + seed + [
        h for h in paths if Path(h).name not in NUTTX and h not in maps]
    pre = "#define AV_PIX_FMT_NE(be, le) FF_PIX_FMT_##le\n"
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        fallback = ["-idirafter", str(args.linux_uapi.resolve())] if args.linux_uapi else []
        for flag in [0, 1]:
            compare(args.cc, [*fallback, f"-DFF_API_VAAPI={flag}"], (ref, headers), linux, pre, tmp,
                    f"Linux VAAPI={flag}")
        kernel_headers = ["hcuapi/" + n + ".h" for n in ["amprpc", "dis", "fb", "mmz"]]
        compare(args.cc, [*fallback, "-D__KERNEL__"], (ref, headers),
                standard + kernel_headers, pre, tmp, "Linux kernel declarations")
        for h in maps:
            compare(args.cc, [], (ref, headers), [h], "", tmp, h)
        if args.rtos_output:
            out = args.rtos_output.resolve()
            flags = ["-EL", "-D__HCRTOS__", "-I" + str(out / "include"),
                     "-I" + str(out / "staging/usr/include_fix"), "-I" + str(out / "staging/usr/include")]
            rtos = standard + seed + [h for h in paths if h not in maps]
            compare(args.rtos_cc, flags, (ref, headers), rtos, pre, tmp, "SDK HCRTOS")


if __name__ == "__main__":
    main()
