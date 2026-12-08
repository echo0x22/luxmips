#!/bin/sh
# luxchess: the screens of tools/ui_shots.sh's language part in every language LuxMenu offers, as
# PNG files for a translation review (texts render, fit, Arabic reads right to left).
#   tools/lang_shots.sh OUTDIR [./luxchess-host]
set -eu
out=$1
bin=${2:-./luxchess-host}
here=$(cd "$(dirname "$0")/.." && pwd)
langs=$(python3 "$here/../../tools/luxi18n.py" langs | cut -d' ' -f1)
UI_SHOTS_ONLY_LANGS=1 UI_SHOTS_LANGS="$langs" "$here/tools/ui_shots.sh" "$out" "$bin" >/dev/null
python3 -I -c '
import glob, os, sys
from PIL import Image
for p in sorted(glob.glob(os.path.join(sys.argv[1], "*.ppm"))):
    Image.open(p).save(p[:-4] + ".png")
    os.unlink(p)
' "$out"
ls "$out"/*.png | wc -l
