#!/bin/sh
# Shattered Pixel Dungeon as a LuxMIPS app: the game (luxspd-bin = SPD compiled to C by TeaVM)
# with SPD's own assets from /usr/share/games/luxspd. Saves, settings, rankings and badges live
# in /root/.local/share/luxspd (LUXSPD_DATA). Leave through the system panel (hold MENU, EXIT
# GAME): the game saves first. LUXSPD_FB=WxH picks another picture size (default 640x360).
share=/usr/share/games/luxspd
# memory is tight (60 MB in all): if the kernel must kill something, it is us before the menu
echo 500 > /proc/self/oom_score_adj 2>/dev/null
export LUXSPD_DATA="${LUXSPD_DATA:-/root/.local/share/luxspd}"
mkdir -p "$LUXSPD_DATA" && cd "$share" || exit 1
# Not exec: when the game is killed (out of memory) or crashes hard, tty1 must still go back to
# text mode, or the kernel refuses every switch away from that console and the menu cannot return.
# TERM/HUP/INT are the game's to handle (it saves and leaves); this shell only waits for it.
trap '' TERM HUP INT
/usr/local/bin/luxspd-bin "$@"
rc=$?
[ $rc -gt 128 ] && LUXSPD_CONSOLE_TEXT=1 /usr/local/bin/luxspd-bin
exit $rc
