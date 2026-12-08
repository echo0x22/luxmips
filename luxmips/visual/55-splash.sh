#!/bin/sh
# LuxMIPS VF320 visual package. Base framebuffer initialization is separately
# owned by luxmips-core; do not replace /etc/lux.d/50-display.sh.
[ -e /dev/fb0 ] || { echo 'LuxMIPS: no framebuffer, splash skipped'; exit 0; }
asset=/usr/share/luxmips/splash.bgra.gz
painter=/usr/local/bin/luxfb
if [ -r "$asset" ] && [ -x "$painter" ]; then
    if gzip -dc "$asset" | "$painter" image -; then
        echo 'LuxMIPS splash rendered 1280x720, vertical Y inversion corrected'
    else
        echo 'LuxMIPS splash error; continuing Linux startup'
    fi
else
    echo 'LuxMIPS splash assets not installed; continuing Linux startup'
fi
exit 0
