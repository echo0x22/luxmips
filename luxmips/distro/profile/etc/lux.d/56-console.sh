#!/bin/sh
# Hand the framebuffer to a real login console after display/splash startup.
# Read local state only: absent framebuffer, font or DHCP must not delay boot.
# --refresh-issue updates the next login banner without touching an active VT.

issue=/run/lux-console.issue
refresh=0
case "${1:-}" in
--refresh-issue) refresh=1; [ -f "$issue" ] || exit 0 ;;
'') ;;
*) exit 2 ;;
esac
if [ "$refresh" = 0 ]; then
	flip=/sys/module/hc16xx_fb/parameters/console_flip_y
	# Older kernels keep their raw splash; only the fixed driver can draw VT text.
	rm -f "$issue"
	[ -e /dev/fb0 ] && [ -e /dev/tty1 ] && [ -e "$flip" ] || exit 0
	if [ -w "$flip" ]; then
		printf '1\n' > "$flip" 2>/dev/null || true
	fi
fi

clean() {
	LC_ALL=C tr -cd ' -~' | tr '\\' '/'
}

kernel=$(uname -r 2>/dev/null | clean)
host=$(hostname 2>/dev/null | clean)
rootfs=$(awk '$2 == "/" { print $1 " (" $3 ")"; exit }' /proc/mounts 2>/dev/null | clean)
memory=$(awk '
	$1 == "MemTotal:" { total = int($2 / 1024) }
	$1 == "MemAvailable:" { available = int($2 / 1024) }
	END {
		if (total) printf "%d MiB available / %d MiB", available, total
		else print "unknown"
	}' /proc/meminfo 2>/dev/null)
network=$(ip -o -4 addr show scope global 2>/dev/null |
	awk '$3 == "inet" { split($4, address, "/"); print address[1] " on " $2; exit }' | clean)
if [ -n "$network" ]; then
	address=${network%% *}
	ssh="ssh root@$address"
else
	network="address pending; press Enter to refresh after DHCP"
	ssh="port 22; network address pending"
fi

# Keep room for getty's real login prompt on the 80x22, 16x32 console.
mkdir -p /run
tmp="$issue.$$.tmp"
trap 'rm -f "$tmp"' EXIT
trap 'exit 0' HUP INT TERM
{
	printf '\033[0;40;37m\033[2J\033[H'
	printf '\033[1;36m  LuxMIPS / VF320\033[0;40;37m\n'
	printf '  HiChip D3100 / MIPS 74Kc / %.40s\n' "${host:-luxmips}"
	printf '\033[36m  --------------------------------------------------------------------------\033[37m\n'
	printf '  Kernel   %.65s\n' "${kernel:-unknown}"
	printf '  Rootfs   %.65s\n' "${rootfs:-unknown}"
	printf '  Memory   %.65s\n' "${memory:-unknown}"
	printf '  Network  %.65s\n' "$network"
	printf '  SSH      %.65s\n' "$ssh"
	printf '\n'
	printf '\033[1;36m  Ready for your next command\033[0;40;37m\n'
	printf '  luxfetch     System overview\n'
	printf '  ip addr      Network interfaces and addresses\n'
	printf '  prism list   Installed packages\n'
	printf '\n'
	printf '  Local console: tty1     Serial console: ttyS0 (115200)\n'
	printf '  Sign in with your system account and password.\n\n'
	printf '\033[0;40;37m'
} > "$tmp" || exit 0

if [ "$refresh" = 0 ]; then
	font=/usr/share/consolefonts/luxmips-16x32.psf
	if [ -r "$font" ]; then
		setfont -C /dev/tty1 "$font" 2>/dev/null || echo "console: keeping current font"
	fi
	# (with the menu on, it takes the screen itself: showing tty1 meanwhile would flash text)
	if ! { [ -x /usr/local/bin/luxmenud ] && [ ! -e /etc/luxmenu.disable ] &&
	       ! grep -qw 'luxmenu=0' /proc/cmdline 2>/dev/null; }; then
		chvt 1 2>/dev/null || true
	fi
fi
mv "$tmp" "$issue" || exit 0
[ "$refresh" = 1 ] || echo "console: tty1 login ready"
