"""Unpack the initramfs of a built kernel and run its /init under qemu-user.

    python3 test_initramfs_init.py --uimage OUT/vmlinux.uImage [--cpio usr/initramfs_data.cpio]
                                   [--busybox-sha256 HEX] [--log FILE]
    INITRAMFS_UIMAGE=OUT/vmlinux.uImage python3 -m unittest test_initramfs_init

The embedded newc archive is taken from the uImage itself (gzip payload -> vmlinux.bin -> the
gzip-compressed .init.ramfs), unpacked, and its /init runs as PID 1 of a user, mount, PID and
network namespace, chrooted into a tmpfs, with the archive's own static MIPS BusyBox executed by
qemu-mipsel through binfmt_misc. Nothing needs root and nothing touches a real disk:

  * /dev is a tmpfs; devtmpfs cannot be mounted there, so /init's attempt fails quietly as it
    would on a kernel without devtmpfs, and /dev/sda3 is a bind of a host block device node
    that is only stat()ed. There is no console device: cttyhack finds none and runs the RAM
    shell on the inherited stdin/stdout, which carry the rescue commands;
  * f2fs cannot be mounted in a user namespace. A logging wrapper (/sbin/mount, ahead of /bin in
    ash's default PATH) turns "mount -t f2fs /dev/sda3 /newroot" into a move of a prepared tmpfs
    stick; every other call goes to the real applet unchanged. /proc/cmdline is replaced by the
    scenario's command line the same way;
  * every external command /init runs goes through such a wrapper and is recorded with its
    arguments, so the trace is the applet calls of the boot path.

Scenarios: no stick (the 30 x 0.3 s wait, then the RAM shell with its rescue commands), a stick
that appears after 2 s, lux.rootdir=/luxmips (switch_root into the subdirectory with the volume
at /mnt/stick), the plain sda3 root, a lux.rootdir without sbin/init, and a failing f2fs mount.
After switch_root a stand-in /sbin/init on the stick reports PID, command line and mounts.
"""
import argparse
import gzip
import hashlib
import os
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import zlib

QEMU = shutil.which("qemu-mipsel-static") or shutil.which("qemu-mipsel")
# the VF320's CPU is a 74Kc (MIPS32r2 with DSP ASE r2); QEMU's closest model has an FPU as well
os.environ.setdefault("QEMU_CPU", "74Kf")
UNSHARE = shutil.which("unshare")
CHROOT = shutil.which("chroot") or "/usr/sbin/chroot"
CMDLINE = ("console=ttyS0,115200 vt.global_cursor_default=0 earlycon=uart8250,mmio,0x18818300,115200n8 "
           "noulri rdhwr_noopt lux.rootdir=/luxmips mem=71M mem=16M@112M usb-storage.delay_use=0")
# Commands /init runs. Builtins of the shell (with ASH_ECHO/ASH_TEST/ASH_SLEEP) are listed too: the
# applet list must have them so that the same names work when typed in the RAM shell.
INIT_APPLETS = {"sh", "mount", "umount", "mkdir", "cat", "uname", "setsid", "cttyhack",
                "switch_root", "sleep", "echo", "test", "["}
SHELL_BUILTINS = {"echo", "test", "[", "sleep", "exec", "true", "for", "case", "while"}
WRAPPED = ("mount", "umount", "mkdir", "cat", "uname", "setsid", "cttyhack", "switch_root", "sleep")
RESCUE = r"""echo RESCUE-START
ls -l /bin/mount
ls /bin > /dev/null && echo ls-ok
cat /proc/cmdline
echo math=$((6 * 7))
mkdir -p /mnt && mount -t tmpfs scratch /mnt && echo tmpfs-ok
dd if=/dev/zero of=/mnt/t bs=64k count=64 conv=fsync 2>/dev/null && ls -l /mnt/t
cp /mnt/t /mnt/u && mv /mnt/u /mnt/v && ln -s v /mnt/w && rm /mnt/t /mnt/v /mnt/w && rmdir /mnt/x 2>/dev/null; echo files-ok
umount /mnt && echo umount-ok
ps > /dev/null && echo ps-ok
echo hello | grep -q hell && echo grep-ok
uname -s -m
lsmod > /dev/null 2>&1; echo lsmod-rc=$?
for a in sync chroot insmod rmmod mknod dmesg kill reboot poweroff halt; do command -v $a; done
echo RESCUE-END
"""


# --------------------------------------------------------------------------------------------
# Getting the archive out of the kernel image
# --------------------------------------------------------------------------------------------
def uimage_payload(path):
    data = Path(path).read_bytes()
    magic, hcrc, _time, size, load, entry, dcrc, _os, arch, kind, comp = struct.unpack(">7I4B", data[:32])
    assert magic == 0x27051956, "not a uImage"
    header = bytearray(data[:64])
    header[4:8] = bytes(4)
    assert zlib.crc32(header) == hcrc and zlib.crc32(data[64:64 + size]) == dcrc, "uImage CRC"
    assert comp == 1, "expected a gzip uImage"
    return gzip.decompress(data[64:64 + size])


def embedded_cpio(vmlinux_bin):
    """The first gzip stream in the image that inflates to a newc archive ending in TRAILER!!!."""
    pos = 0
    while True:
        pos = vmlinux_bin.find(b"\x1f\x8b\x08", pos)
        if pos < 0:
            raise AssertionError("no gzip-compressed newc initramfs in the kernel image")
        try:
            inflater = zlib.decompressobj(16 + zlib.MAX_WBITS)
            data = inflater.decompress(vmlinux_bin[pos:pos + (64 << 20)])
            if data.startswith(b"070701") and b"TRAILER!!!" in data:
                return data, pos
        except zlib.error:
            pass
        pos += 1


def parse_newc(cpio):
    entries, pos = [], 0
    while True:
        assert cpio[pos:pos + 6] == b"070701", f"bad newc header at {pos}"
        f = [int(cpio[pos + 6 + 8 * i:pos + 14 + 8 * i], 16) for i in range(13)]
        _ino, mode, uid, gid, _nlink, mtime, size, _dmaj, _dmin, rmaj, rmin, namesize, _chk = f
        name = cpio[pos + 110:pos + 110 + namesize - 1].decode()
        start = (pos + 110 + namesize + 3) & ~3
        body = cpio[start:start + size]
        pos = (start + size + 3) & ~3
        if name == "TRAILER!!!":
            return entries
        entries.append(dict(name=name.lstrip("/") or ".", mode=mode, uid=uid, gid=gid,
                            mtime=mtime, data=body, rdev=(rmaj, rmin)))


def unpack(entries, dest):
    nodes = []
    for e in entries:
        target = dest / e["name"]
        kind = stat.S_IFMT(e["mode"])
        if kind == stat.S_IFDIR:
            target.mkdir(parents=True, exist_ok=True)
        elif kind == stat.S_IFREG:
            target.write_bytes(e["data"])
        elif kind == stat.S_IFLNK:
            os.symlink(e["data"].rstrip(b"\0").decode(), target)
        elif kind in (stat.S_IFCHR, stat.S_IFBLK):
            nodes.append((e["name"], "c" if kind == stat.S_IFCHR else "b", *e["rdev"]))
            continue
        else:
            raise AssertionError(f"unexpected cpio entry {e['name']} mode {e['mode']:o}")
        if kind != stat.S_IFLNK:
            os.chmod(target, stat.S_IMODE(e["mode"]) | (0o700 if kind == stat.S_IFDIR else 0o600))
    return nodes


# --------------------------------------------------------------------------------------------
# Running /init
# --------------------------------------------------------------------------------------------
SHIM = """#!/bin/sh
echo "${0##*/} $*" >> /.trace
if [ "${0##*/}" = mount ]; then
\tcase "$*" in
\t"-t f2fs /dev/sda3 /newroot")
\t\t[ -e /.f2fs-fails ] || exec /bin/busybox mount --move /.stick /newroot ;;
\t"-t proc proc /proc")
\t\t/bin/busybox mount -t proc proc /proc || exit
\t\texec /bin/busybox mount --bind /.cmdline /proc/cmdline ;;
\tesac
fi
exec /bin/busybox "${0##*/}" "$@"
"""
FAKE_INIT = """#!/bin/sh
echo "FAKE-INIT root=%s pid=$$"
echo "FAKE-CMDLINE $(/bin/busybox cat /proc/cmdline)"
while read -r dev mnt kind rest; do echo "FAKE-MNT $mnt $kind"; done < /proc/self/mounts
[ -d /mnt/stick/luxmips ] && echo FAKE-STICK-VISIBLE
echo FAKE-INIT-END
"""
SETUP = r"""set -eu
W=$1
R=$W/root
mkdir -p "$R"
mount -t tmpfs -o mode=0755,size=64m rootfs "$R"
cp -a "$W/../initramfs/." "$R/"
mkdir -p "$R/sbin"
for a in $WRAPPED; do cp "$W/../shim" "$R/sbin/$a"; chmod 0755 "$R/sbin/$a"; done
: > "$R/.trace"; mount --bind "$W/trace" "$R/.trace"
cp "$W/cmdline" "$R/.cmdline"
[ ! -e "$W/f2fs-fails" ] || : > "$R/.f2fs-fails"
mount -t tmpfs -o mode=0755 devfs "$R/dev"
# no /dev/tty: after setsid there is no controlling terminal, so cttyhack looks for the console
for n in null zero; do : > "$R/dev/$n"; mount --bind "/dev/$n" "$R/dev/$n"; done
: > "$R/dev/console"; mount --bind /dev/null "$R/dev/console"
hostname luxmips 2>/dev/null || echo luxmips > /proc/sys/kernel/hostname
if [ -d "$W/stick" ]; then
	mkdir "$R/.stick"
	mount -t tmpfs -o mode=0755 vf320root "$R/.stick"
	cp -a "$W/stick/." "$R/.stick/"
fi
case "$SDA3" in
now) : > "$R/dev/sda3"; mount --bind "$BLOCK" "$R/dev/sda3" ;;
late) ( sleep 2; : > "$R/dev/sda3"; mount --bind "$BLOCK" "$R/dev/sda3" ) & ;;
esac
exec env -i HOME=/ TERM=linux QEMU_CPU="$QEMU_CPU" "$CHROOT" "$R" /init
"""


def block_device():
    for name in sorted(os.listdir("/dev")):
        path = "/dev/" + name
        if name.startswith(("loop", "zram", "ram")) and stat.S_ISBLK(os.stat(path).st_mode):
            return path
    for name in sorted(os.listdir("/dev")):
        if stat.S_ISBLK(os.lstat("/dev/" + name).st_mode):
            return "/dev/" + name
    raise unittest.SkipTest("no host block device node to stand in for /dev/sda3")


class Run:
    def __init__(self, work, name, cmdline=CMDLINE, sda3="none", stick=None, f2fs_fails=False,
                 stdin="", until=None, timeout=60):
        self.dir = work / name
        self.dir.mkdir()
        (self.dir / "trace").write_text("")
        (self.dir / "cmdline").write_text(cmdline + "\n")
        if f2fs_fails:
            (self.dir / "f2fs-fails").write_text("")
        if stick:
            stick(self.dir / "stick")
        self.cmdline = cmdline
        env = dict(os.environ, WRAPPED=" ".join(WRAPPED), SDA3=sda3, BLOCK=block_device(), CHROOT=CHROOT)
        cmd = [UNSHARE, "--user", "--map-root-user", "--mount", "--pid", "--net", "--uts", "--fork",
               "--kill-child", "--propagation", "private", "sh", "-c", SETUP, "setup", str(self.dir)]
        self.start = time.monotonic()
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, env=env)
        self.lines, self.stamps, done = [], {}, threading.Event()

        def reader():
            for raw in proc.stdout:
                line = raw.decode(errors="replace").rstrip("\n")
                self.stamps.setdefault(line, time.monotonic() - self.start)
                self.lines.append(line)
                if until and until in line:
                    done.set()
            done.set()
        thread = threading.Thread(target=reader, daemon=True)
        thread.start()
        try:
            proc.stdin.write(stdin.encode())
            proc.stdin.close()
        except BrokenPipeError:
            pass
        finished = done.wait(timeout)
        if proc.poll() is None:
            proc.kill()     # unshare --fork ignores SIGTERM; --kill-child then kills the namespace
        try:
            proc.wait(10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        thread.join(5)
        self.timed_out = not finished
        self.output = "\n".join(self.lines)
        self.trace = [line for line in (self.dir / "trace").read_text().splitlines() if line]

    def at(self, text):
        return next((t for line, t in self.stamps.items() if text in line), None)


def make_stick(luxmips=True, debian=True):
    def build(root):
        for sub, label in (("luxmips", "luxmips"), ("", "debian")):
            if (sub and not luxmips) or (not sub and not debian):
                continue
            base = root / sub
            for d in ("bin", "sbin", "proc", "sys", "dev", "mnt"):
                (base / d).mkdir(parents=True, exist_ok=True)
            shutil.copyfile(TREE / "bin/busybox", base / "bin/busybox")
            os.chmod(base / "bin/busybox", 0o755)
            os.symlink("busybox", base / "bin/sh")
            (base / "sbin/init").write_text(FAKE_INIT % label)
            os.chmod(base / "sbin/init", 0o755)
        if not luxmips:
            (root / "luxmips").mkdir(exist_ok=True)
    return build


TREE = None
LOG = []


def log(text):
    LOG.append(text)


class InitramfsInit(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        global TREE
        image = os.environ.get("INITRAMFS_UIMAGE")
        if not image:
            raise unittest.SkipTest("set INITRAMFS_UIMAGE to a built vmlinux.uImage")
        if not (QEMU and UNSHARE):
            raise unittest.SkipTest("needs qemu-mipsel(-static) and unshare")
        binfmt = Path("/proc/sys/fs/binfmt_misc/qemu-mipsel")
        if not binfmt.is_file() or "flags: " not in binfmt.read_text() or "F" not in binfmt.read_text().split("flags: ")[1].split()[0]:
            raise unittest.SkipTest("needs qemu-mipsel registered in binfmt_misc with the F flag")
        cpio, offset = embedded_cpio(uimage_payload(image))
        log(f"uImage {image}: newc archive at vmlinux.bin+{offset:#x}, {len(cpio)} bytes, "
            f"sha256 {hashlib.sha256(cpio).hexdigest()}")
        reference = os.environ.get("INITRAMFS_CPIO")
        if reference:
            assert Path(reference).read_bytes() == cpio, "embedded archive differs from INITRAMFS_CPIO"
            log(f"identical to {reference}")
        scratch = Path(os.environ.get("INITRAMFS_WORK") or tempfile.gettempdir())
        cls.tmp = tempfile.TemporaryDirectory(prefix="initramfs-test-", dir=scratch)
        cls.work = Path(cls.tmp.name)
        TREE = cls.work / "initramfs"
        TREE.mkdir()
        cls.entries = parse_newc(cpio)
        cls.nodes = unpack(cls.entries, TREE)
        (cls.work / "shim").write_text(SHIM)
        cls.busybox = TREE / "bin/busybox"
        cls.applets = set(subprocess.check_output([QEMU, str(cls.busybox), "--list"], text=True).split())

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def scenario(self, name, **kw):
        run = Run(self.work, name, **kw)
        end = run.at(kw["until"]) if kw.get("until") else None
        log(f"\n== {name} ({'timeout' if run.timed_out else 'finished'}"
            + (f", end marker after {end:.2f} s" if end is not None else "") + ")")
        log("-- trace (external commands run by /init, in order):")
        log("\n".join("   " + line for line in run.trace))
        log("-- console:")
        log("\n".join("   " + line for line in run.lines))
        self.assertFalse(run.timed_out, f"{name}: no end marker\n{run.output}")
        return run

    # ---- static ------------------------------------------------------------------------------
    def test_00_archive(self):
        names = {e["name"] for e in self.entries}
        for need in ("init", "bin/busybox", "bin/sh", "dev", "proc", "sys", "tmp", "root"):
            self.assertIn(need, names)
        self.assertIn(("dev/console", "c", 5, 1), self.nodes)
        self.assertEqual(os.readlink(TREE / "bin/sh"), "/bin/busybox")
        self.assertTrue((TREE / "init").read_text().startswith("#!/bin/busybox sh\n"))
        info = subprocess.check_output(["file", "-b", str(self.busybox)], text=True)
        self.assertIn("statically linked", info)
        self.assertIn("MIPS", info)
        banner = subprocess.run([QEMU, str(self.busybox)], capture_output=True, text=True).stdout.splitlines()[0]
        log(f"busybox: {len(self.busybox.read_bytes())} bytes, sha256 "
            f"{hashlib.sha256(self.busybox.read_bytes()).hexdigest()}; {banner}")
        log(f"applets ({len(self.applets)}): {' '.join(sorted(self.applets))}")
        want = os.environ.get("INITRAMFS_BUSYBOX_SHA256")
        if want:
            self.assertEqual(hashlib.sha256(self.busybox.read_bytes()).hexdigest(), want)

    def test_01_applets(self):
        missing = INIT_APPLETS - self.applets
        self.assertFalse(missing, f"init needs applets the archive's BusyBox lacks: {missing}")
        # what the RAM shell banner tells the user to type
        self.assertTrue({"dd", "mount", "umount"} <= self.applets)
        script = (TREE / "init").read_text()
        for word in INIT_APPLETS - {"sh", "echo", "test", "["}:
            self.assertIn(word, script)
        start = time.monotonic()
        subprocess.run([QEMU, str(self.busybox), "sleep", "0.3"], check=True)
        took = time.monotonic() - start
        log(f"busybox sleep 0.3: {took:.3f} s")
        self.assertGreater(took, 0.28, "fractional sleep returned early: the 30 x 0.3 s wait would not wait")
        out = subprocess.run([QEMU, str(self.busybox), "sh", "-c",
                              'i=0; while [ $i -lt 3 ]; do i=$((i + 1)); done; a=lux.rootdir=/x; '
                              'case "$a" in lux.rootdir=*) echo "${a#lux.rootdir=} $i";; esac'],
                             capture_output=True, text=True, check=True).stdout
        self.assertEqual(out, "/x 3\n")

    # ---- dynamic -----------------------------------------------------------------------------
    def check_luxmips_root(self, run, label="luxmips"):
        self.assertIn(f"FAKE-INIT root={label} pid=1", run.output)
        self.assertIn("FAKE-CMDLINE " + run.cmdline, run.output)
        for mount in ("/proc proc", "/sys sysfs", "/dev tmpfs"):
            self.assertIn("FAKE-MNT " + mount, run.output)
        self.assertNotIn("not found", run.output)
        self.assertNotIn("applet", run.output)

    def test_10_no_stick_ram_shell(self):
        run = self.scenario("no-stick", stdin=RESCUE, until="RESCUE-END", timeout=90)
        self.assertEqual(run.trace[:3], ["mount -t proc proc /proc", "mount -t sysfs sysfs /sys",
                                         "mount -t devtmpfs dev /dev"])
        self.assertIn("cat /proc/cmdline", run.trace)
        self.assertIn("uname -a", run.trace)
        self.assertIn("setsid cttyhack /bin/sh", run.trace)
        # /init does not export PATH (the kernel passes none), so setsid's execvp() uses the C
        # library's default /bin:/usr/bin and runs /bin/cttyhack, not the /sbin wrapper
        if "cttyhack /bin/sh" not in run.trace:
            log("-- setsid started /bin/cttyhack via the C library default path (PATH is not exported)")
        self.assertNotIn("mount -t f2fs /dev/sda3 /newroot", run.trace)
        banner = run.at("RAM shell")
        log(f"-- RAM shell banner after {banner:.2f} s (30 x 0.3 s wait)")
        self.assertGreater(banner, 8.5)
        self.assertLess(banner, 30)
        for marker in ("-> /bin/busybox", "ls-ok", CMDLINE, "math=42", "tmpfs-ok", "4194304",
                       "files-ok", "umount-ok", "ps-ok", "grep-ok", "Linux mips", "lsmod-rc=0"):
            self.assertIn(marker, run.output)
        for applet in ("sync", "chroot", "insmod", "rmmod", "mknod", "dmesg", "reboot", "poweroff", "halt"):
            self.assertIn("/bin/" + applet, run.output)
        self.assertIn("\nkill\n", run.output)     # an ash builtin first, the applet behind it
        self.assertNotIn("not found", run.output)

    def test_20_stick_luxroot(self):
        run = self.scenario("stick-luxroot", sda3="now", stick=make_stick(), until="FAKE-INIT-END")
        self.assertIn("VF320: lux.rootdir=/luxmips -> switch_root into LuxMIPS", run.output)
        self.check_luxmips_root(run)
        self.assertIn("FAKE-MNT /mnt/stick tmpfs", run.output)
        self.assertIn("FAKE-STICK-VISIBLE", run.output)
        # An image with /bin/luxstick tries the stick guard first. It cannot start here (no
        # device-mapper in the test's namespace), and /init must then boot from the plain
        # partition exactly as an image without it does.
        guard = ["mkdir -p /guard/dev /guard/sys", "mount -t devtmpfs dev /guard/dev",
                 "mount -t sysfs sysfs /guard/sys", "umount /guard/dev", "umount /guard/sys"]
        tried = [step for step in run.trace if step in guard]
        self.assertIn(tried, ([], guard))
        if tried:
            self.assertIn("VF320: no stick guard - booting from the plain partitions", run.output)
        self.assertEqual([step for step in run.trace if step not in guard], [
            "mount -t proc proc /proc", "mount -t sysfs sysfs /sys", "mount -t devtmpfs dev /dev",
            "cat /proc/cmdline", "cat /proc/cmdline", "mkdir -p /newroot", "mount -t f2fs /dev/sda3 /newroot",
            "mkdir -p /luxroot", "mount --bind /newroot/luxmips /luxroot", "mkdir -p /luxroot/mnt/stick",
            "mount --move /newroot /luxroot/mnt/stick", "mount --move /proc /luxroot/proc",
            "mount --move /sys /luxroot/sys", "mount --move /dev /luxroot/dev",
            "switch_root /luxroot /sbin/init"])
        log(f"-- switch_root target reached after {run.at('FAKE-INIT root'):.2f} s")

    def test_30_stick_late(self):
        run = self.scenario("stick-late", sda3="late", stick=make_stick(), until="FAKE-INIT-END")
        self.check_luxmips_root(run)
        reached = run.at("switch_root into LuxMIPS")
        log(f"-- sda3 appeared at 2 s, init left the wait loop at {reached:.2f} s")
        self.assertGreater(reached, 1.9)
        self.assertLess(reached, 6)

    def test_40_plain_sda3_root(self):
        cmdline = CMDLINE.replace(" lux.rootdir=/luxmips", "")
        run = self.scenario("stick-debian", cmdline=cmdline, sda3="now", stick=make_stick(), until="FAKE-INIT-END")
        self.assertIn("VF320: rootfs found on /dev/sda3 -> switch_root into it", run.output)
        self.check_luxmips_root(run, "debian")
        self.assertIn("switch_root /newroot /sbin/init", run.trace)
        self.assertNotIn("mkdir -p /luxroot", run.trace)

    def test_50_rootdir_without_init(self):
        cmdline = CMDLINE.replace("lux.rootdir=/luxmips", "lux.rootdir=/missing")
        run = self.scenario("rootdir-missing", cmdline=cmdline, sda3="now", stick=make_stick(),
                            until="FAKE-INIT-END")
        self.assertIn("VF320: lux.rootdir=/missing has no executable sbin/init - falling back to sda3 root", run.output)
        self.check_luxmips_root(run, "debian")

    def test_60_mount_fails(self):
        run = self.scenario("f2fs-fails", sda3="now", stick=make_stick(), f2fs_fails=True,
                            stdin="echo RESCUE-START\nuname -s\necho RESCUE-END\n", until="RESCUE-END")
        self.assertIn("mount -t f2fs /dev/sda3 /newroot", run.trace)
        self.assertIn("umount /newroot", run.trace)
        self.assertIn("RAM shell", run.output)
        self.assertLess(run.at("RAM shell"), 8, "with sda3 present the wait loop must not run out")
        self.assertIn("RESCUE-END", run.output)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--uimage", required=True)
    parser.add_argument("--cpio")
    parser.add_argument("--busybox-sha256")
    parser.add_argument("--work", help="scratch directory (default: $TMPDIR)")
    parser.add_argument("--log", help="write the traces and console output here")
    args = parser.parse_args()
    os.environ["INITRAMFS_UIMAGE"] = args.uimage
    for key, value in (("INITRAMFS_CPIO", args.cpio), ("INITRAMFS_BUSYBOX_SHA256", args.busybox_sha256),
                       ("INITRAMFS_WORK", args.work)):
        if value:
            os.environ[key] = value
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(InitramfsInit)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if args.log:
        Path(args.log).write_text("\n".join(LOG) + "\n\n" + ("PASS" if result.wasSuccessful() else "FAIL") +
                                  f": {result.testsRun} tests, {len(result.failures)} failures, "
                                  f"{len(result.errors)} errors, {len(result.skipped)} skipped\n")
    return 0 if result.wasSuccessful() and not result.skipped else 1


if __name__ == "__main__":
    sys.exit(main())
