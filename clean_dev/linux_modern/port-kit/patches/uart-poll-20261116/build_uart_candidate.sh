#!/usr/bin/env bash
# Host-only reproduction. No mount, deployment, UART, or network operations.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
LM="$(cd "$HERE/../../.." && pwd)"
KSRC="$LM/worktrees/linux-audio-candidate"
BASE="$LM/artifacts/linux-mainline-audio1-r3"
STAGING="${STAGING:-$LM/artifacts/linux-mainline-audio1-uart1-r1.incomplete}"
FINAL="${FINAL:-$LM/artifacts/linux-mainline-audio1-uart1-r1}"
if [ "$#" -ne 2 ]; then
    echo "usage: $0 reviewed-newrelease-vf-audio-probe SHA256" >&2
    exit 2
fi
[ ! -e "$STAGING" ] && [ ! -e "$FINAL" ] || {
    echo "Choose new STAGING and FINAL; existing release/build is never overwritten" >&2
    exit 1
}
python3 - "$KSRC" "$BASE" <<'PY'
from pathlib import Path
import hashlib, subprocess, sys
kernel, base = map(Path, sys.argv[1:])
assert hashlib.sha256((base/'manifest.json').read_bytes()).hexdigest() == '2ef68d3165720a7e3f341e6f083fa7bc2882b6b6b1d91232d38d44aa49db84eb'
assert subprocess.check_output(['git','-C',str(kernel),'rev-parse','HEAD'],text=True).strip() == '8ca22b6e7376662fed72d038df109a34b5ec0b3c'
allowed = {'drivers/tty/serial/8250/8250_of.c'}
changed = set(subprocess.check_output(['git','-C',str(kernel),'diff','--name-only'],text=True).splitlines())
assert changed <= allowed, changed
uart_source = hashlib.sha256((kernel/'drivers/tty/serial/8250/8250_of.c').read_bytes()).hexdigest()
assert uart_source in {
    '27b1d19f677b13a1518ac22265b4476a21151688cfa4d49052a654f5f7f2c49d',
    'a12f9f7e24fcb1f3f813a0db470789c84db31e36a604e0aecb2725ad18db98cd',
}, 'unexpected UART source changes'
config = (kernel/'.config').read_text().replace('CONFIG_LOCALVERSION="-vf320-audio1-uart1"', 'CONFIG_LOCALVERSION="-vf320-audio1"')
assert config == (base/'config').read_text(), 'unexpected config change'
PY
PATCH="$HERE/0001-8250-of-d3100-uart0-polled-tx.patch"
if ! git -C "$KSRC" apply --reverse --check "$PATCH" 2>/dev/null; then
    git -C "$KSRC" apply --check "$PATCH"
    git -C "$KSRC" apply "$PATCH"
fi
"$KSRC/scripts/config" --file "$KSRC/.config" --set-str LOCALVERSION -vf320-audio1-uart1
mkdir -p "$LM/audio-port/build/uart1"
cat "$BASE/board.dts" "$HERE/vf320-uart-poll.dtsi" > "$LM/audio-port/build/uart1/board-uart1.dts"
export ARCH=mips CROSS_COMPILE=mipsel-linux- LOCALVERSION= JOBS=2
export KSRC TC_BIN="$LM/toolchain-7x/bin"
export DTS="$LM/audio-port/build/uart1/board-uart1.dts"
export WIFI_SRC="$LM/audio-port/build/rtl8733bu-audio1"
export TEMPLATE="$BASE/vmlinux.uImage" OUT="$STAGING"
"$LM/port-kit/build-mainline.sh"
python3 "$HERE/package_uart_candidate.py" --staging "$STAGING" --out "$FINAL" \
    --probe "$1" --probe-sha256 "$2"
