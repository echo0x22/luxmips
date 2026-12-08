#!/bin/sh
# Auto-mount any extra USB flash drives (USB-A / USB-C / hub) into /media/<label>, and let idle
# phones sleep (lux-usb-power: they stop charging from the projector's 5 V).
[ -x /usr/local/sbin/lux-usb-power ] && /usr/local/sbin/lux-usb-power scan
(/usr/local/sbin/lux-usb-mount scan >/dev/null 2>&1 &)
exit 0
