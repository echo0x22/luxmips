#!/bin/sh
# A projector on the laptop for testing LuxLink without the hardware: the luxremote host build
# (remote, apps, uploads; key events are logged instead of injected) and the luxmiracast host build
# (Miracast sink over the LAN, no screen, auto-accept). Both listen on every interface. Two app
# entries carry names in a few more languages (luxremote sends them as "names"/"comments").
#
#   tools/qa/fakeprojector.sh STATEDIR      then pair with the link printed in STATEDIR/url
set -eu
src=$(CDPATH= cd -- "$(dirname "$0")/../../.." && pwd)        # luxmips/src
st=$(realpath -m "${1:?usage: $0 STATEDIR}")
mkdir -p "$st/apps" "$st/media"
app() { printf '%s\n' "$2" > "$st/apps/$1.app"; }
app miracast "Name=Screen from a phone
Name[ru]=Экран с телефона
Name[de]=Bildschirm vom Handy
Name[ja]=スマホの画面
Name[ar]=شاشة من الهاتف
Comment=Wi-Fi casting from Android phones
Comment[ru]=Трансляция с телефона по Wi-Fi.
Comment[de]=Übertragung von Android-Handys über WLAN.
Comment[ja]=AndroidスマホからWi-Fiでキャスト。
Comment[ar]=بث من هواتف Android عبر Wi-Fi.
Exec=sleep 600
Category=Phone
Remote=yes"
app dlna "Name=DLNA video
Name[ru]=Видео по DLNA
Comment=Video with sound from DLNA apps
Comment[ru]=Видео со звуком из DLNA-приложений.
Exec=sleep 600
Category=Phone"
app doom "Name=DOOM II
Comment=Hell on Earth
Exec=sleep 600
Category=Games"
app term "Name=Terminal
Name[ru]=Терминал
Name[zh-CN]=终端
Name[th]=เทอร์มินัล
Name[el]=Τερματικό
Comment=SSH sessions on the wall
Comment[ru]=SSH-сеансы на стене.
Comment[zh-CN]=投在墙上的 SSH 会话。
Comment[th]=เซสชัน SSH บนผนัง
Comment[el]=Συνεδρίες SSH στον τοίχο.
Exec=sleep 600
Category=System"
app gone "Name=Not installed
Exec=/nonexistent/bin
Category=Games"
cd "$src"
LR_SHOT="$st/shot.ppm" LR_FRONT="$st/front" LR_CTL="$st/ctl" luxremote/luxremote-host --daemon -v -p 8320 \
	--token "$st/token" --url-file "$st/url" --pid "$st/pid" --media "$st/media" --apps "$st/apps" 2> "$st/luxremote.log" &
echo $! > "$st/luxremote.pid"
luxmiracast/build/luxmiracast-host --no-ui --no-sound --auto-accept --name "LuxMIPS test" -v 2> "$st/luxmiracast.log" &
echo $! > "$st/luxmiracast.pid"
sleep 1
echo "luxremote pid $(cat "$st/luxremote.pid"), luxmiracast pid $(cat "$st/luxmiracast.pid")"
cat "$st/url" 2>/dev/null || true
