# Installing LuxMIPS on a VF320

The short path from a stock projector to mainline Linux. Read [Safety](README.md#safety) before writing flash — one bad bootloader write bricks the unit.

**What you need:** a VF320 (`HC16D3100V10`, 16 MiB SPI NOR), a USB drive (4 GB+), a Linux laptop on the same Wi-Fi, and — strongly recommended — a CH341A programmer with a SOIC-8 clip.

## 1. Back up the SPI flash

Read the full 16 MiB SPI NOR twice with a CH341A and verify both dumps are byte-identical. Keep that file safe: it is your only way back if a bootloader flash fails.

## 2. Gather (or build) the pieces

You can either download the **prebuilt release files** or build everything from source:

- **Prebuilt release:** a kernel image (`vmlinux.uImage`), a device tree (`dtb.bin`), the kernel bundle archive for the installer (kernel, device tree and modules) and the root filesystem tarball, with a `SHA256SUMS` file. Verify every sum (`sha256sum -c SHA256SUMS`) before writing anything to USB.
- **From source:**
  - **Kernel bundle:** `./build-kernel.sh` plus the out-of-tree modules ([Building](README.md#building));
  - **Rootfs and userland:** `luxmips/distro/stage-userland.sh` and `luxmips/distro/build-rootfs.sh` ([Building](README.md#building), step 6).

Either way you build **OmniBoot** yourself, as an HCFOTA update package ([OmniBoot](https://github.com/echo0x22/omniboot)): there is no prebuilt one, because the package needs the boot header of your own flash dump ([OmniBoot's build notes](https://github.com/echo0x22/omniboot/blob/main/docs/BUILD.md)).

## 3. Prepare the USB drive

Create three partitions in this exact order, with these labels (the installer checks them):

| # | Filesystem | Label | Contents |
|---|---|---|---|
| 1 | FAT32 | `VFBOOT` | `vmlinux.uImage`, `dtb.bin`, `vf320.boot` |
| 2 | swap | `LUXSWAP` | USB swap partition |
| 3 | f2fs | `vf320root` | Root filesystem under `/luxmips` |

```sh
lsblk                                    # make sure /dev/sdX is the USB drive
sudo mkfs.vfat -F 32 -n VFBOOT /dev/sdX1
sudo mkswap -L LUXSWAP /dev/sdX2
sudo mkfs.f2fs -l vf320root /dev/sdX3
```

Mount partitions 1 and 3, unpack the root filesystem tarball into `/luxmips` on partition 3
(as root, so owners and modes are kept) and create `lib/modules` beside it (the installer keeps a
second copy of the kernel's modules there):

```sh
sudo mkdir -p /mnt/vf320root/luxmips /mnt/vf320root/lib/modules
sudo tar -xzf luxmips-rootfs-0.1.tar.gz -C /mnt/vf320root/luxmips
```

Then double-check the target block device with `lsblk` and deploy the kernel bundle with the checked installer, with partition 2 unmounted. Pass `out/kernel-<time>/` from a source build, or the directory unpacked from the release's kernel bundle archive; the installer aborts if the partition layout does not match:

```sh
scripts/install_linux_usb_artifacts.sh --bundle out/kernel-<time>/ --disk /dev/sdX --backup-dir ~/vf320-backup
```

## 4. Flash OmniBoot

The factory HCRTOS firmware accepts updates over Wi-Fi. Connect the projector to your network in its stock menu, note its IP, and push the loader package over Telnet ([UltraUpgrade](docs/upgrade/ULTRAUPGRADE.md#factory-hcrtos-apply-over-wifi)):

```sh
scripts/ultraupgrade.py apply release.json --component factory-hcrtos --transport telnet \
  --host <projector-ip> --allow-bootloader
```

Leave power untouched until the projector reboots by itself. Every future bootloader update (and optional Safe Mode recovery firmware updates into `0x7e0000`) happens straight from Linux via `vf-boot fota` ([Stick FOTA](docs/upgrade/STICK_FOTA_2026-11-16.md)).

## 5. First boot

Plug in the USB drive and power on. OmniBoot plays its intro and boots Linux from USB; pull the stick out and it boots the flash firmware (**Safe boot** in the menu). LuxMenu comes up in ~17 seconds and walks you through language and Wi-Fi setup.

- **Local shell:** open **Apps → Terminal** and press **OK** (type with the on-screen keyboard, a USB keyboard, or the phone remote).
- **Phone remote:** open `http://luxmips.local:8320/` (or scan the QR under **Settings → Network → Network details & Phone QR**), or install the Android LuxLink app from `luxmips/src/luxlink-android/`.
- **Stick guard (`/dev/lux/*`):** the kernel's initramfs packs `luxstick` and the device-mapper modules ([docs/kernel/README.md](docs/kernel/README.md)), so the stick's partitions sit behind `/dev/lux/boot`, `/dev/lux/swap`, and `/dev/lux/root` so unplugging or bumping the stick pauses I/O rather than crashing the root filesystem (`vf-boot` and swap follow them automatically). To boot on the plain `/dev/sdX` partitions instead, add `lux.stickguard=0` to the kernel command line (the `bootargs` of the device tree).

## 6. Commit the kernel

Every newly installed kernel boots once in `trial` mode. Once the menu and Wi-Fi look good, make it the default from Terminal or SSH:

```sh
vf-boot commit
```

Hit a snag? See [RECOVERY.md](RECOVERY.md).
