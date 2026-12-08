#!/bin/bash
# luxsurf on the projector: install (new files only), launch from the menu, measure, leave the
# menu in front. Run from workspace/ when the projector is up:
#
#     luxmips/src/luxsurf/tools/device-measure.sh            # install + measure the page list
#     PAGES_ONLY=1 .../device-measure.sh                    # already installed: measure only
#
# It takes scratchpad/device/screen.lock itself (flock -w 1800) for the whole session, and gives it
# back at once if the projector does not answer (no retry loops). Rules kept (the project's
# device rules): no reboot, no kernel/DTB/loader change, nothing downloaded from the
# device above ~1 MB (results are small text and 640x360 screenshots, fetched with scp -O -l 2000),
# files only in /usr/local/lib/luxsurf, /usr/share/luxmips/apps/luxsurf.app, /root/luxsurf-20261128.
# The browser runs under fxguard (luxbrowser/kiosk/fxguard.c, FXGUARD_PIDFILE=/run/luxsurf.pid):
# sustained USB-stick reads above GUARD_KBS KiB/s for 20 s, or MemAvailable under 3 MiB, kill it.
#
# For every page and for blocking on and off, the browser's own log gives navigation -> first paint
# -> done (ms), fetches, bytes, blocked requests and its RSS; the script adds CPU seconds of the
# browser process, MemAvailable, swap and stick reads (KiB/s) over the load. Results:
# scratchpad/luxsurf-20261128/device/ (summary.txt, app.log, guard.log, shot-*.ppm).
set -u
ROOT=$(cd "$(dirname "$0")/../../../.." && pwd)	# workspace/
HERE=$ROOT/luxmips/src/luxsurf
LOCK=$ROOT/scratchpad/device/screen.lock
if [ "${LUXSURF_LOCKED:-}" != 1 ]; then
	exec env LUXSURF_LOCKED=1 flock -w 1800 "$LOCK" "$0" "$@"
fi
export LUX_IP=${LUX_IP:-10.20.90.4}
KEY=${VF320_IDENTITY:-${VF320_CONFIG_DIR:-${XDG_CONFIG_HOME:-$HOME/.config}/vf320}/identity}
SSHO=(-i "$KEY" -o IdentitiesOnly=yes -o StrictHostKeyChecking=accept-new -o ConnectTimeout=10 -o LogLevel=ERROR)
OUT=$ROOT/scratchpad/luxsurf-20261128/device
T=/root/luxsurf-20261128
CTL=/run/luxsurf.ctl
APPLOG=/run/luxmenu-app.log
GUARD_KBS=${GUARD_KBS:-4000}
mkdir -p "$OUT"
dev() { ssh -n "${SSHO[@]}" "root@$LUX_IP" "$@"; }	# -n: the page loop reads its list from stdin
log() { printf '%s %s\n' "$(date +%H:%M:%S)" "$*" | tee -a "$OUT/summary.txt"; }

# pages: name URL (each loaded with blocking on, then off)
PAGES=${PAGES:-"
wiki-en https://en.wikipedia.org/wiki/Projector
wiki-ru https://ru.wikipedia.org/wiki/%D0%9F%D1%80%D0%BE%D0%B5%D0%BA%D1%82%D0%BE%D1%80
npr https://text.npr.org/
bbc https://www.bbc.com/news
rbc https://www.rbc.ru/
mk https://www.mk.ru/
hn https://news.ycombinator.com/
"}

# ---- 0. the projector answers, nobody is using it, the menu is in front
if ! timeout 20 "$ROOT/luxmips/host/lux" ssh true 2>/dev/null; then
	echo "projector $LUX_IP does not answer: giving the lock back"; exit 3
fi
busy=$(dev 'pidof luxcube luxdoom luxplay luxpad luxterm luxanti luxspd nsfb' || true)
if [ -n "$busy" ]; then echo "an app is running ($busy): not now"; exit 4; fi
dev "grep -q state=menu /run/luxmenu.front" || { echo "the menu is not in front: not now"; exit 4; }
log "projector $LUX_IP: $(dev 'uname -r; grep -E "MemAvailable|SwapFree" /proc/meminfo | tr -s " " | tr "\n" " "')"

# ---- 1. install: new files only (no entries for existing parent directories in the archive)
if [ "${PAGES_ONLY:-}" != 1 ]; then
	[ -f "$HERE/dist/usr/local/lib/luxsurf/nsfb" ] || { echo "build first: ./build.sh all"; exit 2; }
	dev "test ! -e /usr/local/lib/luxsurf || test -e /usr/local/lib/luxsurf/nsfb" ||
		{ echo "/usr/local/lib/luxsurf exists and is not ours"; exit 2; }
	(cd "$HERE/dist" && find usr/local/lib/luxsurf -print | sort; echo usr/share/luxmips/apps/luxsurf.app) >"$OUT/files.txt"
	tar -C "$HERE/dist" --owner=0 --group=0 --numeric-owner --no-recursion -cf - -T "$OUT/files.txt" |
		dev "tar -C / -xf - && mkdir -p $T && rm -f $CTL"
	(cd "$HERE/dist" && sha256sum $(grep -v '/$' "$OUT/files.txt" | while read -r f; do [ -f "$f" ] && echo "$f"; done)) |
		sed 's#  #  /#' >"$OUT/manifest.sha256"
	scp -O -q "${SSHO[@]}" "$OUT/manifest.sha256" "$HERE/build/fxguard" "root@$LUX_IP:$T/"
	log "installed: $(dev "cd / && sha256sum -c $T/manifest.sha256 2>&1 | grep -c ': OK$'") files OK of $(wc -l <"$OUT/manifest.sha256")"
	dev "chmod 755 $T/fxguard; /root/memA-20261127/menu-restart.sh >/dev/null 2>&1; sleep 4; grep state= /run/luxmenu.front"
fi

# ---- 2. launch from the menu, time the start
off=$(dev "stat -c %s $APPLOG 2>/dev/null || echo 0")
t0=$(dev "cut -d' ' -f1 /proc/uptime")
dev "rm -f /run/luxsurf.pid; timeout 5 sh -c 'echo launch luxsurf > /run/luxmenu.ctl'"
for i in $(seq 1 60); do
	sleep 1
	dev "tail -c +$((off + 1)) $APPLOG | grep -q 'luxsurf: done'" && break
done
pid=$(dev "cat /run/luxsurf.pid 2>/dev/null")
if [ -z "$pid" ]; then log "the browser did not start (see $OUT/app.log)"; dev "tail -c +$((off + 1)) $APPLOG | tail -40" >"$OUT/app.log"; exit 5; fi
t1=$(dev "cut -d' ' -f1 /proc/uptime")
log "started: pid $pid, start page shown after $(echo "$t1 - $t0" | bc) s (poll granularity 1 s); $(dev "tail -c +$((off + 1)) $APPLOG | grep 'luxsurf: done t=' | head -1")"

# ---- 3. the guard
dev "cd $T && FXGUARD_PIDFILE=/run/luxsurf.pid nohup ./fxguard 1800 $GUARD_KBS $T/guard.done -- sh -c 'while kill -0 $pid 2>/dev/null; do sleep 1; done' >$T/guard.log 2>&1 &"

# ---- 4. pages
stat_line() {	# uptime, stick KiB read, browser CPU ticks, MemAvailable KiB, SwapFree KiB, RSS line
	dev "cut -d' ' -f1 /proc/uptime; awk '\$3==\"sda\"{print \$6/2}' /proc/diskstats;
	     awk '{print \$14+\$15}' /proc/$pid/stat 2>/dev/null || echo -1;
	     awk '/MemAvailable/{print \$2}' /proc/meminfo; awk '/SwapFree/{print \$2}' /proc/meminfo;
	     grep -E 'VmRSS|RssAnon|RssFile' /proc/$pid/status 2>/dev/null | tr -s ' \t' ' ' | tr '\n' ' '" | tr '\n' '|'
}
printf '%-8s %-5s %8s %8s %7s %8s %7s %7s %8s %8s %s\n' page block paint_ms done_ms fetches bytes blocked cpu_s avail_kb stick_kbs rss | tee -a "$OUT/summary.txt"
echo "$PAGES" | while read -r name url; do
	[ -n "$name" ] || continue
	for mode in on off; do
		dev "kill -0 $pid 2>/dev/null" || { log "the browser is gone (guard?): see guard.log"; break 2; }
		n0=$(dev "tail -c +$((off + 1)) $APPLOG | grep -c 'luxsurf: done +'")
		IFS='|' read -r u0 r0 c0 _ _ _ <<<"$(stat_line)"
		dev "echo 'adblock $mode' > $CTL; echo 'open $url' > $CTL"
		for i in $(seq 1 90); do
			sleep 2
			n1=$(dev "tail -c +$((off + 1)) $APPLOG | grep -c 'luxsurf: done +'")
			[ "$n1" -gt "$n0" ] && break
		done
		sleep 3
		IFS='|' read -r u1 r1 c1 avail swapf rss <<<"$(stat_line)"
		line=$(dev "tail -c +$((off + 1)) $APPLOG | grep -E 'luxsurf: (first-paint|done \+)' | tail -2 | tr '\n' ' '")
		paint=$(sed -n 's/.*first-paint +\([0-9]*\) ms.*/\1/p' <<<"$line")
		done_=$(sed -n 's/.*done +\([0-9]*\) ms.*/\1/p' <<<"$line")
		fetches=$(sed -n 's/.*fetches=\([0-9]*\).*/\1/p' <<<"$line")
		bytes=$(sed -n 's/.*bytes=\([0-9]*\).*/\1/p' <<<"$line")
		blocked=$(sed -n 's/.*blocked=\([0-9]*\).*/\1/p' <<<"$line")
		cpu=$(echo "scale=2; ($c1 - $c0) / 100" | bc)
		kbs=$(echo "scale=0; ($r1 - $r0) / ($u1 - $u0)" | bc)
		printf '%-8s %-5s %8s %8s %7s %8s %7s %7s %8s %8s %s\n' "$name" "$mode" "${paint:-?}" "${done_:-?}" \
			"${fetches:-?}" "${bytes:-?}" "${blocked:-?}" "$cpu" "$avail" "$kbs" "$rss" | tee -a "$OUT/summary.txt"
		if [ "$mode" = on ] && [ "${SHOTS:-1}" = 1 ]; then
			dev "echo 'shot-half $T/shot-$name.ppm' > $CTL"; sleep 3
			scp -O -q -l 2000 "${SSHO[@]}" "root@$LUX_IP:$T/shot-$name.ppm" "$OUT/" && dev "rm -f $T/shot-$name.ppm"
		fi
	done
done

# ---- 5. done: the browser quits, the menu takes the screen back
dev "echo quit > $CTL; sleep 3; touch $T/guard.done; sleep 4; kill -0 $pid 2>/dev/null && kill $pid; true"
sleep 3
dev "tail -c +$((off + 1)) $APPLOG | grep -E '^luxsurf:|^adb:|^vf320:' | tail -300" >"$OUT/app.log"
dev "cat $T/guard.log" >"$OUT/guard.log"
log "menu: $(dev 'grep state= /run/luxmenu.front')  guard: $(tail -1 "$OUT/guard.log")"
for f in "$OUT"/shot-*.ppm; do [ -f "$f" ] && command -v magick >/dev/null && magick "$f" "${f%.ppm}.png" && rm "$f"; done
echo "results: $OUT"
