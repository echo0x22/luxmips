# LuxMIPS startup regression checks

Run from the repository root:

```sh
python3 -m unittest discover -s luxmips/distro/tests -v
LUXMIPS_TEST_SOURCE="$PWD/luxmips/distro/rootfs" LUXMIPS_TEST_MIPS_SH=1 \
  python3 -m unittest discover -s luxmips/distro/tests -v
```

The checks execute the real `rcS` and drop-ins in a disposable Bubblewrap root.
Hardware commands, DHCP, HTTP and clock setting are mocked; the namespace has
no external network. No device or USB writes occur. The second command uses
the rootfs's actual MIPS BusyBox shell via `qemu-mipsel-static`. Requirements:
Linux user namespaces, `bwrap`, Python 3; QEMU for the second command.

`test_netwatch.py` drives the Wi-Fi watchdog `/usr/local/sbin/lux-netwatch`
(started by `21-netwatch.sh`) through outages on a simulated clock: the fake
`sleep` advances a fake `/proc/uptime` (passed by path in `NETWATCH_SLEEP`,
because BusyBox ash has `sleep` as a builtin), `ping` follows a schedule and the
recovery tools only record their calls. It checks that nothing happens until the
gateway has answered once, the escalation order (reassociate, station restart,
module reload), the reload back-off and cap, giving up with "needs reboot" after
three rounds, when `rmmod` hangs in D state (polled in the background, never
waited on) or when a bus-2 MUSB HS-DMA channel is still wedged after the first
reload, one report per outage with a short snapshot after each step, report
pruning, and that a deliberately downed interface or a new network is left
alone. The USB root-hub unbind/bind step was removed on 2026-11-28 (it left bus
2 dead until reboot); a test checks that nothing is written to the hub driver.
The report helper `lux-wifi-snapshot` is checked with a
fake `devmem` that records every call: reads only, never a register that clears
on read (INTRTX/INTRRX/INTRUSB, the DMA interrupt byte), the FIFOs or INDEX;
bus 2 read twice and bus 1 once; the verdict ("pipe stuck" from the SR/DS latch,
a frozen `urbnum`, a frozen frame counter, or a bulk TXPKTRDY/RXPKTRDY or DMA
ENABLE held in both samples) skips reassociate and restart; the control-endpoint
reads come last. The per-check history line (`/run/netwatch.hist`, 40 lines)
and the once-per-wlan0 `echo 99 > .../sreset` are checked too.
`test_boot_async.py` checks that the watchdog does not hold rcS's pipe, that
20-net.sh passes `-s` to wpa_supplicant only when its `-h` lists it, and that
`11-vm.sh` sets swappiness 100 and watermark_boost_factor 0 only where the
knobs exist.

`test_core_package.py` builds a real Prism payload from the canonical DHCP hook
and checks both manifest and archive mode 0755. It also verifies that the builder
rejects a nonexecutable hook before producing a package. BusyBox udhcpc executes
the hook directly: tests that invoke `sh hook` do not cover this requirement.

On 2026-11-15 the targeted core3 packager copied the profile's 0644 mode, unlike
the full rootfs builder which already applies chmod 0755. DHCP logged a lease
while its hook never configured the address; renew then failed with EADDRNOTAVAIL.
Core 20261115.4 changes only the hook mode to 0755. Earlier artifacts are retained.

## Startup correction, 2026-10-10

`20-net.sh` previously called `udhcpc -b` synchronously. In the checked-in
BusyBox 1.36.1 source (`build/busybox-1.36.1/networking/udhcp/dhcpc.c`), the
defaults at lines 1218–1220 are three discovery attempts, three seconds apart,
then a 20-second retry interval. The `-b` fork occurs in the `leasefail` branch
at lines 1456–1479 or after receiving a lease at lines 1794–1799. It does not
detach before initial acquisition. The drop-in now explicitly backgrounds
`udhcpc -f -S`, redirects all standard descriptors and retains its pidfile,
event script, retry/renewal defaults and logging through rotating syslog
(`/var/log/messages`). The startup message records dispatch, not DHCP success.

`40-time.sh` already backgrounded its worker, but the child inherited `rcS`'s
pipe into `while read`. That reader could not finish until the worker exited.
The worker now redirects stdin from `/dev/null` and output to
`/run/lux-timesync.log`. Its existing default-route wait and HTTP Date logic
are unchanged; `/run/lux-timesync` still records a successful clock update.

Both corrections are applied to `profile/` (the build source) and `rootfs/`
(the assembled tree). `rcS` and `10-swap.sh` are unchanged. Raw `swapon` is
synchronous, but no new-unit timing evidence establishes it as a critical
delay; it was not moved or retuned. The existing full rootfs tarball was not
rebuilt by this change.

Originals, test logs, hashes and an overlay containing only the two changed
drop-ins are in `scratchpad/upgrade-20261010/luxmips/`. With a mock DHCP lease
delayed by 3 seconds, host `rcS` completion changed from **3.027 s to 0.020 s**,
and SSH was started before lease acquisition after the change. With no initial
route, the original time worker held the boot pipe; the corrected script
finished boot before a route was injected and set the clock only afterward.
The MIPS-shell run also passes. These are host scheduling/regression results,
not projector boot-speed measurements or live validation.
