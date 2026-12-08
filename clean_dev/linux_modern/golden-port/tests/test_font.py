#!/usr/bin/env python3
import argparse
import json
import pathlib
import struct
import subprocess
import tempfile
import zlib


def fixture(kern=False):
    glyphs = bytes(12) + struct.pack("<IHBBbbH", 0, 32, 2, 2, 0, 0, 0)
    mapping = struct.pack("<II", 65, 1)
    payload = glyphs + mapping + (struct.pack("<HHb3x", 1, 1, -16) if kern else b"") + b"\x1b"
    header = bytearray(64)
    header[:8] = b"VFFONT1\0"
    struct.pack_into("<9I", header, 8, 64 + len(payload), 2, 1, 1, int(kern), 64, 88, 96, 104 if kern else 96)
    struct.pack_into("<HhBBbbIIHH", header, 44, 16, 3, 2, 0, -2, 1, 0x80001020, zlib.crc32(payload), 16, 0)
    return header + payload


def run(binary, prefix=()):
    with tempfile.TemporaryDirectory(prefix="vfport-font-") as temporary:
        path = pathlib.Path(temporary) / "fixture.vffont"
        raw = fixture()
        path.write_bytes(raw)
        process = subprocess.run([*prefix, str(binary), str(path)], capture_output=True, text=True, check=True)
        assert json.loads(process.stdout) == {"height": 16, "A_present": 1, "A_width": 2, "A_advance": 2, "AA_advance": 2}
        path.write_bytes(fixture(kern=True))
        process = subprocess.run([*prefix, str(binary), str(path)], capture_output=True, text=True, check=True)
        assert json.loads(process.stdout)["AA_advance"] == 1
        raw[-1] ^= 1
        path.write_bytes(raw)
        assert subprocess.run([*prefix, str(binary), str(path)], capture_output=True).returncode == 1
        raw = fixture()
        # A malicious but CRC-consistent map must not reach outside glyph data.
        struct.pack_into("<I", raw, 92, 0xffffffff)
        struct.pack_into("<I", raw, 56, zlib.crc32(raw[64:]))
        path.write_bytes(raw)
        assert subprocess.run([*prefix, str(binary), str(path)], capture_output=True).returncode == 1
        for offset, value in ((28, 0xffffffff), (16, 0xffffffff), (76, 2), (88, 0x110000)):
            raw = fixture()
            struct.pack_into("<I", raw, offset, value)
            struct.pack_into("<I", raw, 56, zlib.crc32(raw[64:]))
            path.write_bytes(raw)
            assert subprocess.run([*prefix, str(binary), str(path)], capture_output=True).returncode == 1
        print("font: exact glyph, CRC rejection and map bounds passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=pathlib.Path)
    parser.add_argument("--qemu", type=pathlib.Path)
    args = parser.parse_args()
    run(args.binary.resolve(), (str(args.qemu),) if args.qemu else ())
