#!/usr/bin/env python3
"""README pictures drawn as SVG: the LuxMIPS stack and the logo, each in a dark and a light variant.

    luxmips/tools/design/readme_diagram.py OUTDIR

Writes stack-, logo-, specs- and speed-{dark,light}.svg and icon-*.svg (one colour, both themes). Plain SVG (no fonts embedded, no
scripts) so GitHub shows it inline; the README picks the variant with <picture> and prefers-color-scheme.
"""
import sys
from pathlib import Path

FONT = "Inter, 'Segoe UI', 'Helvetica Neue', Arial, sans-serif"
MONO = "'JetBrains Mono', 'SFMono-Regular', Consolas, monospace"
RAYS = ["#ff6b6b", "#ffb347", "#7ee08a", "#5fb6ff", "#b48cff"]  # the menu's five rays

THEMES = {
    "dark": dict(text="#f2ece4", dim="#a59c92", card="#1d1a22", edge="#3a3440", ring="#f0b45a", line="#5a5262"),
    "light": dict(text="#1f1b24", dim="#6b6470", card="#f7f4ef", edge="#ddd6cc", ring="#c98a2b", line="#b8b0a6"),
}

# layers from the wall down to the chip: (title, subtitle, chips, accent)
LAYERS = [
    ("LuxMIPS", "the distribution|everything on the wall",
     ["LuxMenu · 60 Hz", "Video & music", "Screen Mirroring", "Wireless display", "Video from apps",
      "Games & emulators", "Phone remote", "Terminal", "Browser"], RAYS[3]),
    ("Linux 7.4", "mainline kernel|with the VF320 port",
     ["Display & video plane", "H.264 decoder", "Sound + speaker DSP", "USB & stick guard", "Wi-Fi 8733BU",
      "HDMI input", "IR remote", "Second CPU"], RAYS[4]),
    ("OmniBoot", "open bootloader|in SPI flash",
     ["Boot chime & logo", "Safe boot", "Updates from the stick", "Clean-room drivers"], RAYS[1]),
    ("VF320", "HiChip D3100 · MIPS 74Kc|~1 GHz · 128 MB DDR3",
     ["720p panel", "one speaker", "USB", "Wi-Fi + Bluetooth", "HDMI in"], RAYS[0]),
]


try:
    from PIL import ImageFont
    _FONTS = {}

    def textw(s, size, weight="Regular"):
        """Width of s in Inter (the SVG's first font); a fallback font is close enough."""
        key = (size, weight)
        if key not in _FONTS:
            f = ImageFont.truetype("/usr/share/fonts/inter/InterVariable.ttf", size)
            f.set_variation_by_name(weight)
            _FONTS[key] = f
        return _FONTS[key].getlength(s)
except (ImportError, OSError):
    def textw(s, size, weight="Regular"):
        return len(s) * size * (0.6 if weight == "Regular" else 0.64)


def esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def chip_width(text):
    return 24 + textw(text, 13)


def stack(theme):
    t = THEMES[theme]
    w, pad, row_h, gap, left = 1200, 24, 112, 18, 290
    h = pad * 2 + len(LAYERS) * row_h + (len(LAYERS) - 1) * gap
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" '
           f'font-family="{FONT}">']
    out.append("<defs>")
    for i, (_, _, _, accent) in enumerate(LAYERS):
        out.append(f'<linearGradient id="g{i}" x1="0" x2="1"><stop offset="0" stop-color="{accent}" '
                   f'stop-opacity="0.28"/><stop offset="0.45" stop-color="{accent}" stop-opacity="0.06"/>'
                   f'<stop offset="1" stop-color="{accent}" stop-opacity="0"/></linearGradient>')
    out.append("</defs>")
    for i, (title, sub, chips, accent) in enumerate(LAYERS):
        y = pad + i * (row_h + gap)
        out.append(f'<rect x="{pad}" y="{y}" width="{w - 2 * pad}" height="{row_h}" rx="18" fill="{t["card"]}" '
                   f'stroke="{t["edge"]}"/>')
        out.append(f'<rect x="{pad}" y="{y}" width="{w - 2 * pad}" height="{row_h}" rx="18" fill="url(#g{i})"/>')
        out.append(f'<rect x="{pad}" y="{y + 22}" width="5" height="{row_h - 44}" rx="2.5" fill="{accent}"/>')
        out.append(f'<text x="{pad + 26}" y="{y + 48}" font-size="24" font-weight="700" fill="{t["text"]}">'
                   f'{esc(title)}</text>')
        for k, part in enumerate(sub.split("|")):
            out.append(f'<text x="{pad + 26}" y="{y + 72 + 17 * k}" font-size="13" fill="{t["dim"]}">{esc(part)}</text>')
        lines, x = 1, left
        for c in chips:  # rows needed, to centre the chips in the card
            if x + chip_width(c) > w - pad - 20:
                lines, x = lines + 1, left
            x += chip_width(c) + 10
        x, cy = left, y + (row_h - (lines * 34 - 8)) // 2
        for c in chips:
            cw = chip_width(c)
            if x + cw > w - pad - 20:
                x, cy = left, cy + 34
            out.append(f'<rect x="{x:.0f}" y="{cy}" width="{cw:.0f}" height="26" rx="13" fill="none" '
                       f'stroke="{accent}" stroke-opacity="0.75"/>')
            out.append(f'<text x="{x + cw / 2:.0f}" y="{cy + 17.5}" font-size="13" text-anchor="middle" '
                       f'fill="{t["text"]}">{esc(c)}</text>')
            x += cw + 10
    out.append("</svg>")
    return "\n".join(out) + "\n"


def logo(theme):
    """The menu's lens: a ring on a line with five rays, then the word mark (lux bold, mips light)."""
    t = THEMES[theme]
    w, h, cx, cy = 560, 140, 120, 70
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" '
           f'font-family="{FONT}">', "<defs>"]
    for i, c in enumerate(RAYS):
        out.append(f'<linearGradient id="r{i}" x1="0" x2="1"><stop offset="0" stop-color="{c}" stop-opacity="0.95"/>'
                   f'<stop offset="1" stop-color="{c}" stop-opacity="0"/></linearGradient>')
    out.append(f'<radialGradient id="glow"><stop offset="0" stop-color="{t["ring"]}" stop-opacity="0.45"/>'
               f'<stop offset="1" stop-color="{t["ring"]}" stop-opacity="0"/></radialGradient>')
    out.append("</defs>")
    out.append(f'<circle cx="{cx}" cy="{cy}" r="58" fill="url(#glow)"/>')
    for i in range(len(RAYS)):
        dy = (i - 2) * 15
        out.append(f'<path d="M {cx + 18} {cy} L {cx + 112} {cy + dy * 2.2 - 4} L {cx + 112} {cy + dy * 2.2 + 4} Z" '
                   f'fill="url(#r{i})"/>')
    out.append(f'<line x1="8" y1="{cy}" x2="{cx - 24}" y2="{cy}" stroke="{t["line"]}" stroke-width="3" '
               f'stroke-linecap="round"/>')
    out.append(f'<circle cx="{cx}" cy="{cy}" r="22" fill="none" stroke="{t["ring"]}" stroke-width="5"/>')
    out.append(f'<circle cx="{cx}" cy="{cy}" r="4" fill="{t["ring"]}"/>')
    out.append(f'<text x="{cx + 128}" y="{cy + 22}" font-size="64" fill="{t["text"]}" letter-spacing="-1">'
               f'<tspan font-weight="800">lux</tspan><tspan font-weight="300">mips</tspan></text>')
    out.append("</svg>")
    return "\n".join(out) + "\n"


# ---------------------------------------------------------------- icons (one colour, both themes)
ICONS = {  # name: (accent, SVG body on a 48x48 grid, stroke drawn by the wrapper)
    "menu": (RAYS[1], '<circle cx="15" cy="24" r="7"/><circle cx="15" cy="24" r="1.6" fill="currentColor"/>'
             '<path d="M22 24 L42 12 M22 24 L43 20 M22 24 L43 28 M22 24 L42 36 M3 24 H8"/>'),
    "cast": (RAYS[3], '<path d="M8 32 V14 a3 3 0 0 1 3 -3 H39 a3 3 0 0 1 3 3 V35 a3 3 0 0 1 -3 3 H27"/>'
             '<path d="M8 38 h0.01 M8 32 a6 6 0 0 1 6 6 M8 26 a12 12 0 0 1 12 12"/>'),
    "video": (RAYS[0], '<rect x="6" y="10" width="36" height="28" rx="5"/><path d="M21 18 L30 24 L21 30 Z"/>'),
    "sound": (RAYS[2], '<path d="M8 19 H14 L23 11 V37 L14 29 H8 Z"/><path d="M29 18 a8 8 0 0 1 0 12 M34 13 a15 15 0 0 1 0 22"/>'),
    "phone": (RAYS[4], '<rect x="14" y="5" width="20" height="38" rx="4.5"/><circle cx="24" cy="23" r="5.5"/>'
              '<path d="M21 37 H27"/>'),
    "games": (RAYS[1], '<path d="M15 15 H33 a9 9 0 0 1 9 9 V28 a6 6 0 0 1 -11 3 L29 29 H19 L17 31 a6 6 0 0 1 -11 -3 V24 a9 9 0 0 1 9 -9 Z"/>'
              '<path d="M15 20 V27 M11.5 23.5 H18.5"/><circle cx="31" cy="21.5" r="1.4" fill="currentColor"/>'
              '<circle cx="35" cy="25.5" r="1.4" fill="currentColor"/>'),
    "shield": (RAYS[2], '<path d="M24 5 L39 11 V23 c0 9 -6.5 16 -15 20 c-8.5 -4 -15 -11 -15 -20 V11 Z"/><path d="M17 24 L22 29 L31 19"/>'),
    "terminal": (RAYS[3], '<rect x="6" y="9" width="36" height="30" rx="5"/><path d="M13 19 L19 24 L13 29 M23 30 H33"/>'),
}


def icon(name):
    color, body = ICONS[name]
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 60 48" width="60" height="48" '  # room on the right: README floats it left of text
            f'fill="none" stroke="{color}" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round" '
            f'color="{color}">{body}</svg>\n')


# ---------------------------------------------------------------- spec strip under the logo
SPECS = [("Linux", "7.4-rc5"), ("CPU", "MIPS32 74Kc · ~1 GHz"), ("RAM", "128 MiB"), ("GPU", "none"),
         ("UI", "26 languages"), ("Licence", "GPL-2.0")]


def specs(theme):
    t = THEMES[theme]
    x, h, parts = 2, 34, []
    for i, (k, v) in enumerate(SPECS):
        kw, vw = 30 + textw(k, 12.5), 16 + textw(v, 12.5, "SemiBold")
        c = RAYS[i % len(RAYS)]
        parts.append(f'<rect x="{x}" y="2" width="{kw + vw:.0f}" height="{h - 4}" rx="{(h - 4) / 2}" fill="{t["card"]}" '
                     f'stroke="{t["edge"]}"/>')
        parts.append(f'<circle cx="{x + 13}" cy="{h / 2}" r="3.2" fill="{c}"/>')
        parts.append(f'<text x="{x + 22}" y="{h / 2 + 4.5}" font-size="12.5" fill="{t["dim"]}">{esc(k)}</text>')
        parts.append(f'<text x="{x + kw:.0f}" y="{h / 2 + 4.5}" font-size="12.5" font-weight="600" '
                     f'fill="{t["text"]}">{esc(v)}</text>')
        x += kw + vw + 18
    w = x - 16
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w:.0f} {h}" width="{w:.0f}" height="{h}" '
            f'font-family="{FONT}">' + "".join(parts) + "</svg>\n")


# ---------------------------------------------------------------- speed chart: unpaced fps vs the rate played at
SPEED = [  # name, unpaced fps measured on the VF320, rate the game is played at
    ("Game Boy / Color", 213, 60), ("Super Nintendo", 133, 60), ("Game Boy Advance", 133, 60),
    ("Mega Drive", 133, 60), ("DOOM", 140, 35), ("NES", 83, 60),
]


def speed(theme):
    t = THEMES[theme]
    w, top, row, left, right, top_fps = 900, 44, 40, 190, 70, 240
    h = top + row * len(SPEED) + 34
    span = w - left - right
    sx = lambda v: left + span * v / top_fps
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" font-family="{FONT}">',
         "<defs>"]
    for i in range(len(SPEED)):
        c = RAYS[i % len(RAYS)]
        o.append(f'<linearGradient id="b{i}" x1="0" x2="1"><stop offset="0" stop-color="{c}" stop-opacity="0.35"/>'
                 f'<stop offset="1" stop-color="{c}" stop-opacity="0.95"/></linearGradient>')
    o.append("</defs>")
    o.append(f'<text x="0" y="18" font-size="14" font-weight="700" fill="{t["text"]}">Speed on the projector</text>')
    o.append(f'<text x="0" y="36" font-size="12" fill="{t["dim"]}">frames per second when not held back; '
             f'the tick is the rate the game is played at</text>')
    for v in (0, 60, 120, 180, 240):
        x = sx(v)
        o.append(f'<line x1="{x:.1f}" y1="{top}" x2="{x:.1f}" y2="{h - 28}" stroke="{t["edge"]}" stroke-dasharray="2 4"/>')
        o.append(f'<text x="{x:.1f}" y="{h - 10}" font-size="11" text-anchor="middle" fill="{t["dim"]}">{v}</text>')
    for i, (name, fps, rate) in enumerate(SPEED):
        y = top + i * row + 8
        o.append(f'<text x="{left - 14}" y="{y + 16}" font-size="13" text-anchor="end" fill="{t["text"]}">{esc(name)}</text>')
        o.append(f'<rect x="{left}" y="{y}" width="{sx(fps) - left:.1f}" height="22" rx="11" fill="url(#b{i})"/>')
        o.append(f'<line x1="{sx(rate):.1f}" y1="{y - 4}" x2="{sx(rate):.1f}" y2="{y + 26}" stroke="{t["text"]}" '
                 f'stroke-width="2.5" stroke-linecap="round"/>')
        o.append(f'<text x="{sx(fps) + 8:.1f}" y="{y + 16}" font-size="13" font-weight="700" fill="{t["text"]}">{fps}'
                 f'<tspan font-weight="400" fill="{t["dim"]}">&#160;/ {rate}</tspan></text>')
    o.append("</svg>")
    return "\n".join(o) + "\n"


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    for theme in THEMES:
        (out / f"stack-{theme}.svg").write_text(stack(theme))
        (out / f"logo-{theme}.svg").write_text(logo(theme))
        (out / f"specs-{theme}.svg").write_text(specs(theme))
        (out / f"speed-{theme}.svg").write_text(speed(theme))
    for name in ICONS:
        (out / f"icon-{name}.svg").write_text(icon(name))


if __name__ == "__main__":
    main()
