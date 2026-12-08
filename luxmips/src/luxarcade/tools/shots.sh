#!/bin/sh
# luxarcade screens on the laptop: tools/shots.sh OUTDIR [png]. Each game is played by a key script
# (fixed random numbers, Russian texts) and its screens written as PPM (PNG with ImageMagick).
set -eu
cd "$(dirname "$0")/.."
out=$1
mkdir -p "$out/data"
run() {
	LUXARCADE_DATA="$out/data" LUXARCADE_SEED=11 LUXARCADE_LANG=$2 LUXARCADE_KEYS="$3" ./luxarcade-host "$1" > /dev/null
}
run blocks ru "sleep:1200,left*3,up,sleep:600,right*3,ok,up,sleep:30,shot:$out/blocks-play,alt,shot:$out/blocks-pause,quit"
run blocks en "sleep:500,up*40,sleep:4000,shot:$out/blocks-over,quit"
run mines ru "sleep:300,ok,sleep:1500,left*2,shot:$out/mines-play,quit"
run mines en "sleep:300,back,down*2,right*2,ok,sleep:300,ok,sleep:1500,shot:$out/mines-hard,quit"
run snake ru "sleep:1200,down,sleep:700,shot:$out/snake-play,sleep:9000,shot:$out/snake-over,quit"
n=$(ls "$out"/*.ppm | wc -l)
[ "$n" -eq 7 ] || { echo "shots: $n of 7 screens"; exit 1; }
if [ "${2:-}" = png ]; then
	for f in "$out"/*.ppm; do magick "$f" "${f%.ppm}.png" && rm "$f"; done
fi
echo "shots: 7 screens in $out"
