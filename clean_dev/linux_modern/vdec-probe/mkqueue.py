#!/usr/bin/env python3
"""Turn one picture of an emulation trace (../h264/traces/*.writes.csv) into a command queue for the
real decoder, relocated into the free DDR region used by vdec-try.c (above Linux's mem=71M).

usage: mkqueue.py TRACE.csv PICTURE STREAM.264 PKT_START PKT_LEN OUTDIR
Writes OUTDIR/queue.bin (8-byte records), OUTDIR/bits.bin (the packet), OUTDIR/layout.txt."""
import csv, struct, sys, os

Q, NEIGH, MBCOL, BS, FRAMES = 0x05800000, 0x05810000, 0x05820000, 0x05A00000, 0x06000000
FRAME = 0x15E000

trace, pic, stream, start, length, out = sys.argv[1], int(sys.argv[2]), sys.argv[3], int(sys.argv[4]), int(sys.argv[5]), sys.argv[6]
rows = [r for r in csv.DictReader(open(trace)) if int(r["picture"]) == pic and r["path"].startswith("cmdq.")]
vals = {r["reg"]: int(r["value"], 16) for r in rows}
emu_bs = int(os.environ.get("EMU_BS", "0"), 0) or (vals["VLD_BADDR"] & 0x0fffffff)
emu_mbcol, emu_neigh = vals["MBCOL_ADDR"], vals["MBNEIGH_ADDR"]
emu_frames = int(os.environ.get("EMU_FRAMES", "0"), 0) or min(int(r["value"], 16) for r in rows if r["reg"] == "STORAGE_BUF_INFO_DATA" and int(r["value"], 16) > 0x01000000)

def reloc(reg, v):
    if reg == "MBCOL_ADDR": return MBCOL + (v - emu_mbcol)
    if reg == "MBNEIGH_ADDR": return NEIGH + (v - emu_neigh)
    if reg == "VLD_BADDR": return (v & 0xf0000000) | (BS + ((v & 0x0fffffff) - emu_bs))
    if reg == "VBV_ENDADDR": return BS + (v - emu_bs)
    if reg == "STORAGE_BUF_INFO_DATA" and v >= emu_frames and v < emu_frames + 19 * FRAME:
        return FRAMES + (v - emu_frames)
    return v

recs = b""; lines = []
for r in rows:
    op = int(r["path"].split(".op")[1]); addr = int(r["phys_addr"], 16); be = int(r["byte_en"], 16)
    v = reloc(r["reg"], int(r["value"], 16))
    for lo, hi in ((0x05800000, 0x08000000),):
        pass
    if r["reg"] in ("MBCOL_ADDR", "MBNEIGH_ADDR", "VBV_ENDADDR") or (r["reg"] == "STORAGE_BUF_INFO_DATA" and v > 0x01000000):
        assert 0x05800000 <= v < 0x08000000, (r["reg"], hex(v))
    if r["reg"] == "VLD_BADDR":
        assert 0x05800000 <= (v & 0x0fffffff) < 0x08000000
    recs += struct.pack("<II", v, (op << 20) | ((addr & 0xffff) << 4) | be)
    lines.append("%-22s op%d be%x %08x" % (r["reg"], op, be, v))
os.makedirs(out, exist_ok=True)
open(out + "/queue.bin", "wb").write(recs)
open(out + "/bits.bin" if not os.environ.get("NOBITS") else os.devnull, "wb").write(open(stream, "rb").read()[start:start + length])
open(out + "/layout.txt", "w").write("\n".join(lines) + "\n")
print("%d records; frames at 0x%08x (emu 0x%08x), mbcol 0x%08x, neigh 0x%08x, bitstream 0x%08x + %d" % (len(rows), FRAMES, emu_frames, MBCOL, NEIGH, BS, length))
