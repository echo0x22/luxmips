#!/bin/bash
# LuxLink's Miracast sender (the app's protocol code, on the laptop JVM) against the projector's
# luxmiracast, with a synthetic 720p60 H.264 stream and AAC or LPCM sound.
#
#   cd workspace && flock -w 600 scratchpad/device/screen.lock \
#       luxmips/src/luxlink-android/tools/it/mira-it.sh MEDIA_DIR [aac|lpcm|cbp|noaudio] [SECONDS]
#
# A temporary auto-accept app (zz-luxlink.app) is installed, the menu restarted and the app
# launched through /run/luxmenu.ctl; afterwards the app is removed and the menu is back in front.
set -uo pipefail
cd "$(dirname "$0")/../../../../.." || exit 1          # workspace/
export LUX_IP=${LUX_IP:-10.20.90.4}
lux=luxmips/host/lux
MEDIA=${1:?media dir}; MODE=${2:-aac}; DUR=${3:-40}
OUT=scratchpad/luxlink-20261127; mkdir -p $OUT
TOOL=luxmips/src/luxlink-android/tools/build/install/luxlink-tool/bin/luxlink-tool
export JAVA_HOME=${JAVA_HOME:-/usr/lib/jvm/java-21-openjdk}
log=$OUT/mira-$MODE${CONNECT:+-direct}-$(date +%H%M%S)
busy=$($lux ssh 'pidof luxcube luxdoom luxplay luxpad luxterm luxanti luxspd luxmiracast luxcastd-rx 2>/dev/null; grep "^state=" /run/luxmenu.front' 2>/dev/null)
echo "before: $busy" | tee $log.dev
case "$busy" in *state=menu*) ;; *) echo "the menu is not in front: not taking the screen"; exit 1;; esac
# CONNECT=1: the sink connects to us directly (luxmiracast --connect), for a network whose access
# point rewrites client-to-client source addresses (MS-MICE's connect-back then fails).
MYIP=$(ip -4 route get $LUX_IP | sed -n 's/.* src \([0-9.]*\).*/\1/p')
extra=""; how=(--mice $LUX_IP)
[ "${CONNECT:-0}" = 1 ] && { extra="--connect $MYIP:7236"; how=(--listen); }
$lux ssh 'cat > /usr/share/luxmips/apps/zz-luxlink.app' <<APP
Name=LuxLink test
Comment=Temporary Miracast check with auto-accept (LuxLink integration test)
Exec=exec /usr/local/bin/luxmiracast --auto-accept -v $extra
Category=Apps
Icon=apps
Remote=no
APP
case $MODE in
	aac) args=(--aac $MEDIA/tone440.aac) ;;
	lpcm) args=(--lpcm-hz 440) ;;
	cbp) args=(--aac $MEDIA/tone440.aac --baseline) ;;
	noaudio) args=(--no-audio) ;;
esac
h264=$MEDIA/t720p60_high.h264; [ $MODE = cbp ] && h264=$MEDIA/t720p60_baseline.h264
start_source() {
	$TOOL mira "${how[@]}" --h264 $h264 "${args[@]}" ${TOOL_ARGS:-} --fps 60 --duration $DUR --name "LuxLink test" --log $log.frames > $log.src 2>&1 &
	src=$!
}
# MICE: the sink must be up before SOURCE_READY; --connect: we must listen before the sink starts.
[ "${CONNECT:-0}" = 1 ] && { start_source; sleep 2; }
want=idle; [ "${CONNECT:-0}" = 1 ] && want="[a-z]*"
$lux ssh 'sh /root/memA-20261127/menu-restart.sh; rm -f /run/luxmiracast.status; timeout 5 sh -c "echo launch zz-luxlink > /run/luxmenu.ctl"; for i in $(seq 1 20); do sleep 1; grep -q "^state='"$want"'" /run/luxmiracast.status 2>/dev/null && break; done; cat /run/luxmiracast.status | tr "\n" " "; echo' | tee -a $log.dev
[ "${CONNECT:-0}" = 1 ] || start_source
for i in $(seq 1 $(( (DUR + 10) / 5 ))); do
	sleep 5
	$lux ssh 'cat /run/luxmiracast.status | tr "\n" " "; echo' 2>/dev/null | sed "s/^/t=$((i*5)) /" | tee -a $log.dev
done
wait $src; echo "source exit=$?" | tee -a $log.dev
tail -5 $log.src
$lux ssh 'cat /run/luxmiracast.status | tr "\n" " "; echo; grep -E "stats:|PMT|video|teardown|ended|IDR|idr|lost" /run/luxmenu-app.log 2>/dev/null | tail -60' >> $log.dev 2>&1
$lux ssh 'timeout 5 sh -c "echo close > /run/luxmenu.ctl"; sleep 3; rm -f /usr/share/luxmips/apps/zz-luxlink.app; sh /root/memA-20261127/menu-restart.sh; head -1 /run/luxmenu.front; ls /usr/share/luxmips/apps/ | grep -c zz-; dmesg | grep -c -i -E "oops|bug:"' | tee -a $log.dev
echo "logs: $log.*"
