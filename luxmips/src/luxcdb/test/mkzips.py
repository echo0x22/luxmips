#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""luxcdb tests: a corpus of hostile and odd zip archives, written byte by byte (Python's zipfile
would refuse to make most of them).
usage: mkzips.py OUTDIR   -> OUTDIR/<case>.zip and OUTDIR/cases.tsv (case, expected: ok | err:<text>)"""
import os, struct, sys, zlib

S_IFREG, S_IFDIR, S_IFLNK, S_IFCHR = 0o100000, 0o040000, 0o120000, 0o020000


class Z:
    """entries: dict(name=bytes, data=bytes, method=0|8|n, flags=int, mode=int|None, made_by_unix=True, ...overrides)"""

    def __init__(self):
        self.entries = []

    def add(self, name, data=b"", **kw):
        e = dict(name=name if isinstance(name, bytes) else name.encode(), data=data, method=kw.pop("method", 8),
                 flags=kw.pop("flags", 0), mode=kw.pop("mode", None), unix=kw.pop("unix", True))
        e.update(kw)
        self.entries.append(e)
        return self

    def build(self, eocd=None, z64loc=False, prefix=b"", trailer=b"", cd_extra=b"", entries_field=None):
        out = bytearray(prefix)
        cds = bytearray()
        for e in self.entries:
            data = e["data"]
            if e["method"] == 8:
                c = zlib.compressobj(9, zlib.DEFLATED, -15)
                comp = c.compress(data) + c.flush()
            else:
                comp = data
            comp = e.get("comp", comp)
            crc = e.get("crc", zlib.crc32(data) & 0xFFFFFFFF)
            csize, usize = e.get("csize", len(comp)), e.get("usize", len(data))
            lname = e.get("local_name", e["name"])
            loff = len(out) - len(prefix) if e.get("rel_off", True) else len(out)
            loff = e.get("loff", loff)
            lmethod = e.get("local_method", e["method"])
            out += struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, e["flags"], lmethod, 0, 0x21,
                               0 if e["flags"] & 8 else crc, 0 if e["flags"] & 8 else csize,
                               0 if e["flags"] & 8 else usize, len(lname), 0) + lname + comp
            mode = e["mode"]
            if mode is None:
                mode = (S_IFDIR | 0o755) if e["name"].endswith(b"/") else (S_IFREG | 0o644)
            ext = (mode << 16) if e["unix"] else e.get("dos_attr", 0)
            made_by = (3 << 8 | 30) if e["unix"] else 20
            cds += struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, made_by, 20, e["flags"], e["method"], 0, 0x21, crc,
                               csize, usize, len(e["name"]), 0, 0, e.get("disk", 0), 0, ext, loff) + e["name"]
        cd_off = len(out) - len(prefix)
        cds += cd_extra
        out += cds
        n = len(self.entries) if entries_field is None else entries_field
        ev = dict(disk=0, cd_disk=0, n_disk=n, n=n, size=len(cds), off=cd_off, comment=b"")
        ev.update(eocd or {})
        if z64loc:
            out += struct.pack("<IIQI", 0x07064B50, 0, 0, 1)
        out += struct.pack("<IHHHHIIH", 0x06054B50, ev["disk"], ev["cd_disk"], ev["n_disk"], ev["n"], ev["size"],
                           ev["off"], len(ev["comment"])) + ev["comment"] + trailer
        return bytes(out)


def game(z=None):
    z = z or Z()
    return z.add("game/game.conf", b"title = T\n").add("game/mods/a/init.lua", b"-- a\n" * 50)


def cases():
    c = {}
    c["ok_basic"] = (game().build(), "ok")
    c["ok_dirs_and_stored"] = (Z().add("g/", method=0).add("g/game.conf", b"x", method=0).add("g/mods/", method=0)
                               .add("g/mods/m/init.lua", b"print(1)").build(), "ok")
    c["ok_cp437_name"] = (Z().add(b"g/\x81ber.txt", b"x").build(), "ok")
    c["ok_utf8_flag"] = (Z().add("g/мир.txt".encode(), b"x", flags=0x800).build(), "ok")
    c["ok_data_descriptor"] = (Z().add("g/a.txt", b"hello" * 100, flags=8).build(), "ok")
    c["ok_dos_dir_attr"] = (Z().add("g/d", unix=False, dos_attr=0x10, method=0).add("g/d/f", b"1").build(), "ok")
    c["ok_trailing_bytes"] = (game().build(trailer=b"JUNK"), "ok")
    c["ok_empty"] = (Z().build(), "ok")
    c["symlink_skipped"] = (Z().add("g/link", b"/etc/passwd", mode=S_IFLNK | 0o777, method=0)
                            .add("g/link2", b"../../..", mode=S_IFLNK | 0o777, method=0).add("g/f", b"x").build(), "ok")
    c["device_skipped"] = (Z().add("g/dev", b"", mode=S_IFCHR | 0o600, method=0).add("g/f", b"x").build(), "ok")
    c["traversal_dotdot"] = (Z().add("../evil.txt", b"x").build(), "err:'..'")
    c["traversal_inner"] = (Z().add("g/../../evil.txt", b"x").build(), "err:'..'")
    c["dot_component"] = (Z().add("g/./x", b"x").build(), "err:'..'")
    c["absolute"] = (Z().add("/tmp/evil.txt", b"x").build(), "err:absolute")
    c["backslash"] = (Z().add("g\\..\\..\\evil.txt", b"x").build(), "err:backslash")
    c["nul_in_name"] = (Z().add(b"g/a\x00b", b"x").build(), "err:control character")
    c["control_in_name"] = (Z().add(b"g/a\x1bb", b"x").build(), "err:control character")
    c["empty_component"] = (Z().add("g//x", b"x").build(), "err:empty path component")
    c["bad_utf8_flag"] = (Z().add(b"g/\xff\xfe", b"x", flags=0x800).build(), "err:invalid UTF-8")
    c["encrypted"] = (Z().add("g/a", b"x", flags=1).build(), "err:encrypted")
    c["strong_encryption"] = (Z().add("g/a", b"x", flags=0x40).build(), "err:encrypted")
    c["zip64_eocd"] = (game().build(eocd=dict(n=0xFFFF, n_disk=0xFFFF)), "err:zip64")
    c["zip64_locator"] = (game().build(z64loc=True), "err:zip64")
    for m in (12, 14, 93, 99):
        c["method_%d" % m] = (Z().add("g/a", b"x", method=m).build(), "err:compression method %d" % m)
    c["crc_mismatch"] = (Z().add("g/a", b"hello", crc=1234).build(), "err:CRC mismatch")
    full = game().build()
    c["truncated_cd"] = (full[:-30], "err:")
    c["cd_offset_past_end"] = (game().build(eocd=dict(off=10 ** 6)), "err:central directory outside")
    c["cd_size_wrong"] = (game().build(eocd=dict(size=10)), "err:central directory")
    c["local_name_differs"] = (Z().add("g/a", b"x", local_name=b"g/b").build(), "err:local name differs")
    c["local_method_differs"] = (Z().add("g/a", b"x", local_method=0).build(), "err:local header differs")
    c["duplicate_name"] = (Z().add("g/a", b"1").add("g/a", b"2").build(), "err:duplicate name")
    c["file_then_dir"] = (Z().add("g/a", b"1").add("g/a/b", b"2").build(), "err:a file and a directory")
    c["dir_then_file"] = (Z().add("g/a/b", b"2").add("g/a", b"1").build(), "err:duplicate name")
    c["ratio_bomb"] = (Z().add("g/zeros", b"\0" * (12 << 20)).build(), "err:compression ratio")
    c["stored_two_sizes"] = (Z().add("g/a", b"abc", method=0, usize=10).build(), "err:stored entry with two sizes")
    c["size_claim_larger"] = (Z().add("g/a", b"abc" * 10, usize=1000).build(), "err:entry size differs")
    c["stream_longer"] = (Z().add("g/a", b"abc" * 1000, usize=10).build(), "err:larger than its stated size")
    c["multi_disk"] = (game().build(eocd=dict(disk=1)), "err:multi-disk")
    c["entry_disk"] = (Z().add("g/a", b"x", disk=1).build(), "err:multi-disk")
    c["prepended_data"] = (game().build(prefix=b"MZ" + b"\0" * 100), "err:")
    c["overlaps_cd"] = (Z().add("g/a", b"x" * 100, method=0, csize=100, comp=b"x" * 100, loff=0).build(
        cd_extra=b""), "ok")
    deep = "/".join("d%d" % i for i in range(16)) + "/f"
    c["depth_17"] = (Z().add(deep, b"x").build(), "err:path too deep")
    c["depth_16"] = (Z().add("/".join("d%d" % i for i in range(15)) + "/f", b"x").build(), "ok")
    c["component_256"] = (Z().add("g/" + "a" * 256, b"x").build(), "err:path component too long")
    c["component_255"] = (Z().add("g/" + "a" * 255, b"x").build(), "ok")
    z = Z()
    for i in range(70000):
        z.add("g/%d" % i, b"", method=0)
    c["entries_70k"] = (z.build(entries_field=70000 & 0xFFFF), "err:central directory size does not match")
    z = Z()
    for i in range(40):
        z.add("g/f%d" % i, os.urandom(64 * 1024), method=0)
    c["total_bomb"] = (z.build(), "err:unpacked size above the limit")   # run with MAX = 1 MiB
    return c


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "cases.tsv"), "w") as t:
        for name, (data, want) in cases().items():
            with open(os.path.join(out, name + ".zip"), "wb") as f:
                f.write(data)
            t.write("%s\t%s\n" % (name, want))
    print("mkzips: %d cases in %s" % (len(cases()), out))


if __name__ == "__main__":
    main()
