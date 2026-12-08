#!/usr/bin/env python3
"""Generate a deterministic VF320 framebuffer-ready LuxMIPS splash asset.

Pillow is required only on the build host.  The target needs plain BusyBox gzip
and the static MIPS luxfb binary; no Python, compositor or bundled font files.
"""
from __future__ import annotations
import argparse
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont, ImageFilter

W, H = 1280, 720
# Font notice: what this writes embeds glyphs of the fonts below; a binary or image built from it carries licenses/ (FONTS.md).
FONT_BOLD = "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"
FONT_REG = "/usr/share/fonts/TTF/DejaVuSans.ttf"
FONT_MONO = "/usr/share/fonts/TTF/DejaVuSansMono.ttf"

def font(size: int, kind: str = "regular"):
    path = {"regular": FONT_REG, "bold": FONT_BOLD, "mono": FONT_MONO}[kind]
    return ImageFont.truetype(path, size)

def splash():
    im = Image.new("RGB", (W,H))
    pix = im.load()
    for y in range(H):
        for x in range(W):
            wave = (x * 7 // W) + (y * 4 // H)
            pix[x,y] = (9 + wave, 15 + wave, 27 + wave)
    d = ImageDraw.Draw(im, "RGBA")
    aqua = (108, 241, 222, 255)
    ink = (225, 239, 245, 255)
    muted = (132, 157, 174, 255)
    faint = (92, 128, 155, 100)

    for x in range(24, W, 48):
        d.line((x, 0, x, H), fill=(43,71,86,30), width=1)
    for y in range(24, H, 48):
        d.line((0, y, W, y), fill=(43,71,86,30), width=1)

    d.rounded_rectangle((44, 36, 1236, 684), radius=25, fill=(19, 30, 47, 228),
                        outline=(59, 85, 104, 165), width=2)
    d.rounded_rectangle((62, 54, 1218, 666), radius=21, outline=(45, 69, 90, 110), width=1)
    d.line((90, 130, 1190, 130), fill=(67, 94, 113, 155), width=1)

    d.rounded_rectangle((92, 86, 111, 105), radius=5, fill=aqua)
    d.rectangle((99, 93, 104, 98), fill=(16, 31, 42))
    d.text((125, 82), "VF320  /  RESEARCH PLATFORM", font=font(18, "mono"), fill=ink)
    d.text((1043, 84), "BUILD 2026.10", font=font(15,"mono"), fill=muted)
    d.text((93, 150), "LUXMIPS", font=font(78,"bold"), fill=ink)
    d.ellipse((483, 211, 500, 228), fill=aqua)
    d.text((95, 251), "ROLLING  /  EDGE OPERATING SYSTEM", font=font(20,"mono"), fill=aqua)
    d.text((96, 310), "Linux 7.2.9", font=font(37,"bold"), fill=ink)
    d.text((96, 362), "MIPS32  -  HiChip D3100  -  USB/f2fs", font=font(17,"mono"), fill=muted)

    d.rounded_rectangle((89, 420, 676, 568), radius=17,
                        fill=(27, 44, 61, 255), outline=(63, 97, 108, 172), width=2)
    metrics = [
        (114, "CPU CLOCK", "1008 MHz"),
        (323, "DISPLAY", "1280 x 720"),
        (530, "PLATFORM", "MIPS32"),
    ]
    for x, label, value in metrics:
        d.text((x, 446), label, font=font(13,"mono"), fill=muted)
        d.text((x, 478), value, font=font(22,"bold"), fill=ink)
    for x in (304, 510):
        d.line((x, 445, x, 539), fill=(77,112,125,130), width=1)

    d.text((94, 601), "PRISM PACKAGES    /    SSH REMOTE MAINTENANCE", 
           font=font(15,"mono"), fill=(158,189,204))
    d.ellipse((96, 641, 107, 652), fill=aqua)
    d.text((118, 638), "LuxMIPS userland available over the network", 
           font=font(14,"regular"), fill=muted)

    x1,y1,x2,y2 = 717,164,1195,570
    d.rounded_rectangle((x1,y1,x2,y2),radius=21,
                        fill=(24,40,59,247),outline=(57,101,121,190),width=2)
    d.text((751, 195), "THESEUS", font=font(36,"bold"), fill=ink)
    d.text((753, 241), "EDGE TOPOLOGY  /  RESEARCH", font=font(15,"mono"), fill=aqua)

    coords=[(799,345),(909,411),(1103,348),(1036,504)]
    edges=[(0,1),(1,2),(1,3),(2,3)]
    for i,j in edges:
        a,b=coords[i],coords[j]
        d.line((a[0],a[1],b[0],b[1]), fill=(64,196,179,105),width=3)
    for i,(x,y) in enumerate(coords):
        radius=19 if i!=1 else 28
        d.ellipse((x-radius-7,y-radius-7,x+radius+7,y+radius+7),
                  outline=(51,105,120,180),width=1)
        d.ellipse((x-radius,y-radius,x+radius,y+radius),
                  fill=(35,82,94,255),outline=aqua,width=2)
        d.ellipse((x-5,y-5,x+5,y+5),fill=aqua)
    d.text((747,378),"VF320",font=font(13,"mono"),fill=muted)
    d.text((895,463),"EDGE",font=font(13,"mono"),fill=muted)
    d.text((1042,382),"HOST",font=font(13,"mono"),fill=muted)
    d.text((998,540),"GRAPH",font=font(13,"mono"),fill=muted)

    d.line((751,579,1157,579),fill=(67,99,115,155),width=1)
    d.text((753,593),"Local node  +  remote compute  +  caching",
           font=font(15,"mono"),fill=(169,196,205))
    return im

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("--raw",type=Path,required=True)
    ap.add_argument("--preview",type=Path,required=True)
    opts=ap.parse_args()
    im=splash()
    opts.raw.parent.mkdir(parents=True,exist_ok=True)
    opts.preview.parent.mkdir(parents=True,exist_ok=True)
    im.save(opts.preview,optimize=True)
    # This VF320 display maps fbdev Y coordinates upside-down (without
    # horizontal reflection). Keep the preview upright; invert only rows of
    # the raw BGRA resource so the physically projected image is upright.
    opts.raw.write_bytes(im.transpose(Image.Transpose.FLIP_TOP_BOTTOM).convert("RGBA").tobytes("raw","BGRA"))
    assert opts.raw.stat().st_size == W*H*4
    print(f"{opts.preview}: {opts.preview.stat().st_size} bytes")
    print(f"{opts.raw}: {opts.raw.stat().st_size} bytes (BGRA8888)")

if __name__ == "__main__":
    main()
