#!/bin/sh
# Build the simulated projector file system for luxmenu-sim (host build): /proc values as on the
# device on 2026-11-16 (design document, "current values"), the app entries, a fake VFBOOT with
# uImage headers for vf-boot (the real script, run with VF_BOOT_DIR), and a fake USB stick that
# holds a Debian tree (system folders must be skipped) plus media folders.
#   sim/mkroot.sh ROOT
set -eu
R=${1:?usage: mkroot.sh ROOT}
HERE=$(cd "$(dirname "$0")/.." && pwd)
LUX=$(cd "$HERE/../.." && pwd)
rm -rf "$R"
mkdir -p "$R/proc/sys/kernel" "$R/proc/net" "$R/run" "$R/etc/luxmips" "$R/var/lib/luxmips" \
	"$R/var/lib/prism/installed/base-luxmips" "$R/var/lib/prism/installed/busybox" \
	"$R/var/lib/prism/installed/dropbear" "$R/usr/share/luxmips/apps" "$R/usr/local/bin" \
	"$R/usr/share/games/doom" "$R/vfboot" "$R/media"

mkdir -p "$R/sys/module/snd_vf320/parameters"
printf '0 0\n' > "$R/sys/module/snd_vf320/parameters/tone"

echo 7.4.0-rc2-vf320-drm1 > "$R/proc/sys/kernel/osrelease"
printf 'system type\t\t: HiChip D3100\nmachine\t\t\t: VF320\nprocessor\t\t: 0\ncpu model\t\t: MIPS 74Kc V4.12\nBogoMIPS\t\t: 594.94\n' > "$R/proc/cpuinfo"
printf 'MemTotal:          60420 kB\nMemFree:           18236 kB\nMemAvailable:      35844 kB\nSwapTotal:         98300 kB\nSwapFree:          96252 kB\n' > "$R/proc/meminfo"
echo "11520.17 10840.02" > "$R/proc/uptime"
printf 'Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\nwlan0\t00000000\t010200C0\t0003\t0\t0\t0\t00000000\t0\t0\t0\nwlan0\t000200C0\t00000000\t0001\t0\t0\t0\t00FFFFFF\t0\t0\t0\n' > "$R/proc/net/route"
sim_ip=${LUXMENU_SIM_IP:-192.0.2.23}
echo "$sim_ip" > "$R/run/sim-ip"
printf 'state=waiting\nweb=http://%s:7380/\nqr=http://%s:7380/c/0123456789abcdef0123456789abcdef\nupdated=%s\n' "$sim_ip" "$sim_ip" "$(date +%s)" > "$R/run/luxcast.state"
printf 'Example Wi-Fi\n-52\n' > "$R/run/sim-wifi"
cp "$LUX/distro/profile/etc/os-release" "$R/etc/os-release"
echo luxmips > "$R/etc/hostname"
printf 'OmniBoot 2611171204 \302\267 DDR3-1066\n' > "$R/etc/luxmips/loader"
echo "16 0" > "$R/var/lib/luxmips/volume"
echo "en" > "$R/var/lib/luxmips/lang"
echo "1" > "$R/var/lib/luxmips/disclaimer"

cp "$LUX/distro/profile/usr/share/luxmips/apps/doom2.app" "$LUX/distro/profile/usr/share/luxmips/apps/terminal.app" \
	"$HERE/apps/console.app" "$R/usr/share/luxmips/apps/"
ln -s "$HERE/lang" "$R/usr/share/luxmips/lang"
for p in doom2 luxterm luxplay; do printf '#!/bin/sh\nexit 0\n' > "$R/usr/local/bin/$p"; chmod +x "$R/usr/local/bin/$p"; done
mkdir -p "$R/root/media"; truncate -s 23M "$R/root/media/test-clip.mp4"	# luxplay's test clips live here (page 2 of Videos)
: > "$R/usr/share/games/doom/DOOM2.WAD"
cp "$LUX/device/usr/local/bin/vf-boot" "$R/usr/local/bin/vf-boot"; chmod +x "$R/usr/local/bin/vf-boot"

uimage() { # file name: a 64-byte legacy uImage header (magic + name at 32) and some body
	python3 - "$1" "$2" <<'EOF'
import sys, struct
hdr = struct.pack(">IIIIIIIBBBB", 0x27051956, 0, 0, 4096, 0x80000000, 0x80000000, 0, 5, 2, 2, 0)
hdr += sys.argv[2].encode()[:32].ljust(32, b"\0")
open(sys.argv[1], "wb").write(hdr + b"\0" * 4096)
EOF
}
uimage "$R/vfboot/vmlinux.uImage" "Linux-7.4.0-rc2-vf320-drm1"
uimage "$R/vfboot/vmlinux.uImage.prev" "Linux-7.4.0-rc2-vf320-audio1-uart1"
: > "$R/vfboot/dtb.bin"; : > "$R/vfboot/dtb_prev.bin"
echo auto > "$R/vfboot/vf320.boot"
echo 7.4.0-rc2-vf320-audio1-uart1 > "$R/vfboot/vmlinux.uImage.prev.version"	# optional sidecar

S="$R/mnt/stick"
mkdir -p "$S/usr/share/sounds" "$S/etc" "$S/lib" "$S/home/1000" "$S/luxmips/usr/share/luxmips" \
	"$S/Movies" "$S/Music/Bach" "$S/Photos/2026"
: > "$S/usr/share/sounds/bell.wav"; : > "$S/luxmips/usr/share/luxmips/intro.wav"; : > "$S/home/1000/clip.mp4"
mk() { truncate -s "$2" "$S/$1"; }
mk "Movies/Big Buck Bunny.mkv" 276M
mk "Movies/Cosmos Laundromat.mp4" 389M
mk "Movies/Sintel (2010).mkv" 412M
mk "Movies/Spring.mp4" 162M
mk "Movies/Tears of Steel.mkv" 365M
mk "Movies/Солярис (1972).mkv" 1580M
mk "Movies/holiday-2026-08.mp4" 88M
mk "Movies/Elephants Dream (the long director's cut, remastered in 2026).mkv" 701M
mk "Movies/Caminandes 3 Llamigos.mp4" 54M
mk "Music/Bach/Goldberg Variations - Aria.flac" 31M
mk "Music/Bach/Cello Suite No. 1 - Prelude.mp3" 6M
mk "Music/Кино - Звезда по имени Солнце.mp3" 9M
mk "Photos/2026/IMG_2041.jpg" 3M
mk "Photos/2026/IMG_2042.jpg" 3M
mk "holiday-trailer.mp4" 12M
touch -d 2026-11-14 "$S/Movies/"*
echo "simulated root: $R"
