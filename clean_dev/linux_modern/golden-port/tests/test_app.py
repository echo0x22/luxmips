#!/usr/bin/env python3
"""End-to-end userspace validation; all inputs/output stay in a temp directory."""
import argparse
import json
import os
import pathlib
import struct
import subprocess
import tempfile
import zlib


def png(path, width=32, height=20):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    raw = b"".join(b"\0" + bytes((30, 180, 245)) * width for _ in range(height))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", width, height, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def jpeg(ac_bits=10, quant=255):
    def segment(code, payload):
        return bytes((255, code)) + struct.pack(">H", len(payload) + 2) + payload
    dc = b"\0" + bytes((1,)) + bytes(15) + b"\0"
    ac = b"\x10" + bytes((2,)) + bytes(15) + bytes((ac_bits, 0))
    bits = "00" + "1" * ac_bits + "1"
    bits += "1" * ((-len(bits)) % 8)
    entropy = bytes(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8)).replace(b"\xff", b"\xff\0")
    return b"\xff\xd8" + segment(0xdb, b"\0" + bytes((quant,)) * 64) + \
        segment(0xc0, b"\x08\0\x08\0\x08\x01\x01\x11\0") + segment(0xc4, dc + ac) + \
        segment(0xda, b"\x01\x01\0\0\x3f\0") + entropy + b"\xff\xd9"


def bmp(width=32, height=20):
    stride = (width * 3 + 3) & ~3
    pixels = (bytes((245, 180, 30)) * width + bytes(stride - width * 3)) * height
    return b"BM" + struct.pack("<IHHI", 54 + len(pixels), 0, 0, 54) + \
        struct.pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0, len(pixels), 0, 0, 0, 0) + pixels


def run(binary, prefix=()):
    with tempfile.TemporaryDirectory(prefix="vfport-app-") as temporary:
        root = pathlib.Path(temporary)
        media = root / "media"
        media.mkdir()
        png(media / "01-photo.PNG")
        (media / "02-notes.txt").write_text("Projector local text viewer\nSecond line\n")
        (media / "03-video.mp4").write_bytes(b"not a supported decoder fixture")
        settings = root / "settings"
        script = root / "input"
        output = root / "frame.ppm"

        def invoke(actions):
            script.write_text("\n".join(actions) + "\n")
            result = subprocess.run([*prefix, str(binary), "--headless", "--media-root", str(media),
                                     "--settings", str(settings), "--script", str(script),
                                     "--screenshot", str(output)], capture_output=True, text=True,
                                    env=os.environ | {"UBSAN_OPTIONS": "halt_on_error=1"})
            assert result.returncode == 0, result.stderr
            return json.loads(result.stdout.strip().splitlines()[-1])

        state = invoke(["enter", "enter"])
        assert state["screen"] == "photo", state
        assert output.read_bytes().startswith(b"P6\n1280 720\n255\n")
        assert len(output.read_bytes()) == len(b"P6\n1280 720\n255\n") + 1280 * 720 * 3
        assert bytes((30, 180, 245)) in output.read_bytes()
        state = invoke(["enter", "down", "enter"])
        assert state["screen"] == "text", state
        state = invoke(["enter", "down", "down", "enter"])
        assert state["screen"] == "browser" and "unavailable" in state["message"].lower(), state
        state = invoke(["menu", "right", "back"])
        assert state["volume"] == 21 and settings.stat().st_mode & 0o777 == 0o600, state
        state = invoke([])
        assert state["volume"] == 21, state
        for width, height in ((2047, 16), (2048, 16), (16, 2048), (4096, 16)):
            png(media / "01-photo.PNG", width, height)
            state = invoke(["enter", "enter"])
            assert state["screen"] == "photo", (width, height, state)
            assert bytes((30, 180, 245)) in output.read_bytes(), (width, height, "photo vanished at LVGL width boundary")
        for contents in (bmp(), bmp(2048, 16), jpeg(1, 1), jpeg(10, 255)):
            (media / "01-photo.PNG").write_bytes(contents)
            state = invoke(["enter", "enter"])
            assert state["screen"] == "photo", state
        for category in (11, 15):
            (media / "01-photo.PNG").write_bytes(jpeg(category, 255))
            state = invoke(["enter", "enter"])
            assert state["screen"] == "browser" and state["message"], state
        # Rejected data never appears as a successful photo.
        (media / "01-photo.PNG").write_bytes(b"\x89PNG\r\n\x1a\n" + b"\0" * 32)
        state = invoke(["enter", "enter"])
        assert state["screen"] == "browser" and state["message"], state
        script.write_text("menu\nright\nquit\n")
        failed = subprocess.run([*prefix, str(binary), "--headless", "--media-root", str(media),
                                 "--settings", str(root / "missing-directory" / "settings"),
                                 "--script", str(script)], capture_output=True, text=True)
        assert failed.returncode != 0, "Failed settings save must make the command fail"
        assert json.loads(failed.stdout.strip().splitlines()[-1])["message"], failed.stdout
        fifo = root / "input-events"
        os.mkfifo(fifo)
        keep_open = os.open(fifo, os.O_RDWR | os.O_NONBLOCK)
        try:
            piped = subprocess.run([*prefix, str(binary), "--headless", "--media-root", str(media),
                                    "--settings", str(settings), "--input", str(fifo)],
                                   input="menu\nright\nquit\n", capture_output=True, text=True, timeout=3, check=True)
            assert json.loads(piped.stdout.strip().splitlines()[-1])["volume"] == 22
        finally:
            os.close(keep_open)
        print("application: photo/text/browser, unavailable video, settings persistence and corrupt image passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=pathlib.Path)
    parser.add_argument("--qemu", type=pathlib.Path)
    args = parser.parse_args()
    run(args.binary.resolve(), (str(args.qemu),) if args.qemu else ())
