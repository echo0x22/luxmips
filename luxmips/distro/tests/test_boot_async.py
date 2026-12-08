"""Run real init scripts in a disposable bwrap root with delayed boot tools.

No device access, real network traffic, mounts or host clock changes. The breaks
this catches are blocking rcS on DHCP/USB swap, retaining rcS's logging pipe in
background workers, reinitializing active zram, and loading a WiFi module from
the wrong kernel release. Requires Linux user namespaces and bubblewrap.
"""

import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import tempfile
import time
import unittest


DISTRO = Path(__file__).resolve().parents[1]
SOURCE = Path(os.environ.get("LUXMIPS_TEST_SOURCE", DISTRO / "profile"))


class BootAsyncTest(unittest.TestCase):
    def setUp(self):
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is required for the disposable test root")
        self.temp = tempfile.TemporaryDirectory(prefix="luxmips-init-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        for directory in ("bin", "etc/init.d", "etc/lux.d", "lib/modules",
                          "sys/class/net/wlan0", "proc/sys/kernel", "run",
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
        (self.root / "proc/modules").write_text("8733bu 1 0 - Live 0x0\n")
        (self.root / "proc/swaps").write_text(
            "Filename\tType\tSize\tUsed\tPriority\n")
        (self.root / "etc/motd").write_text("LuxMIPS init test\n")
        (self.root / "etc/hostname").write_text("luxmips-test\n")
        shutil.copy2(SOURCE / "etc/init.d/rcS", self.root / "etc/init.d/rcS")
        # These hardware/system operations must never reach the host.
        for name in ("busybox", "mountpoint", "mount", "mdev", "hostname",
                     "depmod", "syslogd", "klogd", "wpa_supplicant"):
            self.tool(name, "exit 0\n")
        self.tool("uname", '[ "$1" = -r ] && echo "7.2.9-vf320+"\n')
        self.tool("ip", '[ "$1" = route ] || exit 0\n'
                  '[ -f /run/route-ready ] && echo "default via 192.0.2.1"\n')
        self.tool("dropbearkey", 'while [ "$1" != -f ]; do shift; done\n'
                  'touch "$2"\n')
        self.tool("dropbear", 'touch /run/ssh-started\n')
        self.tool("wget", '[ -f /run/route-ready ] || '
                  '{ touch /run/fetched-without-route; exit 1; }\n'
                  'echo "  Date: Sat, 10 Oct 2026 12:00:00 GMT" >&2\n')
        self.tool("date", 'case " $* " in *" -s "*) '
                  'touch /run/clock-set;; *) echo "test clock";; esac\n')

    def tool(self, name, body):
        path = self.root / "bin" / name
        path.write_text("#!/usr/bin/sh\n" + body)
        path.chmod(0o755)

    def start(self, *dropins):
        for name in dropins:
            dest = self.root / "etc/lux.d" / name
            shutil.copy2(SOURCE / "etc/lux.d" / name, dest)
            dest.chmod(0o755)
        command = ["bwrap", "--unshare-all", "--die-with-parent",
                   "--ro-bind", "/usr", "/usr",
                   "--ro-bind", "/lib", "/lib",
                   "--ro-bind", "/lib64", "/lib64", "--dev", "/dev"]
        for directory in ("bin", "etc", "sys", "proc", "run", "var", "tmp"):
            command += ["--bind", str(self.root / directory), "/" + directory]
        command += ["--bind", str(self.root / "lib/modules"), "/lib/modules"]
        if (self.root / "usr/local").is_dir():   # daemons a drop-in starts from /usr/local
            command += ["--bind", str(self.root / "usr/local"), "/usr/local"]
        command += ["--setenv", "PATH", "/bin:/usr/bin", "/bin/sh", "-c",
                    "/bin/sh /etc/init.d/rcS; touch /run/boot-done; sleep 30"]
        self.started = time.monotonic()
        log = open(self.root / "boot.log", "wb")
        self.addCleanup(log.close)
        self.process = subprocess.Popen(command, stdout=log, stderr=log,
                                        start_new_session=True)
        self.addCleanup(self.stop)

    def stop(self):
        if self.process.poll() is None:
            os.killpg(self.process.pid, signal.SIGKILL)
        self.process.wait()

    def wait_for(self, name, timeout):
        deadline = time.monotonic() + timeout
        path = self.root / "run" / name
        while time.monotonic() < deadline:
            if path.exists():
                return
            if self.process.poll() is not None:
                break
            time.sleep(0.01)
        self.fail(f"{name} absent after {timeout}s; boot log:\n"
                  + (self.root / "boot.log").read_text())

    def wait_for_text(self, name, text, timeout):
        """The worker writes its log line after the fake tool returns: poll, do not race it."""
        deadline = time.monotonic() + timeout
        path = self.root / "run" / name
        while time.monotonic() < deadline:
            if path.exists() and text in path.read_text():
                return
            time.sleep(0.01)
        self.fail(f"{text!r} not in {name} after {timeout}s: "
                  + (path.read_text() if path.exists() else "(absent)"))

    def test_dhcp_does_not_delay_ssh_or_boot(self):
        # Deliberately slow lease acquisition stands in for an absent DHCP peer.
        # PID/lease state stays real filesystem state; the init scripts are intact.
        self.tool("udhcpc", 'echo $$ > /run/udhcpc.wlan0.pid\n'
                  'sleep 3\ntouch /run/route-ready\n')
        self.start("20-net.sh", "30-sshd.sh")
        self.wait_for("boot-done", 1.5)
        elapsed = time.monotonic() - self.started
        self.assertTrue((self.root / "run/ssh-started").exists())
        self.assertFalse((self.root / "run/route-ready").exists())
        self.wait_for("udhcpc.wlan0.pid", 1)
        self.wait_for("route-ready", 4)
        print(f"DHCP delayed 3s: SSH and rcS finished in {elapsed:.3f}s", flush=True)

    def test_timesync_releases_boot_pipe_and_waits_for_route(self):
        self.start("40-time.sh")
        self.wait_for("boot-done", 1.5)
        elapsed = time.monotonic() - self.started
        self.assertFalse((self.root / "run/clock-set").exists())
        self.assertFalse((self.root / "run/fetched-without-route").exists())
        (self.root / "run/route-ready").touch()
        self.wait_for("lux-timesync", 4)
        self.assertTrue((self.root / "run/clock-set").exists())
        self.assertFalse((self.root / "run/fetched-without-route").exists())
        print(f"Route initially absent: rcS finished in {elapsed:.3f}s; "
              "clock set only after route appeared", flush=True)

    def test_usb_swap_does_not_delay_ssh_or_boot(self):
        # sysfs is authoritative for device discovery; swapon itself is faked.
        (self.root / "sys/class/block/sda2").mkdir(parents=True)
        (self.root / "proc/swaps").write_text(
            "Filename\tType\tSize\tUsed\tPriority\n"
            "/dev/zram0\tpartition\t98300\t0\t100\n")
        self.tool("swapon", 'case " $* " in *" /dev/sda2 "*) '
                  'sleep 3; touch /run/usb-swap-ready;; '
                  '*) touch /run/unexpected-swapon;; esac\n')
        self.tool("mkswap", "touch /run/unexpected-mkswap\n")

        self.start("10-swap.sh", "30-sshd.sh")
        self.wait_for("boot-done", 1.5)
        elapsed = time.monotonic() - self.started
        self.assertTrue((self.root / "run/ssh-started").exists())
        self.assertFalse((self.root / "run/usb-swap-ready").exists())
        self.assertFalse((self.root / "run/unexpected-mkswap").exists())
        self.assertFalse((self.root / "run/unexpected-swapon").exists())
        self.wait_for("usb-swap-ready", 4)
        self.assertIn("sda2 raw swap", (self.root / "run/lux-swap.log").read_text())
        print(f"USB swapon delayed 3s: SSH and rcS finished in {elapsed:.3f}s",
              flush=True)

    def test_active_zram_is_not_reformatted_or_reenabled(self):
        (self.root / "proc/swaps").write_text(
            "Filename\tType\tSize\tUsed\tPriority\n"
            "/dev/zram0\tpartition\t98300\t0\t100\n")
        zram_sys = self.root / "sys/block/zram0"
        zram_sys.mkdir(parents=True)
        (zram_sys / "disksize").write_text("100663296\n")
        (zram_sys / "comp_algorithm").write_text("[lzo-rle] lzo\n")
        self.tool("modprobe", "exit 0\n")
        self.tool("mkswap", "touch /run/unexpected-mkswap\n")
        self.tool("swapon", "touch /run/unexpected-swapon\n")

        self.start("10-swap.sh")
        self.wait_for("boot-done", 1.5)
        self.assertFalse((self.root / "run/unexpected-mkswap").exists())
        self.assertFalse((self.root / "run/unexpected-swapon").exists())

    def test_early_menu_probes_follow_dependencies_on_first_boot(self):
        qemu = shutil.which("qemu-mipsel-static")
        busybox = DISTRO / "rootfs/bin/busybox"
        if not qemu or not busybox.is_file():
            self.skipTest("target BusyBox and qemu-mipsel-static are required")
        release = "7.2.9-vf320+"  # uname in this test root
        modules = self.root / "lib/modules" / release
        modules.mkdir()
        # BusyBox reads NUL-terminated modinfo from each file. These fixtures
        # need no target compiler. QEMU user mode rejects module insertion.
        drivers = {"snd-vf320": "snd-pcm", "hc16xx_fb": "cfbcopyarea"}
        for driver, dep in drivers.items():
            (modules / f"{driver}.ko").write_bytes(f"\0depends={dep}\0".encode())
            (modules / f"{dep}.ko").write_bytes(b"\0depends=\0")
        (modules / "modules.dep").write_text("".join(
            f"{driver}.ko: {dep}.ko\n" for driver, dep in drivers.items()))
        shutil.copy2(busybox, self.root / "bin/modutils")
        bb = f"{qemu} -r {release} -0 busybox /bin/modutils"
        self.tool("depmod", f'exec {bb} depmod "$@"\n')
        self.tool("modprobe", f'QEMU_STRACE=1 exec {bb} modprobe "$@" 2>/run/"$1".trace\n')
        apps = self.root / "usr/local/bin"
        apps.mkdir(parents=True)
        for name in ("luxmenu", "luxmenud"):
            (apps / name).symlink_to("/usr/bin/true")
        self.start("57-luxmenu.sh")
        self.wait_for("boot-done", 5)
        for driver, dep in drivers.items():
            with self.subTest(driver=driver):
                trace = (self.root / f"run/{driver}.trace").read_text()
                # load_module opens the .ko with O_CLOEXEC for finit_module;
                # the opens used to read modinfo do not have this flag.
                loads = re.findall(r'openat\([^\n]*?"([^"]+\.ko)",[^\n)]*O_CLOEXEC', trace)
                self.assertEqual(loads, [f"{dep}.ko", f"{driver}.ko"])

    def test_failed_index_refresh_is_retried_then_cached(self):
        modules = self.root / "lib/modules/7.2.9-vf320+"
        modules.mkdir()
        (modules / "driver.ko").touch()
        (modules / "modules.dep.bb").write_text("old\n")
        (modules / ".luxdepmod").write_text("previous module set\n")
        self.tool("depmod", 'echo attempt >> /run/depmod-calls\n'
                  '[ -e /run/can-refresh ] || exit 1\n'
                  'echo fresh > "/lib/modules/$(uname -r)/modules.dep.bb"\n')
        self.tool("mdev", 'cat "/lib/modules/$(uname -r)/modules.dep.bb" > /run/at-coldplug\n')
        for boot, expected in enumerate(("old", "fresh", "fresh")):
            if boot:
                self.stop()
                (self.root / "run/boot-done").unlink()
                (self.root / "run/can-refresh").touch()
            self.start()
            self.wait_for("boot-done", 2)
            self.assertEqual((self.root / "run/at-coldplug").read_text().strip(), expected)
        self.assertEqual((self.root / "run/depmod-calls").read_text().splitlines(),
                         ["attempt", "attempt"])

    def test_hotplug_listener_when_the_kernel_has_no_helper(self):
        # rc1134 has no CONFIG_UEVENT_HELPER, so no /proc/sys/kernel/hotplug to name mdev in.
        self.tool("mdev", 'echo "$*" >> /run/mdev-calls\n')
        self.start()
        self.wait_for("boot-done", 2)
        self.assertEqual((self.root / "run/mdev-calls").read_text().splitlines(), ["-d"])

    def test_mdev_without_listener_mode_still_scans(self):
        self.tool("mdev", 'echo "$*" >> /run/mdev-calls\n[ "$1" != -d ]\n')
        self.start()
        self.wait_for("boot-done", 2)
        self.assertEqual((self.root / "run/mdev-calls").read_text().splitlines(), ["-d", "-s"])

    def test_kernel_hotplug_helper_is_used_when_present(self):
        (self.root / "proc/sys/kernel").mkdir(parents=True, exist_ok=True)
        (self.root / "proc/sys/kernel/hotplug").write_text("\n")
        self.tool("mdev", 'echo "$*" >> /run/mdev-calls\n')
        self.start()
        self.wait_for("boot-done", 2)
        self.assertEqual((self.root / "proc/sys/kernel/hotplug").read_text().strip(),
                         "/sbin/mdev")
        self.assertEqual((self.root / "run/mdev-calls").read_text().splitlines(), ["-s"])

    def test_wifi_fallback_uses_only_running_kernel_module(self):
        (self.root / "proc/modules").write_text("")
        current = self.root / "lib/modules/7.2.9-vf320+/extra/8733bu.ko"
        stale = self.root / "lib/modules/7.2.0-old/extra/8733bu.ko"
        current.parent.mkdir(parents=True)
        stale.parent.mkdir(parents=True)
        current.touch()
        stale.touch()
        self.tool("modprobe", "touch /run/modprobe-attempted; exit 1\n")
        self.tool("insmod", 'echo "$1" > /run/insmod-path\n')
        self.tool("udhcpc", "exit 0\n")

        self.start("20-net.sh")
        self.wait_for("boot-done", 1.5)
        self.wait_for("modprobe-attempted", 1)
        self.wait_for("insmod-path", 1)
        self.assertEqual((self.root / "run/insmod-path").read_text().strip(),
                         "/lib/modules/7.2.9-vf320+/extra/8733bu.ko")

    def test_netwatch_is_detached_from_boot(self):
        # The Wi-Fi watchdog runs forever: it must not hold rcS's logging pipe.
        if not (SOURCE / "etc/lux.d/21-netwatch.sh").exists():
            self.skipTest(f"no 21-netwatch.sh in {SOURCE} (a rootfs built before 2026-11-23)")
        sbin = self.root / "usr/local/sbin"
        sbin.mkdir(parents=True)
        shutil.copy2(SOURCE / "usr/local/sbin/lux-netwatch", sbin / "lux-netwatch")
        self.start("21-netwatch.sh")
        self.wait_for("boot-done", 1.5)
        logs = self.root / "var/log/netwatch"
        deadline = time.monotonic() + 2
        while not logs.is_dir() and time.monotonic() < deadline:
            time.sleep(0.01)
        self.assertTrue(logs.is_dir(), (self.root / "boot.log").read_text())

    def wpa_args(self, lists_syslog_option):
        """Start 20-net.sh with a wpa_supplicant whose -h does or does not list -s."""
        self.tool("wpa_supplicant", 'case " $* " in *" -h "*)\n'
                  + ('  echo "  -s = log output to syslog instead of stdout"\n'
                     if lists_syslog_option else "")
                  + '  exit 255;;\nesac\necho "$*" > /run/wpa-args\n')
        self.tool("udhcpc", "exit 0\n")
        self.start("20-net.sh")
        self.wait_for("boot-done", 1.5)
        self.wait_for("wpa-args", 2)
        return (self.root / "run/wpa-args").read_text().split()

    def test_wpa_supplicant_logs_to_syslog_when_supported(self):
        args = self.wpa_args(True)
        self.assertIn("-s", args)
        self.assertIn("-B", args)
        self.assertIn("-iwlan0", args)
        self.wait_for_text("lux-net.log", "wpa_supplicant up (log: syslog)", 2)

    def test_wpa_supplicant_without_syslog_option_still_starts(self):
        # An unknown option would keep wpa_supplicant from starting: no -s unless -h lists it.
        args = self.wpa_args(False)
        self.assertNotIn("-s", args)
        self.assertIn("-c/etc/wpa_supplicant.conf", args)

    def test_vm_tuning_sets_only_existing_knobs(self):
        vm = self.root / "proc/sys/vm"
        vm.mkdir(parents=True)
        (vm / "swappiness").write_text("60\n")
        (vm / "watermark_boost_factor").write_text("15000\n")
        self.start("11-vm.sh")
        self.wait_for("boot-done", 1.5)
        self.assertEqual((vm / "swappiness").read_text(), "100\n")
        self.assertEqual((vm / "watermark_boost_factor").read_text(), "0\n")
        self.assertIn("vm.swappiness = 100", (self.root / "boot.log").read_text())
        # A kernel without a knob: nothing is created and boot goes on.
        (vm / "watermark_boost_factor").unlink()
        (self.root / "run/boot-done").unlink()
        self.stop()
        self.start("11-vm.sh")
        self.wait_for("boot-done", 1.5)
        self.assertFalse((vm / "watermark_boost_factor").exists())

    def test_slow_wifi_module_load_does_not_delay_ssh_or_boot(self):
        (self.root / "proc/modules").write_text("")
        self.tool("modprobe", "sleep 3\ntouch /run/module-loaded\n")
        self.tool("udhcpc", "exit 0\n")

        self.start("20-net.sh", "30-sshd.sh")
        self.wait_for("boot-done", 1.5)
        elapsed = time.monotonic() - self.started
        self.assertTrue((self.root / "run/ssh-started").exists())
        self.assertFalse((self.root / "run/module-loaded").exists())
        self.wait_for("module-loaded", 4)
        self.wait_for_text("lux-net.log", "8733bu loaded for 7.2.9-vf320+", 2)
        print(f"WiFi module load delayed 3s: SSH and rcS finished in {elapsed:.3f}s",
              flush=True)


if __name__ == "__main__":
    unittest.main()
