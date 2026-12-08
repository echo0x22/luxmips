#!/bin/sh
# luxsurf launcher: NetSurf on the projector's framebuffer. Usage: luxsurf [URL]
# Settings: /usr/local/lib/luxsurf/res/Choices; per-site switches and cookies: /root/.luxsurf/
D=/usr/local/lib/luxsurf
mkdir -p /root/.luxsurf
export LUXSURF_SITES=${LUXSURF_SITES:-/root/.luxsurf/sites}
export LUXSURF_ADB=${LUXSURF_ADB:-$D/adblock.idx}
cd /root/.luxsurf || exit 1
echo $$ > /run/luxsurf.pid	# for watchdogs (fxguard FXGUARD_PIDFILE); the PID stays the same through exec
# The start page, Accept-Language and the keyboard follow the menu's language (/var/lib/luxmips/lang;
# LUXMIPS_LANG overrides it, as for every LuxMIPS program). The frontend's own texts come from
# /usr/share/luxmips/lang/luxsurf/<code>.lang (luxi18n.h).
code=${LUXMIPS_LANG:-$(cat /var/lib/luxmips/lang 2>/dev/null)}
[ -n "$code" ] && [ -f "$D/res/start.$code.html" ] || code=en
case "$code" in
en)	lang="en,ru;q=0.5" ;;
zh-*)	lang="$code,zh;q=0.9,en;q=0.8" ;;
*)	lang="$code,en;q=0.8" ;;
esac
# Chinese, Japanese and Korean need a CJK font as the sans-serif face (NetSurf has one font file per
# face and no fallback; Thai and Arabic are merged into the Inter faces). Not installed by default
# (16-20 MB): fonts/cjk-<code>.otf, else fonts/cjk.otf / cjk.ttc (a .ttc: its first face).
fonts=
case "$code" in
ja|ko|zh-CN|zh-TW)
	for f in "$D/fonts/cjk-$code.otf" "$D/fonts/cjk.otf" "$D/fonts/cjk.ttc"; do
		[ -f "$f" ] && { fonts="--fb_face_sans_serif=$f --fb_face_sans_serif_bold=$f"; break; }
	done
	# no CJK font: English start page and frontend texts (boxes otherwise), pages asked in English first
	if [ -z "$fonts" ]; then
		lang="en,$code;q=0.5"
		code=en
		export LUXMIPS_LANG=en
	fi ;;
esac
# shellcheck disable=SC2086
exec "$D/nsfb" --homepage_url="file://$D/res/start.$code.html" --accept_language="$lang" $fonts -f vf320 -w 1280 -h 720 "$@"
