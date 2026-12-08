#!/bin/bash
# LuxLink's remote client (the app's protocol code on the laptop JVM) against the projector's
# luxremote: pairing, state, apps, round trips, keys (DOWN then UP: the menu's focus moves and
# comes back), a held key with heartbeats, the laser dot over the menu, the volume echo.
# The pairing link is read from /run/luxremote.url (what the wall's QR code shows) and never logged.
#   cd workspace && flock -w 600 scratchpad/device/screen.lock luxmips/src/luxlink-android/tools/it/remote-it.sh
set -uo pipefail
cd "$(dirname "$0")/../../../../.." || exit 1
export LUX_IP=${LUX_IP:-10.20.90.4}
lux=luxmips/host/lux
OUT=scratchpad/luxlink-20261127; mkdir -p $OUT
TOOL=luxmips/src/luxlink-android/tools/build/install/luxlink-tool/bin/luxlink-tool
export JAVA_HOME=${JAVA_HOME:-/usr/lib/jvm/java-21-openjdk}
log=$OUT/remote-$(date +%H%M%S).log
front=$($lux ssh 'grep "^state=" /run/luxmenu.front; cat /var/lib/luxmips/volume')
echo "before: $front" | tee $log
case "$front" in *state=menu*) ;; *) echo "the menu is not in front"; exit 1;; esac
url=$($lux ssh 'cat /run/luxremote.url' | sed "s#//luxmips.local:#//$LUX_IP:#")
$TOOL remote "$url" --keys --laser --vol 2>&1 | tee -a $log
unset url
echo "after: $($lux ssh 'grep "^state=" /run/luxmenu.front; cat /var/lib/luxmips/volume; tail -3 /run/luxremote.log')" | tee -a $log
