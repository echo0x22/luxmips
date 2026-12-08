#!/bin/sh
# luxspd: SPD's assets for the projector.  usage: mkassets.sh SPD_ASSETS_DIR OUT_DIR
#  - images, fonts, texts: as they are (messages without ja/ko/zh: their fonts are not installed)
#  - sound effects: MP3 -> WAV, mu-law 8-bit mono 22050 Hz (no MP3 decoder on the device;
#    mu-law keeps 13-bit range in a byte: 63 s of effects = 1.4 MB in memory)
#  - music: Ogg Vorbis 44.1 kHz stereo -> mono 22050 Hz Vorbis q0 (Tremor decodes it while
#    playing; a quarter of the samples)
set -e
src=$1
out=$2
rm -rf "$out"
mkdir -p "$out"
cp -r "$src/effects" "$src/environment" "$src/fonts" "$src/gdx" "$src/interfaces" "$src/splashes" \
	"$src/sprites" "$src/messages" "$out/"
find "$out/messages" -name '*_ja.properties' -o -name '*_ko.properties' -o -name '*_zh*.properties' | xargs rm -f
# the big pictures (splashes/: title background layers, hero and region art) are drawn at 0.4x or
# less: half size is invisible at the projector's 320x180 picture and saves ~3/4 of their memory
# (the title's layers: 12 -> 3 MiB). The trailer tells the loader (ls_stubs.c) to report the
# original size to the game.
python3 -I - "$out/splashes" <<'PY'
import os, sys
from PIL import Image
for d, _, files in os.walk(sys.argv[1]):
    for f in files:
        p = os.path.join(d, f)
        if not f.endswith((".png", ".jpg")):
            continue
        im = Image.open(p)
        im.load()
        w, h = im.size
        if w % 2 or h % 2:
            continue
        if f.endswith(".png"):
            # pixel-art layers with a palette: averaged in RGBA (a palette image would be
            # resized nearest-neighbour), which also calms their shimmer while they scroll
            small = im.convert("RGBA").resize((w // 2, h // 2), Image.BOX)
            small.save(p, optimize=True)
        else:
            small = im.convert("RGB").resize((w // 2, h // 2), Image.LANCZOS)
            small.save(p, quality=92)
        with open(p, "ab") as o:
            o.write(b"LXSPDSC2")
PY
mkdir -p "$out/sounds" "$out/music"
for f in "$src"/sounds/*.mp3; do
	b=$(basename "$f" .mp3)
	ffmpeg -nostdin -v error -i "$f" -ac 1 -ar 22050 -c:a pcm_mulaw "$out/sounds/$b.wav"
done
for f in "$src"/music/*.ogg; do
	b=$(basename "$f")
	ffmpeg -nostdin -v error -i "$f" -ac 1 -ar 22050 -c:a libvorbis -q:a 0 "$out/music/$b"
done
echo "assets: $(du -sh "$out" | cut -f1) ($(du -sh "$out/sounds" | cut -f1) sounds, $(du -sh "$out/music" | cut -f1) music)"
