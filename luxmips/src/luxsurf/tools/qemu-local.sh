#!/bin/bash
# tools/qemu-local.sh DIR OUTDIR page.html...  deterministic runs: no network except a local web
# server for DIR (a private network namespace; build/qroot makes DNS fail at once), each page with: no blocker, network blocking only,
# + element hiding keyed by class/id, + the highly generic selectors (LUXSURF_COSMETIC 0/1/2)
set -u
HERE=$(cd "$(dirname "$0")/.." && pwd)
if [ "${LUXSURF_NETNS:-}" != 1 ]; then
	exec unshare -rn env LUXSURF_NETNS=1 "$0" "$@"
fi
ip link set lo up
D=$1 O=$2; shift 2
mkdir -p "$O"
python3 -I -m http.server --bind 127.0.0.1 -d "$D" 18080 >/dev/null 2>&1 &
srv=$!
sleep 1
for p in "$@"; do
	n=${p%.html}
	python3 -I "$HERE/tools/qemu-page.py" --root "$HERE/build/qroot" --qcount --noblock "http://news.lux.test:18080/$p" "$O/$n-noblock" >/dev/null 2>&1
	for c in 0 1 2; do
		LUXSURF_COSMETIC=$c python3 -I "$HERE/tools/qemu-page.py" --root "$HERE/build/qroot" --qcount "http://news.lux.test:18080/$p" "$O/$n-css$c" >/dev/null 2>&1
	done
	for v in noblock css0 css1 css2; do
		python3 -I -c 'import json,sys; r=json.load(open(sys.argv[1])); k=r["peak_guest_kib"]; print(sys.argv[1].rsplit("/",1)[1][:-5].ljust(14), "Minstr", (r.get("guest_instructions") or 0)//10**6, "to-done", (r.get("instr_to_done") or 0)//10**6, "hide", r.get("hide_selectors"), "anon", k.get("anon"), "file", k.get("file"), "idx", k.get("adblock_idx"), "fonts", k.get("fonts"))' "$O/$n-$v.json"
	done
done
kill $srv
