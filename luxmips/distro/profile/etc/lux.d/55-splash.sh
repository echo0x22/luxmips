#!/bin/sh
# LuxMIPS boot visuals: the intro animation (with its chime) when installed,
# otherwise the still splash. Base framebuffer initialization is separately
# owned by luxmips-core; do not replace /etc/lux.d/50-display.sh.
[ -e /dev/fb0 ] || { echo 'LuxMIPS: no framebuffer, splash skipped'; exit 0; }
# With the menu installed and on, the menu itself plays the intro (60 Hz, its chime included) and
# morphs it into Home (57-luxmenu.sh): no film here, nothing to wait for.
if [ -x /usr/local/bin/luxmenud ] && [ ! -e /etc/luxmenu.disable ] &&
   ! grep -qw 'luxmenu=0' /proc/cmdline 2>/dev/null; then
	echo 'LuxMIPS intro: played by the menu'
	exit 0
fi
# What the text console holds right before the animation (should be empty): boot diagnostics.
cat /dev/vcs1 > /run/lux-vcs-before-splash 2>/dev/null
dir=/usr/share/luxmips
intro_sound=1
[ -r /etc/lux-audio.conf ] && . /etc/lux-audio.conf
if [ -r "$dir/intro.lxa" ] && [ -x /usr/local/bin/luxanim ]; then
    if [ "$intro_sound" = 1 ] && [ -r "$dir/intro.wav" ] && [ -e /dev/snd/pcmC0D0p ] &&
       [ -x /usr/local/bin/vf-play ]; then
        /usr/local/bin/vf-play "$dir/intro.wav" >/dev/null 2>&1 &
    fi
    /usr/local/bin/luxanim "$dir/intro.lxa" && exit 0
    echo 'LuxMIPS intro failed; falling back to the still splash'
fi
asset=$dir/splash.bgra.gz
painter=/usr/local/bin/luxfb
if [ -r "$asset" ] && [ -x "$painter" ]; then
    if gzip -dc "$asset" | "$painter" image -; then
        echo 'LuxMIPS splash rendered 1280x720'
    else
        echo 'LuxMIPS splash error; continuing Linux startup'
    fi
else
    echo 'LuxMIPS splash assets not installed; continuing Linux startup'
fi
exit 0
