# luxstick — the system stick may go away and come back

LuxMIPS boots and runs from a USB stick: boot files (FAT), swap, root (f2fs). Until 7 December
2026 a pulled stick, or a stick the USB controller reset at a bad moment, meant I/O errors in the
root file system and a power cycle.

**What it does.** The initramfs `/init` runs `luxstick start sda /guard` before it mounts the
root. That creates three device-mapper devices, `lux-boot`, `lux-swap` and `lux-root`
(`/dev/lux/boot`, `swap`, `root`), each a multipath target with one path and
`queue_if_no_path`: when the device behind a path fails or disappears, I/O waits in the kernel
instead of failing. The same process then stays as the guard: a static, memory-locked program
whose own `/dev` and `/sys` are mounted under `/guard` in the initramfs, so it needs nothing
from the stick. Once a second (three times a second while waiting) it reads the multipath status:

- a path failed but its device is still there (a USB reset, a command that timed out): it reads
  one block straight from the device and, if that works, reinstates the path;
- the device is gone: it looks through `/sys/block` for a disk whose partitions 1–3 have the
  recorded sizes and whose third partition carries the recorded f2fs UUID (the stick usually
  returns as `sdb`), loads tables that name it (suspend without flush, load, resume) and the
  waiting I/O goes to it.

**What the user gets.** Nothing fails and nothing needs a reboot. Whatever needs the stick waits:
starting a program, opening a file, a page that was not in memory. What is in RAM (and in the
zram swap) keeps running. Writes the stick had acknowledged but not stored when it lost power
are lost as with a power cut: the stick reports a volatile write cache.

**Commands.** `luxstick status` prints each device, its path and `ok` or `waiting`.
`luxstick fail` marks every path failed, as an I/O error would: the guard brings them back
within a second (a test that is safe on a running system). `lux.stickguard=0` on the kernel
command line, a missing module or any error in `start` leaves the plain partitions in use.

**Users of the partitions** take `/dev/lux/boot` and `/dev/lux/swap` when they exist
(`vf-boot`, `/etc/lux.d/10-swap.sh`); `lux-usb-mount` ignores a disk whose partitions have
holders.

**Tests.** The emulator rig is described in `docs/linux/STICK_GUARD_2026-12-07.md`. On the
projector: `luxstick fail`, and a real pull (22 s, 2026-12-07).

The kernel needs `dm-mod`, `dm-multipath` and `dm-round-robin` (in the initramfs as modules for
rc1134; built in from the next kernel on). `make` builds the MIPS binary with the musl toolchain
(109 KiB); `make luxstick-host` a host binary for `status` on a laptop.
