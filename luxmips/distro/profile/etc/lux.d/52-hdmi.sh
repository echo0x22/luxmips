#!/bin/sh
# Register the receiver. Only an open capture session takes the DDC pins.
# The panel is 1280x720: no trial1080, so the EDID offers 720p60 only and luxhdmi
# falls back from /dev/luxhdmi-1080 to /dev/luxhdmi.
module="/lib/modules/$(uname -r)/extra/hc16xx-hdmirx.ko"
if [ -f "$module" ] && [ ! -d /sys/devices/platform/hc16xx-hdmirx ]; then
	insmod "$module" ddc=1 stream=1 trialpcm=1 ||
		insmod "$module" ddc=1 stream=1
fi
