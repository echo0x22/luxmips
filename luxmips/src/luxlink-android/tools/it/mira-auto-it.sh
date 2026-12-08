#!/bin/bash
# The app's one-tap Miracast flow on the real projector: the paired remote opens Apps > Miracast,
# MS-MICE SOURCE_READY puts the question on the wall, the remote presses OK, 720p60 + AAC streams,
# then the Miracast app is closed again. Nothing is installed on the projector.
#   cd workspace && flock -w 600 scratchpad/device/screen.lock luxmips/src/luxlink-android/tools/it/mira-auto-it.sh MEDIA_DIR [SECONDS]
set -uo pipefail
cd "$(dirname "$0")/../../../../.." || exit 1
export LUX_IP=${LUX_IP:-10.20.90.4}
lux=luxmips/host/lux
MEDIA=${1:?media dir}; DUR=${2:-20}
OUT=scratchpad/luxlink-20261127; mkdir -p $OUT
TOOL=luxmips/src/luxlink-android/tools/build/install/luxlink-tool/bin/luxlink-tool
export JAVA_HOME=${JAVA_HOME:-/usr/lib/jvm/java-21-openjdk}
log=$OUT/mira-auto-$(date +%H%M%S)
front=$($lux ssh 'grep "^state=" /run/luxmenu.front; pidof luxmiracast luxcube luxdoom luxplay luxpad luxterm luxanti luxspd')
echo "before: $front" | tee $log.dev
[ "$front" = "state=menu" ] || { echo "the menu is not idle in front"; exit 1; }
url=$($lux ssh 'cat /run/luxremote.url' | sed "s#//luxmips.local:#//$LUX_IP:#")
( $TOOL mira-auto "$url" --h264 $MEDIA/t720p60_high.h264 --aac $MEDIA/tone440.aac --duration $DUR > $log.src 2>&1 ) &
src=$!; unset url
for i in $(seq 1 $(( (DUR + 20) / 5 ))); do
	sleep 5
	$lux ssh 'cat /run/luxmiracast.status 2>/dev/null | tr "\n" " "; grep "^state\|^name" /run/luxmenu.front | tr "\n" " "; echo' 2>/dev/null | sed "s/^/t=$((i*5)) /" | tee -a $log.dev
done
wait $src; echo "source exit=$?" | tee -a $log.dev
grep -v "^\s*$" $log.src | grep -E "status|sink ready|PLAY|front|stats|pressing|opening|ended" | tail -20
$lux ssh 'grep -E "MICE|accepted|RTSP to|media:|session end" /run/luxmenu-app.log | tail -6; cat /run/luxmenu.front; pidof luxmiracast; dmesg | grep -c -i -E "oops|bug:"' | tee -a $log.dev
