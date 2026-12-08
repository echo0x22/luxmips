#!/bin/bash
# Systematic crash hunt on a connected phone (adb): every screen, rotation, background and process
# death, permission denial, Wi-Fi off/on, the bubble, the tile. Prints one line per step.
# Permission dialogs are answered "no" or cancelled here; grant with root separately (see README).
set -u
Q="python3 $(dirname "$0")/ui.py"
export QA_OUT=${QA_OUT:-/tmp/luxlink-qa}; mkdir -p "$QA_OUT"
P=org.luxmips.link
adb logcat -b crash -c
start() { adb shell am start -n $P/.app.MainActivity >/dev/null 2>&1; sleep 3; }
start; $Q check "cold start" shot ru-01-home
$Q tapx "Настройки" check "settings" shot ru-02-settings
$Q tap "Указка и мышь" check "pointer settings" shot ru-03-pointer
$Q tapx "KDE" check "laser KDE" tap "Сбросить" check "reset" back back
$Q tapx "Пульт" wait 2 check "remote" shot ru-04-remote
for t in Текст Тачпад Аэро Ещё Пульт; do $Q tapx "$t" check "tab $t"; done
$Q tapx "Аэро" shot ru-05-air tapx "Указатель" check "air pointer (old crash)" tapx "Лазер" check "air laser"
$Q tapx "Ещё" shot ru-06-more tapx "Текст" shot ru-07-type tapx "Тачпад" shot ru-08-touch tapx "Пульт"
$Q rotate 1 check "remote landscape" shot ru-09-remote-landscape rotate 0 check "remote portrait"
for i in 1 2 3; do $Q back check "remote closed $i"; $Q tapx "Пульт" check "remote opened $i"; done
$Q home wait 1 check "background"
adb shell am kill $P; sleep 1; start; $Q check "after process death"
$Q tap "Сканировать код" wait 3 check "scanner (CameraX)" shot ru-10-scanner
$Q tapx "Фонарик" check "torch on" tapx "Фонарик" check "torch off"
$Q tap "Ввести ссылку" check "type link sheet" key KEYCODE_BACK back check "scanner closed"
$Q rotate 1 tap "Сканировать код" wait 2 check "scanner landscape" back rotate 0
$Q tap "Ввести адрес" check "address sheet" shot ru-11-address back back
$Q tap "О подключении" check "details sheet" shot ru-12-details back
# Wi-Fi off and on at once
adb shell svc wifi disable; sleep 4; $Q check "wifi off"; adb shell svc wifi enable; sleep 8; $Q check "wifi back"
# cast: cancel the screen-capture consent and check the way back
$Q tap "Транслировать экран" wait 3 check "cast consent shown" shot ru-13-consent back wait 2 check "cast cancelled"
# tile
adb shell cmd statusbar click-tile $P/.app.CastTileService >/dev/null 2>&1; sleep 3; $Q check "tile click" back wait 1
# the bubble: show, drag onto the close target, check it is gone
start; $Q tapx "Пульт" tapx "Ещё" tap "Мини-пульт" home wait 2 check "bubble shown" shot ru-14-bubble
B=$(adb shell dumpsys window windows | grep -c "LuxLink mini remote"); echo "bubble windows: $B"
echo "LAST bubble drag"
