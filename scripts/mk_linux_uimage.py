#!/usr/bin/env python3
"""Package a gzip'd MIPS Linux kernel into a u-boot legacy uImage, mirroring the
os/arch/type/comp/load fields of a known-good template uImage so the HiChip
bootloader accepts it. Only the payload, size, entry, timestamp and the two
CRC32s change. Pure python — no mkimage needed.

  mk_linux_uimage.py --template good.uImage --payload vmlinux.bin.gz \
                     --entry 0x80XXXXXX --out new.uImage
  mk_linux_uimage.py --dump some.uImage
"""
import sys, struct, binascii, argparse

MAGIC = 0x27051956
HDR = 64
FIELDS = ">IIIIIIIBBBB"  # magic,hcrc,time,size,load,ep,dcrc,os,arch,type,comp (+ 32B name)
OS = {5: "linux", 17: "rtos"}
ARCH = {5: "mips"}
TYPE = {1: "standalone", 2: "kernel"}
COMP = {0: "none", 1: "gzip", 2: "bzip2", 3: "lzma"}


def parse(buf):
    (magic, hcrc, t, size, load, ep, dcrc, os_, arch, typ, comp) = struct.unpack_from(FIELDS, buf, 0)
    name = buf[32:64].split(b"\x00")[0].decode(errors="replace")
    return dict(magic=magic, hcrc=hcrc, time=t, size=size, load=load, ep=ep,
                dcrc=dcrc, os=os_, arch=arch, type=typ, comp=comp, name=name)


def dump(path):
    h = parse(open(path, "rb").read(HDR))
    print(f"  {path}")
    print(f"    magic=0x{h['magic']:08x} load=0x{h['load']:08x} ep=0x{h['ep']:08x} "
          f"size={h['size']} dcrc=0x{h['dcrc']:08x}")
    print(f"    os={h['os']}({OS.get(h['os'],'?')}) arch={h['arch']}({ARCH.get(h['arch'],'?')}) "
          f"type={h['type']}({TYPE.get(h['type'],'?')}) comp={h['comp']}({COMP.get(h['comp'],'?')}) "
          f"name='{h['name']}'")


def build(template, payload_path, entry, out):
    t = parse(open(template, "rb").read(HDR))
    payload = open(payload_path, "rb").read()
    ep = int(entry, 16) if isinstance(entry, str) else entry
    if t["magic"] != MAGIC:
        sys.exit(f"template bad magic 0x{t['magic']:08x}")
    hdr = bytearray(HDR)
    # header CRC field (offset 4) stays 0 while computing hcrc
    struct.pack_into(FIELDS, hdr, 0,
                     MAGIC, 0, 0, len(payload),
                     t["load"], ep, binascii.crc32(payload) & 0xffffffff,
                     t["os"], t["arch"], t["type"], t["comp"])
    nb = t["name"].encode()[:31]
    hdr[32:32 + len(nb)] = nb
    hcrc = binascii.crc32(bytes(hdr)) & 0xffffffff
    struct.pack_into(">I", hdr, 4, hcrc)
    open(out, "wb").write(bytes(hdr) + payload)
    print(f"wrote {out}: payload={len(payload)} load=0x{t['load']:08x} ep=0x{ep:08x} "
          f"os={t['os']} arch={t['arch']} type={t['type']} comp={t['comp']} (mirrored from template)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dump")
    ap.add_argument("--template")
    ap.add_argument("--payload")
    ap.add_argument("--entry")
    ap.add_argument("--out")
    a = ap.parse_args()
    if a.dump:
        dump(a.dump); return
    if not (a.template and a.payload and a.entry and a.out):
        ap.error("need --template --payload --entry --out")
    build(a.template, a.payload, a.entry, a.out)


if __name__ == "__main__":
    main()
