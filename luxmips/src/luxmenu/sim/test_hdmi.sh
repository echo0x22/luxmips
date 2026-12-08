#!/bin/sh
# Test one-press HDMI entry, manual retry, waiting for a source, and opening HDMI by itself when a
# source appears while the menu is up.
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
root=$work/root
sh sim/mkroot.sh "$root"
sys=$root/sys/devices/platform/hc16xx-hdmirx
mkdir -p "$sys" "$root/dev"
touch "$root/dev/luxhdmi" "$root/usr/local/bin/luxhdmi"
chmod +x "$root/usr/local/bin/luxhdmi"

route() {
    name=$1 expected=$2 plugged=$3
    shift 3
    printf 'state=off\nstream=1\nplugged=%s\n' "$plugged" > "$sys/status"
    for key do
        case $key in
            wait) echo "wait 1800";;
            *) echo "key $key";;
        esac
    done > "$work/input"
    printf 'wait 2400\nverify\n' >> "$work/input"
    ./luxmenu-sim $mode --root "$root" --out "$work" --script "$work/input" --verify > "$work/log" 2>&1
    count=$(awk '/player argv\[1\]=watch/{n++} END{print n+0}' "$work/log")
    if [ "$count" != "$expected" ]; then
        cat "$work/log" >&2
        echo "$name: expected $expected HDMI launches, got $count" >&2
        exit 1
    fi
}
# A cable plugged in opens HDMI from any menu page; one that is already in when the menu starts does
# not. "hdmi P S" in the script rewrites the status (P: the +5V sense; S: capture permitted).
plug() {
    name=$1 expected=$2 start=$3
    shift 3
    printf "$start" > "$sys/status"
    printf '%s\n' "$@" 'wait 2400' 'verify' > "$work/input"
    ./luxmenu-sim $mode --root "$root" --out "$work" --script "$work/input" --verify > "$work/log" 2>&1
    count=$(awk '/player argv\[1\]=watch/{n++} END{print n+0}' "$work/log")
    if [ "$count" != "$expected" ]; then
        cat "$work/log" >&2
        echo "$name: expected $expected HDMI launches, got $count" >&2
        exit 1
    fi
}
for mode in '' -g; do
    plug plug-in 1 'state=off\nstream=0\nplugged=0\n' 'wait 1500' 'hdmi 1 1'
    plug already-in 0 'state=locked\nstream=1\nplugged=1\n' 'wait 3500'
    plug source-on 1 'state=off\nstream=0\nplugged=1\n' 'wait 1500' 'hdmi 1 1'
    plug in-settings 1 'state=off\nstream=0\nplugged=0\n' 'wait 1200' 'key menu' 'wait 800' 'hdmi 1 1'
    route home 1 1 up up ok
    route source-hdmi 1 1 source down ok
    route source-cancel 0 1 source down back
    route source-wireless 1 1 source down down ok wait source up ok
    route source-main 0 1 source down down ok wait source up up ok
    route settings-key 1 1 settings down down ok ok
    route retry 2 1 up up ok wait ok
    route settings 1 1 menu down down ok ok
    route unplugged 0 0 up up ok wait ok
    route enable 1 1 menu down down ok down down right up up ok
    grep -Fqx 'luxmenu-sim: player argv[2]=--source-vflip' "$work/log"
    grep -Fqx 1 "$root/var/lib/luxmips/hdmi-direct"
    route restart 1 1 up up ok
    grep -Fqx 'luxmenu-sim: player argv[2]=--source-vflip' "$work/log"
    route disable 1 1 menu down down ok down down left up up ok
    grep -Fqx 0 "$root/var/lib/luxmips/hdmi-direct"
    if grep -Fq 'player argv[2]' "$work/log"; then exit 1; fi
    printf 'baddata\n' > "$root/var/lib/luxmips/hdmi-direct"
    route invalid 1 1 up up ok
    if grep -Fq 'player argv[2]' "$work/log"; then exit 1; fi
    grade=$root/var/lib/luxmips/hdmi-sharpness
    rm -f "$grade"
    route sharper 0 1 menu down down ok down right
    grep -Fqx 6 "$grade"
    route resume-grade 0 1 menu down down ok down right
    grep -Fqx 7 "$grade"
    route max-grade 0 1 menu down down ok down right right right right
    grep -Fqx 10 "$grade"
    printf '0\n' > "$grade"
    route min-grade 0 1 menu down down ok down left
    grep -Fqx 0 "$grade"
    route neutral 0 1 menu down down ok down ok
    grep -Fqx 5 "$grade"
    printf '6x\n' > "$grade"
    route malformed-grade 0 1 menu down down ok down left
    grep -Fqx 4 "$grade"
done
echo "HDMI entry, retry, direct output and sharpness passed in both display modes"
