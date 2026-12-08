#!/bin/bash
# tools/qemu-batch.sh OUTDIR name=URL...  every page with and without the ad blocker, in parallel,
# then one summary line each (tools/qemu-page.py does the work)
set -u
HERE=$(cd "$(dirname "$0")/.." && pwd)
O=$1; shift
mkdir -p "$O"
for spec in "$@"; do
	n=${spec%%=*} u=${spec#*=}
	( python3 -I "$HERE/tools/qemu-page.py" --qcount "$u" "$O/$n-block" >/dev/null 2>&1
	  python3 -I "$HERE/tools/qemu-page.py" --qcount --noblock "$u" "$O/$n-noblock" >/dev/null 2>&1 ) &
done
wait
for spec in "$@"; do
	n=${spec%%=*}
	for v in block noblock; do
		python3 -I - "$O/$n-$v.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
k = r["peak_guest_kib"]
print(f'{sys.argv[1].rsplit("/", 1)[1][:-5]:16} paint {r.get("first_paint_ms")} done {r.get("done_ms")} '
      f'fetches {r.get("fetches")} KB {(r.get("bytes") or 0) // 1024} blocked {r.get("blocked")} '
      f'hide {r.get("hide_selectors")} anon {k.get("anon")} file {k.get("file")} '
      f'Minstr {(r.get("guest_instructions") or 0) // 1000000} exit {r["exit"]}')
PY
	done
done
