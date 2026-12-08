#!/usr/bin/env python3
"""Offline H.264 rotation regression for the UxPlay revision pinned by build.sh.

Run python3 test_rotation.py after the normal build, or supply a pristine UxPlay
source directory or source archive as the positional argument. Requires a POSIX
C compiler, patch, FFmpeg with libx264, and ffprobe. Add --mips-cc
mipsel-linux-gcc to repeat on qemu-mipsel. All outputs are temporary.
"""
import argparse
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import struct
import subprocess
import tarfile
import tempfile


HERE = Path(__file__).resolve().parent
MIRROR = "raop_rtp_mirror.c"
ANNEX_B = b"\x00\x00\x00\x01"


def source_library(source, tmp):
    if source.is_dir():
        return source / "lib"
    lib = tmp / "lib"
    lib.mkdir()
    with tarfile.open(source, "r:*") as archive:
        for member in archive:
            path = PurePosixPath(member.name)
            if (member.isfile() and len(path.parts) == 3 and path.parent.name == "lib"
                    and (path.suffix == ".h" or path.name in (MIRROR, "byteutils.c"))):
                with archive.extractfile(member) as file:
                    (lib / path.name).write_bytes(file.read())
    return lib


def patched_source(lib, tmp):
    # Only the H.264 translation unit is needed for this regression.
    patch = (HERE / "upstream-pin-session.patch").read_text()
    marker = f"--- a/lib/{MIRROR}\n"
    if patch.count(marker) != 1:
        raise ValueError(f"Expected one patch for {MIRROR}")
    hunk = marker + patch.split(marker)[1].split("\n--- a/", 1)[0]
    result = tmp / "patched.c"
    subprocess.run(["patch", "-s", "-F", "0", "-o", str(result), str(lib / MIRROR)],
                   input=hunk.rstrip("\n") + "\n", text=True, check=True)
    return result


def compile_driver(lib, source, tmp, compiler, flags):
    # Compile the production statements on either side of the plaintext media
    # boundary. No server, network transport, credentials or decoder SDK needed.
    spans = {
        "config_state": ("    unsigned char sps_pps[", "    unsigned char* payload ="),
        "allocate_au": ("                unsigned char* payload_out;", "                // Decrypt data:"),
        "assemble_au": ("                // It seems the AirPlay protocol", "            case 0x01:"),
        "codec_packet": ("            case 0x01:", "            case 0x02:"),
    }
    code = source.read_text()
    for name, (start, end) in spans.items():
        if code.count(start) != 1 or code.count(end) != 1:
            raise ValueError(f"Unrecognized UxPlay source layout for {name}")
        first = code.index(start)
        (tmp / f"{name}.inc").write_text(code[first:code.index(end, first)])
    driver = tmp / "rotation-driver"
    subprocess.run([compiler, *flags, "-O3", "-DNDEBUG", "-I", str(lib), "-I", str(tmp),
                    str(HERE / "test_rotation_driver.c"), str(lib / "byteutils.c"),
                    "-o", str(driver)], check=True)
    return str(driver)


def frames(size):
    width, height = size
    encoded = subprocess.check_output([
        "ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi",
        "-i", f"testsrc2=s={width}x{height}:r=4", "-frames:v", "5",
        "-c:v", "libx264", "-threads", "1", "-preset", "ultrafast",
        "-x264-params", "keyint=2:min-keyint=2:scenecut=0:aud=1", "-f", "h264", "-",
    ])
    access_units = []
    for nal in filter(None, re.split(b"\x00\x00\x00?\x01", encoded)):
        if nal[0] & 31 == 9:  # access unit delimiter
            access_units.append([])
        access_units[-1].append(nal)
    types = [[nal[0] & 31 for nal in unit] for unit in access_units]
    if len(types) != 5 or not {5, 6, 7, 8}.issubset(types[0]) or 1 not in types[1] or 5 not in types[2]:
        raise ValueError("Fixture requires SEI, SPS, PPS, an intervening P picture and a later IDR")
    headers = [next(nal for nal in access_units[0] if nal[0] & 31 == kind) for kind in (7, 8)]
    stripped = [[nal for nal in unit if nal[0] & 31 not in (7, 8)] for unit in access_units]
    return headers, stripped, access_units


def record(kind, timestamp, size, data):
    return struct.pack("!5I", len(data), kind, timestamp, *size) + data


def config(timestamp, size, headers):
    sps, pps = headers
    avcc = (bytes((1, *sps[1:4], 255, 225)) + struct.pack("!H", len(sps)) + sps
            + b"\x01" + struct.pack("!H", len(pps)) + pps)
    return record(1, timestamp, size, avcc)


def picture(timestamp, size, unit):
    return record(0, timestamp, size, b"".join(struct.pack("!I", len(n)) + n for n in unit))


def fixture():
    landscape, portrait = (320, 180), (180, 320)
    ls, land, _ = frames(landscape)
    ps, port, inband = frames(portrait)
    packets = [
        config(10, landscape, ls), picture(10, landscape, land[0]),
        config(20, portrait, ps), config(20, portrait, ps),
        picture(21, portrait, port[1]), picture(22, portrait, port[0]),
        picture(23, portrait, port[1]), picture(24, portrait, port[2]),
        picture(25, portrait, inband[4]), picture(26, portrait, port[2]),
        config(30, landscape, ls), picture(30, landscape, land[0]),
    ]
    expected = [ls + land[0], port[1], ps + port[0], port[1], ps + port[2],
                inband[4], ps + port[2], ls + land[0]]
    return b"".join(packets), expected, [landscape, portrait, landscape]


def read_units(data):
    stream = io.BytesIO(data)
    units = []
    while header := stream.read(8):
        size, count = struct.unpack("!II", header)
        au = stream.read(size)
        if len(au) != size:
            raise ValueError("Truncated video callback output")
        units.append((count, au))
    return units


def decoded_geometry(units):
    result = subprocess.run([
        "ffprobe", "-v", "error", "-f", "h264", "-show_entries", "frame=width,height",
        "-of", "json", "-",
    ], input=b"".join(units), capture_output=True, check=True)
    if result.stderr:
        raise ValueError(result.stderr.decode())
    return [(frame["width"], frame["height"]) for frame in json.loads(result.stdout)["frames"]]


def verify(command, variant, packets, expected, dimensions):
    result = subprocess.run(command, input=packets, capture_output=True, check=True, timeout=30)
    geometry = [tuple(map(int, line.split())) for line in result.stderr.splitlines()]
    units = read_units(result.stdout)
    landscape, portrait, _ = dimensions
    if variant == "upstream":
        dimensions = [landscape]
        # With this timestamp gap upstream loses the portrait parameter sets.
        expected = [unit[2:] if i in (2, 4, 6) else unit for i, unit in enumerate(expected)]
    if geometry != [(*size, 0, 0, *size) for size in dimensions]:
        raise AssertionError(f"{variant} geometry callback mismatch: {geometry}")
    for index, unit in enumerate(expected):
        wanted = (len(unit), b"".join(ANNEX_B + nal for nal in unit))
        if index >= len(units) or units[index] != wanted:
            raise AssertionError(f"{variant} video callback mismatch at AU {index}")
    if len(units) != len(expected):
        raise AssertionError(f"{variant} unexpected callback count {len(units)}")
    if variant == "patched":
        data = [au for _, au in units]
        # Skip the leading dependent picture. Then restart with only the second portrait IDR.
        if decoded_geometry(data[:1] + data[2:]) != [landscape] + [portrait] * 5 + [landscape]:
            raise AssertionError("Failed landscape to portrait to landscape decode")
        if decoded_geometry(data[4:]) != [portrait] * 3 + [landscape]:
            raise AssertionError("Failed recovery after the first rotated IDR was dropped")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, nargs="?", default=HERE / "build/download/UxPlay-566f346.tar.gz")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"), help="host C compiler executable")
    parser.add_argument("--mips-cc", help="optional MIPS little-endian cross compiler executable")
    parser.add_argument("--qemu", default="qemu-mipsel", help="QEMU executable for the MIPS test")
    args = parser.parse_args()
    if not args.source.exists():
        parser.error("supply the pinned UxPlay source directory or archive from the normal build")
    targets = [("host", args.cc, [], [])]
    if args.mips_cc:
        targets.append(("MIPS", args.mips_cc, ["-march=74kc", "-static"], [args.qemu, "-cpu", "74Kf"]))
    with tempfile.TemporaryDirectory(prefix="luxmirror-rotation-") as work:
        tmp = Path(work)
        lib = source_library(args.source.resolve(), tmp)
        variants = [("upstream", lib / MIRROR), ("patched", patched_source(lib, tmp))]
        vectors = fixture()
        for name, cc, flags, runner in targets:
            for variant, source in variants:
                driver = compile_driver(lib, source, tmp, cc, flags)
                verify([*runner, driver], variant, *vectors)
            print(f"{name} PASS: reproduced upstream loss and verified both rotations and dropped-IDR recovery")


if __name__ == "__main__":
    main()
