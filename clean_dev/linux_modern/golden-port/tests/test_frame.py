#!/usr/bin/env python3
"""Run the real offline preview CLI; never open a video/framebuffer device."""
import argparse
import json
import pathlib
import stat
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=pathlib.Path)
    parser.add_argument("--qemu")
    args = parser.parse_args()
    executable = ([args.qemu] if args.qemu else []) + [str(args.binary.resolve())]
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        source, output = root / "frame.raw", root / "frame.ppm"
        source.write_bytes(bytes([16, 128, 235, 128, 235, 128, 16, 128]))
        options = ["--input", str(source), "--output", str(output), "--width", "2", "--height", "2", "--stride", "4",
                   "--format", "yuyv", "--colorspace", "709", "--output-width", "2", "--output-height", "2"]
        def run(extra=(), good=False, modified=None):
            result = subprocess.run(executable + (options if modified is None else modified) + list(extra),
                                    capture_output=True, text=True, timeout=20)
            assert (result.returncode == 0) == good, (result.returncode, result.stderr)
            return result
        result = run(good=True)
        state = json.loads(result.stdout)
        assert state["software_preview"] and not state["device_io"]
        assert state["source_encoding"] == 2 and state["source_quantization"] == 2
        expected = b"P6\n2 2\n255\n" + bytes([0,0,0,255,255,255,255,255,255,0,0,0])
        assert output.read_bytes() == expected
        assert stat.S_IMODE(output.stat().st_mode) == 0o600
        run(); assert output.read_bytes() == expected  # No overwrite.
        output.unlink()
        source.write_bytes(source.read_bytes()[:-1]); run(); assert not output.exists()
        source.write_bytes(bytes(8)); run(["--colorspace", "unknown"]); assert not output.exists()
        run(["--stride", "3"]); assert not output.exists()
        run(["--width", "4294967295"]); assert not output.exists()
        run(["--format", "mjpeg"]); assert not output.exists()
        link = root / "symlink.raw"; link.symlink_to(source)
        run(["--input", str(link)]); assert not output.exists()
        fifo = root / "fifo.raw"
        import os
        os.mkfifo(fifo)
        run(["--input", str(fifo)]); assert not output.exists()
        source.write_bytes(bytes([0x33,0x22,0x11,0,0xcc,0xbb,0xaa,0]))
        run(["--format", "bgr32", "--height", "1", "--stride", "8", "--colorspace", "srgb", "--output-height", "1"], good=True)
        assert output.read_bytes() == b"P6\n2 1\n255\n" + bytes([0x11,0x22,0x33,0xaa,0xbb,0xcc])
        output.unlink()
        width,height = 66,35
        raw = bytearray(width*height*2)
        def y_value(x,y): return (x*17+y*31) % 256
        def uv_value(x,y): return (x*23+y*13) % 256
        for y in range(height):
            for x in range(0,width,2):
                at = (y*width+x)*2
                raw[at:at+4] = bytes((y_value(x,y),uv_value(x,y),y_value(x+1,y),uv_value(x+1,y)))
        source.write_bytes(raw)
        run(["--width",str(width),"--height",str(height),"--stride",str(width*2),
             "--output-width","83","--output-height","47"],good=True)
        reference = output.read_bytes(); output.unlink()
        for tile_width,tile_height in ((32,16),(16,32)):
            tiled_options = list(options)
            at = tiled_options.index("--stride"); del tiled_options[at:at+2]
            tiled_options += ["--width",str(width),"--height",str(height),"--output-width","83","--output-height","47",
                              "--format",f"tile422-{tile_width}x{tile_height}"]
            planes = []
            for component in (y_value,uv_value):
                plane = bytearray()
                for by in range(0,height,tile_height):
                    for bx in range(0,width,tile_width):
                        for row in range(tile_height):
                            logical_row = row if tile_width == 32 else (row//4)*4+(0,2,1,3)[row%4]
                            plane += bytes(component(bx+x,by+logical_row) for x in range(tile_width))
                planes.append(plane)
            raw = planes[0]+planes[1]
            source.write_bytes(raw)
            result = run(modified=tiled_options,good=True)
            assert json.loads(result.stdout)["source_layout"] == f"tile422-{tile_width}x{tile_height}"
            assert output.read_bytes() == reference; output.unlink()
            run(["--stride","96"],modified=tiled_options); assert not output.exists()
            source.write_bytes(raw[:-1]); run(modified=tiled_options); assert not output.exists()
            source.write_bytes(raw+b"\0"); run(modified=tiled_options); assert not output.exists()
    print("frame CLI: linear/tiled exact previews, metadata, extents, no overwrite and regular-file-only input passed")


if __name__ == "__main__":
    main()
