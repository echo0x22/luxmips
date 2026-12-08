#!/bin/sh
# LuxMenu, the home menu: takes the screen after the intro (55-splash.sh) and after the root login
# on tty1 was prepared (56-console.sh). The menu runs on a virtual terminal of its own; the
# console stays on tty1 behind it (Apps > System > Console; back with INPUT on the remote or by
# typing `luxmenu`). The serial console (ttyS0) is not touched.
# Not at boot: touch /etc/luxmenu.disable, or put luxmenu=0 on the kernel command line.
[ -x /usr/local/bin/luxmenud ] && [ -x /usr/local/bin/luxmenu ] || exit 0
[ -e /etc/luxmenu.disable ] && { echo "luxmenu: disabled (/etc/luxmenu.disable)"; exit 0; }
grep -qw 'luxmenu=0' /proc/cmdline 2>/dev/null && { echo "luxmenu: off (kernel command line)"; exit 0; }
[ -e /dev/fb0 ] || { echo "luxmenu: no framebuffer"; exit 0; }
# Detach completely: rcS reads our output through a pipe and waits for it to close.
(setsid /usr/local/bin/luxmenu --daemon </dev/null >>/run/luxmenu.log 2>&1 &)
echo "luxmenu: started (log /run/luxmenu.log)"
exit 0
