"""Exercise lux-netwatch in a disposable bwrap root with simulated time.

The fake `sleep` advances the fake /proc/uptime instead of waiting (and runs the test's
tick hook), `ping` answers from a schedule, and the recovery tools (wpa_cli, rmmod,
20-net.sh) only record what they were asked to do and may "repair" the network. Nothing
reaches a device or the host's network, modules or clock. Requires bubblewrap;
LUXMIPS_TEST_MIPS_SH=1 runs the watchdog under the target busybox ash (qemu-mipsel-static).
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time
import unittest


DISTRO = Path(__file__).resolve().parents[1]
SOURCE = Path(os.environ.get("LUXMIPS_TEST_SOURCE", DISTRO / "profile"))
GW = "192.0.2.1"
ROUTE_HEADER = ("Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\t"
                "MTU\tWindow\tIRTT\n")


def route(iface=None, gateway=None):
    """/proc/net/route text with an optional default route (little-endian hex words)."""
    if not iface:
        return ROUTE_HEADER
    word = "".join(f"{int(octet):02X}" for octet in reversed(gateway.split(".")))
    return ROUTE_HEADER + f"{iface}\t00000000\t{word}\t0003\t0\t0\t0\t00000000\t0\t0\t0\n"


class NetwatchTest(unittest.TestCase):
    def setUp(self):
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is required for the disposable test root")
        if not (SOURCE / "usr/local/sbin/lux-netwatch").exists():
            self.skipTest(f"no lux-netwatch in {SOURCE} (a rootfs built before 2026-11-23)")
        self.temp = tempfile.TemporaryDirectory(prefix="luxmips-netwatch-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        for directory in ("bin", "etc/lux.d", "proc/net", "sys/class/net/wlan0", "run",
                          "var/log", "tmp"):
            (self.root / directory).mkdir(parents=True, exist_ok=True)
        if os.environ.get("LUXMIPS_TEST_MIPS_SH") == "1":
            if not shutil.which("qemu-mipsel-static"):
                self.skipTest("qemu-mipsel-static is required for target ash")
            shutil.copy2(DISTRO / "rootfs/bin/busybox", self.root / "bin/target-busybox")
            self.tool("sh", "exec /usr/bin/qemu-mipsel-static -0 busybox "
                      "/bin/target-busybox sh \"$@\"\n")
        else:
            (self.root / "bin/sh").symlink_to("/usr/bin/sh")
        shutil.copy2(SOURCE / "usr/local/sbin/lux-netwatch", self.root / "bin/lux-netwatch")
        self.snapshot = SOURCE / "usr/local/sbin/lux-wifi-snapshot"
        if self.snapshot.exists():
            shutil.copy2(self.snapshot, self.root / "bin/lux-wifi-snapshot")
        self.write("proc/uptime", "100.00 90.00\n")
        self.write("proc/net/route", route("wlan0", GW))
        self.write("sys/class/net/wlan0/flags", "0x1003\n")
        # Simulated time: sleep moves the clock and runs the test's scheduled changes.
        # (The report's snapshot runs beside the watchdog's polling: replace the file atomically.)
        self.tool("sleep", 'read -r up rest < /proc/uptime\n'
                  's=${1%%.*}\nup=$((${up%%.*} + ${s:-0}))\n'
                  'echo "$up.00 0.00" > /proc/uptime.$$ && mv /proc/uptime.$$ /proc/uptime\n'
                  '[ -x /run/tick ] && /run/tick "$up"\n'
                  '[ "$1" = 0.5 ] && /usr/bin/sleep 0.02\nexit 0\n')
        for name, text in (("meminfo", "MemTotal: 60000 kB\nMemFree: 1000 kB\n"
                                       "MemAvailable: 19000 kB\n"),
                           ("stat", "cpu 1 2 3 4\nintr 123456 0 0\n"),
                           ("softirqs", "CPU0\nHI: 1\nTIMER: 2\nNET_TX: 3\nNET_RX: 4\n"
                                        "TASKLET: 5\n"),
                           ("vmstat", "pswpin 1\npswpout 2\npgmajfault 3\noom_kill 0\n"),
                           ("buddyinfo", "Node 0, zone Normal 1 2 3 4 5 0 0 0 0 0 0\n"),
                           ("swaps", "Filename\tType\tSize\tUsed\tPriority\n"),
                           ("loadavg", "0.10 0.20 0.30 1/50 99\n"), ("modules", "")):
            self.write("proc/" + name, text)
        # The gateway is silent from /run/down-at on, unless a recovery step repaired it.
        # Each ping is a URB to the dongle, as on the projector (urbnum, when the dongle exists).
        self.tool("ping", 'read -r up rest < /proc/uptime\nup=${up%%.*}\n'
                  'for a; do host=$a; done\necho "$up $host" >> /run/pings\n'
                  'u=/sys/class/net/wlan0/device/../urbnum\n'
                  'if [ -w $u ] && [ ! -e /run/urb-frozen ]; then read -r n < $u; '
                  'echo $((n + 1)) > $u; fi\n'
                  '[ -e /run/fixed ] && exit 0\n'
                  'grep -qx "$host" /run/dead-hosts 2>/dev/null && exit 1\n'
                  'read -r at < /run/down-at 2>/dev/null || exit 0\n[ "$up" -lt "$at" ]\n')
        self.tool("wpa_cli", 'case " $* " in\n'
                  '*" ping "*) [ -e /run/no-wpa-ctrl ] && exit 1; echo PONG;;\n'
                  '*" status "*) echo "wpa_state=$(cat /run/wpa-state 2>/dev/null || echo COMPLETED)";;\n'
                  '*" scan_results "*) echo "bssid / frequency / signal level / flags / ssid"\n'
                  '  cat /run/scan-results 2>/dev/null;;\n'
                  '*" reassociate "*) echo "reassociate $*" >> /run/calls\n'
                  '  [ "$(cat /run/fix 2>/dev/null)" = reassociate ] && touch /run/fixed\n'
                  '  echo OK;;\nesac\nexit 0\n')
        self.tool("rmmod", 'echo "rmmod $*" >> /run/calls\n'
                  '[ -e /run/rmmod-fails ] && exit 1\ntouch /run/unloaded\n')
        net = self.root / "etc/lux.d/20-net.sh"
        net.write_text("#!/usr/bin/sh\necho 20-net.sh >> /run/calls\n"
                       'fix=$(cat /run/fix 2>/dev/null)\n'
                       '[ "$fix" = restart ] && touch /run/fixed\n'
                       '[ "$fix" = reload ] && [ -e /run/unloaded ] && touch /run/fixed\n'
                       'exit 0\n')
        net.chmod(0o755)
        self.tool("ip", 'echo "ip $*" >> /run/ip-calls\n')
        self.tool("ps", 'echo "PID USER VSZ STAT COMMAND"\n')
        self.tool("dmesg", 'echo "[    1.000000] fake kernel line"\n')
        self.tool("sync", "exit 0\n")

    def tool(self, name, body):
        path = self.root / "bin" / name
        path.write_text("#!/usr/bin/sh\n" + body)
        path.chmod(0o755)

    def write(self, relative, text):
        (self.root / relative).write_text(text)

    def tick(self, body):
        """Shell run by the fake sleep with the new uptime in $1 (scheduled changes)."""
        path = self.root / "run/tick"
        path.write_text("#!/usr/bin/sh\n" + body + "\nexit 0\n")
        path.chmod(0o755)

    def devmem(self, values=None):
        """A fake busybox devmem: logs every call, answers from /run/devmem.map ("0xaddr value"),
        and counts the MUSB frame registers up unless the map pins them."""
        if values:
            self.write("run/devmem.map", "".join(f"{a:#x} {v:#x}\n" for a, v in values.items()))
        self.tool("devmem", 'echo "$*" >> /run/devmem-calls\n'
                  '[ $# -eq 2 ] || exit 1\n'
                  'a=$(printf "0x%x" $(($1)))\nv=\n'
                  'if [ -r /run/devmem.map ]; then\n'
                  '  while read -r k val; do [ "$k" = "$a" ] && v=$val; done < /run/devmem.map\nfi\n'
                  'if [ -z "$v" ]; then case $a in 0x1885000c|0x1884400c)\n'
                  '  n=; read -r n 2>/dev/null < /run/frame; v=$((${n:-0} + 7)); echo $v > /run/frame;;\n'
                  'esac; fi\n'
                  'printf "0x%0$(($2 / 4))X\\n" $((${v:-0}))\n')

    def devmem_calls(self):
        path = self.root / "run/devmem-calls"
        return [line.split() for line in path.read_text().splitlines()] if path.exists() else []

    def driver(self, adapters_status="dev status:\n"):
        """The 8733bu driver's proc files and a dongle on USB bus 2, as on the projector."""
        proc = self.root / "proc/net/rtl8733bu/wlan0"
        proc.mkdir(parents=True)
        (proc / "adapters_status").write_text(adapters_status)
        for name, text in (("sreset", ""), ("fwstate", "fwstate=0x9\n"),
                           ("mlmext_state", "pmlmeinfo->state=0x8\n"),
                           ("rx_signal", "rssi:-50\n"),
                           ("trx_info", "free_xmitbuf_cnt=16, free_xmitframe_cnt=256\n"),
                           ("read_reg", "")):
            (proc / name).write_text(text)
        dongle = self.root / "sys/devices/platform/soc/18850000.usb/musb-hdrc.3.auto/usb2/2-1"
        (dongle / "2-1:1.0").mkdir(parents=True)
        for name, text in (("idVendor", "0bda"), ("idProduct", "f72b"), ("devnum", "2"),
                           ("product", "802.11n  WLAN Adapter"), ("urbnum", "1000")):
            (dongle / name).write_text(text + "\n")
        stick = (self.root / "sys/devices/platform/soc/18844000.usb/musb-hdrc.1.auto/usb1/1-1/"
                 "1-1.3/1-1.3:1.0/host0/target0:0:0/0:0:0:0/block/sda")
        stick.mkdir(parents=True)
        (stick / "inflight").write_text("       0        0\n")
        (stick / "stat").write_text("    1200        0    96000      500        0        0"
                                    "        0        0        0      400      500\n")
        (self.root / "sys/block/zram0").mkdir(parents=True)
        (self.root / "sys/block/zram0/mm_stat").write_text("4096 1024 2048 0 2048 0 0 0 0\n")
        devices = self.root / "sys/bus/usb/devices"
        devices.mkdir(parents=True)
        (devices / "2-1").symlink_to("../../../devices/platform/soc/18850000.usb/"
                                     "musb-hdrc.3.auto/usb2/2-1")
        (self.root / "sys/bus/usb/drivers/hub").mkdir(parents=True)
        (self.root / "sys/block/sda").symlink_to(
            "../devices/platform/soc/18844000.usb/musb-hdrc.1.auto/usb1/1-1/1-1.3/1-1.3:1.0/"
            "host0/target0:0:0/0:0:0:0/block/sda")
        net = self.root / "sys/class/net/wlan0"
        (net / "device").symlink_to("../../../devices/platform/soc/18850000.usb/"
                                    "musb-hdrc.3.auto/usb2/2-1/2-1:1.0")
        (net / "ifindex").write_text("3\n")
        (net / "statistics").mkdir()
        for name in ("tx_packets", "rx_packets", "tx_dropped", "tx_errors", "rx_dropped"):
            (net / "statistics" / name).write_text("10\n")
        return proc

    def sandbox(self, *argv, stderr_ok=None, **env):
        command = ["bwrap", "--unshare-all", "--die-with-parent",
                   "--ro-bind", "/usr", "/usr",
                   "--ro-bind", "/lib", "/lib",
                   "--ro-bind", "/lib64", "/lib64", "--dev", "/dev"]
        for directory in ("bin", "etc", "sys", "proc", "run", "var", "tmp"):
            command += ["--bind", str(self.root / directory), "/" + directory]
        # busybox ash has sleep as a builtin: name the fake by path, as the script allows.
        command += ["--setenv", "PATH", "/bin:/usr/bin",
                    "--setenv", "NETWATCH_SLEEP", "/bin/sleep"]
        for key, value in env.items():
            command += ["--setenv", key, str(value)]
        result = subprocess.run(command + list(argv), capture_output=True, text=True,
                                timeout=600)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        if stderr_ok:
            self.assertTrue(all(stderr_ok(line) for line in result.stderr.splitlines()),
                            result.stderr)
        else:
            self.assertEqual(result.stderr, "")
        return result.stdout

    def run_watch(self, checks, **env):
        started = time.monotonic()
        if self.snapshot.exists():
            env.setdefault("NETWATCH_SNAPSHOT", "/bin/lux-wifi-snapshot")
        self.sandbox("/bin/sh", "/bin/lux-netwatch", NETWATCH_ITER=checks, **env)
        return time.monotonic() - started

    def run_snapshot(self, mode, stderr_ok=None):
        if not self.snapshot.exists():
            self.skipTest(f"no lux-wifi-snapshot in {SOURCE}")
        return self.sandbox("/bin/sh", "/bin/lux-wifi-snapshot", mode, stderr_ok=stderr_ok)

    def calls(self):
        path = self.root / "run/calls"
        return path.read_text().splitlines() if path.exists() else []

    def events(self):
        """[(uptime, message)] from the event log."""
        path = self.root / "var/log/netwatch/events"
        if not path.exists():
            return []
        out = []
        for line in path.read_text().splitlines():
            match = re.fullmatch(r"\S+ \S+ up=(\d+)s (.*)", line)
            self.assertIsNotNone(match, line)
            out.append((int(match.group(1)), match.group(2)))
        return out

    def messages(self):
        return [message for _, message in self.events()]

    def reports(self):
        return sorted((self.root / "var/log/netwatch").glob("*.txt"))

    def test_healthy_network_is_only_watched(self):
        self.run_watch(40)
        self.assertEqual(self.calls(), [])
        self.assertEqual(self.messages(), [f"watching gateway {GW}"])
        self.assertEqual(self.reports(), [])
        pings = (self.root / "run/pings").read_text().splitlines()
        self.assertEqual(len(pings), 40)   # one ping per check, nothing else polled
        self.assertTrue(all(line.endswith(" " + GW) for line in pings))

    def test_gateway_that_never_answered_is_never_acted_on(self):
        self.write("run/down-at", "0\n")
        self.run_watch(200)
        self.assertEqual(self.calls(), [])
        self.assertEqual(self.events(), [])

    def test_reassociation_restores_the_link(self):
        self.write("run/down-at", "400\n")
        self.write("run/fix", "reassociate\n")
        self.run_watch(60)
        self.assertEqual(len(self.calls()), 1)
        self.assertIn("-p /run/wpa_supplicant -i wlan0 reassociate", self.calls()[0])
        events = self.events()
        self.assertEqual([m.split(" ")[0] for _, m in events],
                         ["watching", "gateway", "step", "network"], events)
        lost_at, lost = events[1]
        self.assertEqual(lost, f"gateway {GW} silent for 90 s")
        self.assertEqual(lost_at, 475)     # last answer at 385, six silent checks
        self.assertEqual(events[2][1], "step 1: wpa_supplicant reassociate")
        self.assertRegex(events[3][1], r"^network back after \d+ s \(step 1\)$")
        self.assertEqual(len(self.reports()), 1)

    def test_escalation_order_and_one_report_per_outage(self):
        self.write("run/down-at", "400\n")
        self.write("run/fix", "reload\n")
        self.run_watch(80)
        self.assertEqual([call.split(" ")[0] for call in self.calls()],
                         ["reassociate", "20-net.sh", "rmmod", "20-net.sh"])
        self.assertIn("rmmod 8733bu", self.calls())
        steps = [m for m in self.messages() if m.startswith("step")]
        self.assertEqual(steps, ["step 1: wpa_supplicant reassociate",
                                 "step 2: restart wpa_supplicant and DHCP",
                                 "step 3: reload the Wi-Fi module (round 1 of 3)"])
        self.assertRegex(self.messages()[-1], r"^network back after \d+ s \(step 3\)$")
        self.assertFalse(any("rmmod 8733bu failed" in m for m in self.messages()))
        self.assertEqual(len(self.reports()), 1)   # the reload worked: no second report
        ip = (self.root / "run/ip-calls").read_text()
        self.assertIn("ip link set wlan0 down", ip)

    def test_unrecovered_outage_gives_up_after_three_rounds(self):
        self.write("run/down-at", "400\n")
        self.run_watch(800)
        events = self.events()
        reloads = [t for t, m in events if m.startswith("step 3: reload the Wi-Fi module")]
        self.assertEqual(len(reloads), 3, events)
        gaps = [b - a for a, b in zip(reloads, reloads[1:])]
        for gap, want in zip(gaps, [600, 1200]):
            self.assertTrue(want <= gap < want + 20, (gaps, want))
        gave_up = [i for i, (_, m) in enumerate(events) if m.startswith("needs reboot: 3 rounds")]
        self.assertEqual(len(gave_up), 1, events)
        self.assertFalse([m for _, m in events[gave_up[0]:] if m.startswith("step")])
        names = sorted(report.name.split("-", 3)[3] for report in self.reports())
        self.assertEqual(names, ["after-reload.txt", "lost.txt", "needs-reboot.txt"])
        lost = [r for r in self.reports() if r.name.endswith("-lost.txt")][0].read_text()
        for step in (1, 2, 3):
            self.assertIn(f"== after step {step} ", lost)   # a short snapshot after each step

    def test_reload_gap_doubles_up_to_its_cap(self):
        self.write("run/down-at", "400\n")
        self.run_watch(900, NETWATCH_ROUNDS=5, NETWATCH_RELOAD_GAP=600,
                       NETWATCH_RELOAD_GAP_MAX=2400)
        reloads = [t for t, m in self.events() if m.startswith("step 3: reload")]
        gaps = [b - a for a, b in zip(reloads, reloads[1:])]
        self.assertEqual(len(gaps), 4, self.events())
        for gap, want in zip(gaps, [600, 1200, 2400, 2400]):
            self.assertTrue(want <= gap < want + 20, (gaps, want))

    def test_recovery_after_giving_up_is_still_noticed(self):
        self.write("run/down-at", "400\n")
        self.tick('[ "$1" -ge 3000 ] && touch /run/fixed')
        self.run_watch(300)
        messages = self.messages()
        self.assertTrue(any(m.startswith("needs reboot") for m in messages), messages)
        self.assertRegex(messages[-1], r"^network back after \d+ s \(step 3\)$")

    def test_without_wpa_control_socket_it_restarts_the_station(self):
        self.write("run/down-at", "400\n")
        self.write("run/fix", "restart\n")
        (self.root / "run/no-wpa-ctrl").touch()
        self.run_watch(60)
        self.assertEqual(self.calls(), ["20-net.sh"])
        self.assertIn("step 2: restart wpa_supplicant and DHCP", self.messages())

    def test_failed_rmmod_is_logged_and_the_station_still_restarts(self):
        self.write("run/down-at", "400\n")
        (self.root / "run/rmmod-fails").touch()
        self.run_watch(40)
        self.assertEqual([call.split(" ")[0] for call in self.calls()][:4],
                         ["reassociate", "20-net.sh", "rmmod", "20-net.sh"])
        self.assertTrue(any(m.startswith("rmmod 8733bu failed") for m in self.messages()))

    def test_hung_rmmod_ends_in_needs_reboot(self):
        # busybox timeout cannot stop a task in D state: the watchdog must not wait on it.
        self.write("run/down-at", "400\n")
        self.tool("rmmod", 'echo "rmmod $*" >> /run/calls\nmkdir -p /proc/$$\n'
                  'echo "$$ (rmmod) D 1" > /proc/$$/stat\necho usb_kill_urb > /proc/$$/wchan\n'
                  'exec /usr/bin/sleep 600 >/dev/null 2>&1\n')
        self.run_watch(120)
        self.assertEqual([call.split(" ")[0] for call in self.calls()],
                         ["reassociate", "20-net.sh", "rmmod"])   # nothing after the hung rmmod
        messages = self.messages()
        self.assertIn("rmmod 8733bu has not returned after 30 s (state D, wchan usb_kill_urb)",
                      messages)
        self.assertIn("needs reboot: a recovery step hangs in the kernel (no further steps)",
                      messages)
        self.assertEqual(len([m for m in messages if m.startswith("step")]), 3)
        names = sorted(report.name.split("-", 3)[3] for report in self.reports())
        self.assertEqual(names, ["lost.txt", "needs-reboot.txt"])

    def test_wedged_bus2_dma_stops_after_failed_reload_without_hub_unbind(self):
        # Reproduces the USB1 HS-DMA stall (docs/linux/WIFI_HANG_2026-11-28.md): reload leaves dma0 wedged,
        # so netwatch must give up immediately instead of unbinding 2-0:1.0 (which
        # zeroes musb->is_active and kills EP0) or repeating futile reloads.
        self.driver()
        self.devmem({0x18850000 + 0x100 + 16 * 2 + 6: 0xa001,     # ep2 RXCSR: AUTOCLEAR|DMAENAB|RXPKTRDY
                     0x18850000 + 0x100 + 16 * 2 + 8: 0x0195,     # ep2 RXCOUNT: 405 B
                     0x18850000 + 0x100 + 16 * 2 + 12: 0x64,      # ep2 RXTYPE: HS bulk IN ep4
                     0x18850000 + 0x204 + 16 * 0: 0x0629,         # dma0 CNTL: INCR16|EP2|IRQ|RX|EN
                     0x18850000 + 0x204 + 16 * 0 + 8: 0x0195})    # dma0 COUNT: unchanged
        self.write("run/down-at", "400\n")
        self.run_watch(200)
        self.assertEqual([call.split(" ")[0] for call in self.calls()], ["rmmod", "20-net.sh"])
        hub = self.root / "sys/bus/usb/drivers/hub"
        self.assertEqual(list(hub.iterdir()), [])
        messages = self.messages()
        self.assertTrue(any("dma0 cntl 0x0629" in m and m.endswith(": steps 1-2 skipped")
                            for m in messages), messages)
        self.assertTrue(any(m.startswith("needs reboot: bus-2 MUSB HS-DMA still wedged after reload")
                            for m in messages), messages)
        self.assertFalse(any("has not returned" in m for m in messages), messages)
        names = sorted(report.name.split("-", 3)[3] for report in self.reports())
        self.assertEqual(names, ["after-reload.txt", "lost.txt"])

    def test_driver_latch_skips_reassociate_and_restart(self):
        self.driver(adapters_status="dev status: SR\n")
        self.write("run/down-at", "400\n")
        self.write("run/fix", "reload\n")
        self.run_watch(60)
        self.assertEqual([call.split(" ")[0] for call in self.calls()], ["rmmod", "20-net.sh"])
        self.assertTrue(any(m.startswith("pipe stuck: driver latch (SR/DS)") and
                            m.endswith(": steps 1-2 skipped") for m in self.messages()),
                        self.messages())

    def test_stuck_bulk_out_registers_skip_reassociate_and_restart(self):
        self.driver()
        self.devmem({0x18850000 + 0x100 + 16 * 2 + 2: 0x2003,     # ep2 TXCSR: TXPKTRDY held
                     0x18850000 + 0x100 + 16 * 2 + 10: 0x62})      # ep2 TXTYPE: HS bulk to ep 2
        self.write("run/down-at", "400\n")
        self.write("run/fix", "reload\n")
        self.run_watch(60)
        self.assertEqual([call.split(" ")[0] for call in self.calls()], ["rmmod", "20-net.sh"])
        self.assertTrue(any("ep2 txcsr 0x2003 txtype 0x62 in both samples" in m
                            for m in self.messages()), self.messages())

    def test_history_line_per_check_and_driver_counters_switched_on_once(self):
        self.driver()
        # The driver: writing 99 makes its counters readable; a reload brings a new wlan0.
        self.tick('s=/proc/net/rtl8733bu/wlan0/sreset\n'
                  '[ "$(cat $s)" = 99 ] && printf "self_dect_tx_cnt:0\\nself_dect_rx_cnt:2\\n'
                  'self_dect_fw_cnt:0\\ntx_dma_status_cnt:0\\nrx_dma_status_cnt:1\\n" > $s\n'
                  '[ "$1" -ge 600 ] && [ ! -e /run/reloaded ] && touch /run/reloaded && '
                  ': > $s && echo 4 > /sys/class/net/wlan0/ifindex')
        self.run_watch(50)
        self.assertEqual([m for m in self.messages() if m.startswith("driver hang counters")],
                         ["driver hang counters on (wlan0 ifindex 3)",
                          "driver hang counters on (wlan0 ifindex 4)"])
        lines = (self.root / "run/netwatch.hist").read_text().splitlines()
        self.assertEqual(len(lines), 40)
        self.assertRegex(lines[-1], r"^up=\d+ avail=19000 urb=10\d\d tx=10 rx=10 sda_rd=1200 "
                         r"sda_sect=96000 sr_tx=0 sr_rx=2 sr_txdma=0 sr_rxdma=1$")
        self.assertEqual(len((self.root / "run/pings").read_text().splitlines()), 50)
        self.assertEqual(self.calls(), [])

    def test_interface_switched_off_on_purpose_is_left_alone(self):
        self.write("run/down-at", "400\n")
        self.tick('[ "$1" -ge 400 ] && echo 0x1002 > /sys/class/net/wlan0/flags')
        self.run_watch(100)
        self.assertEqual(self.calls(), [])

    def test_access_point_that_went_away_is_left_alone(self):
        # The user switched the hotspot off: the station scans and still hears other networks.
        self.write("run/down-at", "400\n")
        self.write("run/wpa-state", "SCANNING\n")
        self.write("run/scan-results", "02:00:00:00:00:01\t5220\t-73\t[ESS]\tOther\n")
        self.run_watch(100)
        self.assertEqual(self.calls(), [])
        self.assertEqual(self.reports(), [])
        self.assertEqual(self.messages(),
                         [f"watching gateway {GW}",
                          "not connected to an access point (wpa_state=SCANNING) and other "
                          "networks are in range: nothing to repair"])

    def test_joining_another_network_after_the_access_point_went_away(self):
        other = "198.51.100.1"
        self.write("run/down-at", "400\n")
        self.write("run/wpa-state", "SCANNING\n")
        self.write("run/scan-results", "02:00:00:00:00:01\t5220\t-73\t[ESS]\tOther\n")
        self.write("run/route.new", route("wlan0", other))
        self.tick('[ "$1" -ge 700 ] && [ -e /run/route.new ] && '
                  'mv /run/route.new /proc/net/route && echo COMPLETED > /run/wpa-state '
                  '&& touch /run/fixed')
        self.run_watch(100)
        self.assertEqual(self.calls(), [])
        self.assertEqual(self.messages()[-1], f"watching gateway {other}")

    def test_station_that_hears_no_network_at_all_is_still_repaired(self):
        # The real hang (2026-11-26, 11-28): the driver reports the link lost and scans find
        # nothing, because the USB receive pipe is dead.
        self.write("run/down-at", "400\n")
        self.write("run/wpa-state", "SCANNING\n")
        self.write("run/fix", "reload\n")
        self.run_watch(80)
        calls = self.calls()
        self.assertTrue(calls and calls[0].startswith("reassociate"), calls)
        self.assertIn("rmmod 8733bu", calls)
        self.assertEqual(len(self.reports()), 1)

    def test_access_point_loss_that_turns_into_a_dead_radio_is_repaired(self):
        self.write("run/down-at", "400\n")
        self.write("run/wpa-state", "SCANNING\n")
        self.write("run/scan-results", "02:00:00:00:00:01\t5220\t-73\t[ESS]\tOther\n")
        self.tick('[ "$1" -ge 700 ] && rm -f /run/scan-results')
        self.run_watch(100)
        self.assertTrue(self.calls() and self.calls()[0].startswith("reassociate"))
        self.assertIn("not connected to an access point (wpa_state=SCANNING) and other "
                      "networks are in range: nothing to repair", self.messages())

    def test_new_network_waits_for_its_gateway(self):
        other = "198.51.100.1"
        self.write("run/dead-hosts", other + "\n")
        self.write("run/route.new", route("wlan0", other))
        self.tick('[ "$1" -ge 400 ] && [ -e /run/route.new ] && '
                  'mv /run/route.new /proc/net/route')
        self.run_watch(100)
        self.assertEqual(self.calls(), [])
        self.assertIn(f"gateway is now {other}: waiting for its first answer",
                      self.messages())

    def test_lost_default_route_counts_as_silence(self):
        self.write("run/route.new", route())
        self.tick('[ "$1" -ge 400 ] && [ -e /run/route.new ] && '
                  'mv /run/route.new /proc/net/route')
        self.run_watch(30)
        self.assertTrue(self.calls() and self.calls()[0].startswith("reassociate"))

    def test_route_of_another_interface_is_ignored(self):
        self.write("proc/net/route", route("eth0", GW))
        self.run_watch(30)
        self.assertEqual(self.events(), [])
        self.assertFalse((self.root / "run/pings").exists())

    def test_report_contents_and_pruning(self):
        logs = self.root / "var/log/netwatch"
        logs.mkdir(parents=True)
        for index in range(14):
            old = logs / f"20260101-0000{index:02d}-up1-lost.txt"
            old.write_text("old\n")
            os.utime(old, (1_700_000_000 + index, 1_700_000_000 + index))
        self.write("run/down-at", "400\n")
        self.write("run/fix", "reassociate\n")
        self.run_watch(40)
        reports = self.reports()
        self.assertEqual(len(reports), 12)
        new = [r for r in reports if r.read_text() != "old\n"]
        self.assertEqual(len(new), 1)
        self.assertRegex(new[0].name, r"^\d{8}-\d{6}-up475-lost\.txt$")
        text = new[0].read_text()
        self.assertIn(f"gateway {GW} silent since uptime 385 s", text)
        for section in ("-- history", "-- link", "-- processes", "-- usb",
                        "== lux-wifi-snapshot full", "-- memory", "== verdict: pipe moving",
                        "-- kernel log", "-- syslog"):
            self.assertIn(section, text)
        self.assertNotIn("-- interrupts", text)     # per-line counts are always 0 on this SoC
        self.assertIn("fake kernel line", text)

    def test_report_order_and_register_reads(self):
        proc = self.driver()
        self.devmem()
        self.write("run/down-at", "400\n")
        self.write("run/fix", "reassociate\n")
        self.run_watch(40)
        reports = self.reports()
        self.assertEqual(len(reports), 1)
        text = reports[0].read_text()
        order = ["-- history", "-- usb", "-- driver state", "-- musb bus 2 (Wi-Fi), sample 1",
                 "-- musb bus 2, sample 2", "-- musb bus 1", "-- sys words",
                 f"-- ping {GW}: no answer", "== verdict: pipe moving", "-- memory",
                 "-- threads", "-- wpa_supplicant", "-- dongle registers", "reg 0x1cc:",
                 "-- kernel log", "-- syslog"]
        where = [text.find(marker) for marker in order]
        self.assertTrue(all(i >= 0 for i in where), list(zip(order, where)))
        self.assertEqual(where, sorted(where), list(zip(order, where)))
        self.assertIn("2-1 0bda:f72b dev 2 802.11n  WLAN Adapter", text)
        self.assertRegex(text, r"\nurbnum 10\d\d\n")
        self.assertEqual((proc / "read_reg").read_text(), "1cc 4\n")
        self.assert_read_only(self.devmem_calls())

    def assert_read_only(self, calls):
        """Every devmem call is a read of a register that does not clear on read."""
        self.assertTrue(calls)
        buses = (0x18850000, 0x18844000)
        allowed = {(a, 32) for a in (0x18800034, 0x18800038, 0x1880003c, 0x18800064,
                                     0x1880007c, 0x18800080, 0x18800084)}
        for b in buses:
            allowed |= {(b + 0x01, 8), (b + 0x60, 8), (b + 0x0c, 16), (b + 0x06, 16),
                        (b + 0x08, 16), (b + 0x0b, 8)}
            for n in range(6):
                e = b + 0x100 + 16 * n
                allowed |= {(e + 2, 16), (e + 6, 16), (e + 8, 16), (e + 10, 8), (e + 12, 8),
                            (b + 0x80 + 8 * n, 8), (b + 0x84 + 8 * n, 8)}
            for c in range(8):
                d = b + 0x204 + 16 * c
                allowed |= {(d, 16), (d + 4, 32), (d + 8, 32)}
        for call in calls:
            self.assertEqual(len(call), 2, call)          # never a write
            address, width = int(call[0], 0), int(call[1])
            self.assertIn((address, width), allowed, call)
            first, last = address, address + width // 8
            for b in buses:   # INTRTX/INTRRX, INTRUSB, INDEX, FIFOs, DMA interrupt byte
                for lo, hi in ((0x02, 0x06), (0x0a, 0x0b), (0x0e, 0x0f), (0x20, 0x60),
                               (0x200, 0x204)):
                    self.assertFalse(first < b + hi and b + lo < last, call)

    def test_snapshot_full_reads_bus_2_twice_and_bus_1_once(self):
        self.driver()
        self.devmem()
        out = self.run_snapshot("full")
        calls = self.devmem_calls()
        self.assert_read_only(calls)
        bus2 = [c for c in calls if 0x18850000 <= int(c[0], 0) < 0x18851000]
        bus1 = [c for c in calls if 0x18844000 <= int(c[0], 0) < 0x18845000]
        self.assertEqual((len(bus2), len(bus1)), (146, 73))
        self.assertIn("== verdict: pipe moving", out)
        self.assertEqual(len((self.root / "run/pings").read_text().splitlines()), 1)

    def test_snapshot_verdicts(self):
        self.driver()
        self.devmem({0x1885000c: 0x123,                          # bus-2 FRAME stands still
                     0x18850000 + 0x204 + 16 * 1: 0x2b,          # DMA 1 enabled ...
                     0x18850000 + 0x204 + 16 * 1 + 8: 0x200,     # ... and its count unchanged
                     0x18850000 + 0x100 + 16 * 1 + 6: 0xa001,    # ep1 RXCSR: RXPKTRDY held
                     0x18850000 + 0x100 + 16 * 1 + 12: 0x61,     # ep1 RXTYPE: HS bulk
                     0x18844000 + 0x100 + 16 * 3 + 2: 0x2003,    # bus 1 is not judged
                     0x18844000 + 0x100 + 16 * 3 + 10: 0x63})
        out = self.run_snapshot("quick")
        verdict = [line for line in out.splitlines() if line.startswith("== verdict")]
        self.assertEqual(verdict, ["== verdict: pipe stuck: bus-2 frame counter stands at 0x0123; "
                                   "ep1 rxcsr 0xA001 rxcount 0x0000 rxtype 0x61 in both samples; "
                                   "dma1 cntl 0x002B addr 0x00000000 count 0x00000200 in both "
                                   "samples"])
        self.assertNotIn("-- dongle registers", out)   # quick: no reads over EP0
        self.assertFalse((self.root / "run/pings").exists())

    def test_snapshot_no_urb_in_ten_seconds_is_stuck(self):
        self.driver()
        (self.root / "run/urb-frozen").touch()
        out = self.run_snapshot("full")
        self.assertIn("== verdict: pipe stuck: no URB submitted in 10 s (urbnum 1000)\n", out)

    def test_snapshot_without_driver_or_devmem(self):
        out = self.run_snapshot("full", stderr_ok=lambda line: line.startswith(
            ("cat: /sys/", "cat: can't open '/sys/")))       # no wlan0 statistics, no stick
        self.assertIn("no /proc/net/rtl8733bu/wlan0 (driver not loaded)", out)
        self.assertIn("(no devmem: registers not read)", out)
        self.assertIn("== verdict: pipe moving", out)

    def test_disable_file_stops_it(self):
        (self.root / "etc/lux-netwatch.disable").touch()
        self.run_watch(5)
        self.assertFalse((self.root / "var/log/netwatch").exists())
        self.assertFalse((self.root / "run/pings").exists())


if __name__ == "__main__":
    unittest.main()
