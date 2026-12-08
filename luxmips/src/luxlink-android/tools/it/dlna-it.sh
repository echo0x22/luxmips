#!/bin/bash
# LuxLink's DLNA push on the real projector: the paired remote opens Apps > DLNA video, the link
# (an 8 s H.264/AAC clip served from this laptop, < 1 MB) is pushed with SetAVTransportURI + Play,
# the remote confirms luxdlna's question, then Stop and the renderer is closed again.
#   cd workspace && flock -w 600 scratchpad/device/screen.lock luxmips/src/luxlink-android/tools/it/dlna-it.sh CLIP.mp4
set -uo pipefail
cd "$(dirname "$0")/../../../../.." || exit 1
export LUX_IP=${LUX_IP:-10.20.90.4}
lux=luxmips/host/lux
CLIP=${1:?clip}
OUT=scratchpad/luxlink-20261127; mkdir -p $OUT
TOOL=luxmips/src/luxlink-android/tools/build/install/luxlink-tool/bin/luxlink-tool
export JAVA_HOME=${JAVA_HOME:-/usr/lib/jvm/java-21-openjdk}
log=$OUT/dlna-$(date +%H%M%S).log
front=$($lux ssh 'grep "^state=" /run/luxmenu.front; pidof luxdlna luxmiracast luxplay luxcube luxdoom luxterm')
echo "before: $front" | tee $log
[ "$front" = "state=menu" ] || { echo "the menu is not idle in front"; exit 1; }
MYIP=$(ip -4 route get $LUX_IP | sed -n 's/.* src \([0-9.]*\).*/\1/p')
python3 -m http.server 8765 --bind $MYIP --directory "$(dirname "$CLIP")" > $log.http 2>&1 &
web=$!
sleep 1
url=$($lux ssh 'cat /run/luxremote.url' | sed "s#//luxmips.local:#//$LUX_IP:#")
$TOOL dlna "$url" "http://$MYIP:8765/$(basename "$CLIP")" --seconds 6 2>&1 | tee -a $log
unset url
kill $web
cat $log.http >> $log
$lux ssh 'cat /run/luxmenu.front | head -2; pidof luxdlna || echo luxdlna-gone; dmesg | grep -c -i -E "oops|bug:"' | tee -a $log
