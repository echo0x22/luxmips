# RTL8733BU Wi-Fi driver

The projector's Wi-Fi is a Realtek RTL8733BU on USB. Mainline has no driver that brings it up on this board (`rtl8xxxu` is disabled in the kernel config), so the system uses Realtek's own out-of-tree driver, built against the ported kernel as `8733bu.ko`.

## What is here

| Path | What |
|---|---|
| `driver/` | the complete source of `8733bu.ko`: Realtek's driver as HiChip ships it in its hclinux SDK (tag `hclinux-2024.02.y.2`, Realtek version string `v5.13.0.1-34-g65427c345.20220512_COEX20211210-2706`), every file of that tag, with the three patches below applied; 682 files, 19 MB |
| `patch/` | our changes, as patches against HiChip's copy |

Licences in `driver/`: Realtek's files carry the GPL-2.0 header; the crypto helpers in `core/crypto/` come from hostap (wpa_supplicant) under its BSD licence; the generated register headers in `hal/halmac/` carry no header of their own. The chip's firmware is part of the source as C arrays (`hal/rtl8733b/hal8733b_fw.c`, under that file's GPL-2.0 header); the driver loads no separate firmware file, and the tree has none. Nothing was left out of HiChip's copy, including its three helper scripts for desktop distributions (`runwpa`, `wlan0dhcp`, `ifcfg-wlan0`), which the build does not use.

## The patches

Applied in this order, with `patch -p1` in the driver's top directory (no fuzz):

| File | What |
|---|---|
| `patch/rtl8733bu-mainline-7.2.patch` | build on Linux 7.2: cfg80211 and netdev API changes, name clashes with the kernel's SHA-256, a `CONFIG_PLATFORM_HICHIP` block in the Makefile, a new `include/rtw_compat.h` (ours, GPL-2.0); 12 files, 271 lines added |
| `patch/rtl8733bu-7.4-from-mainline-7.2.patch` | the two further cfg80211 changes of Linux 7.4; 2 files |
| `patch/rtl8733bu-p2p-listen-and-go-beacon.patch` | Wi-Fi Direct with a standard `wpa_supplicant`: probe requests reach user space in Listen (so the device answers phones), and the GO beacon keeps its P2P and WFD IEs (Realtek only re-added them through Android's private command); 1 file |

The context and removed lines in them are Realtek's code. The patches have not been compared with any public copy of the same Realtek release.

## Building

`./build-kernel.sh` builds the module with the kernel: it copies `driver/` to `out/rtl8733bu-build`, builds there, checks that the module's version magic matches the kernel and puts `8733bu.ko` into the bundle's `rootfs/lib/modules/<release>/extra/` (`WIFI=0` leaves it out, `WIFI_SRC=` takes another tree). By hand:

```sh
cp -R ports/rtl8733bu/driver /tmp/rtl8733bu
make -C /tmp/rtl8733bu ARCH=mips CROSS_COMPILE=mipsel-linux- KSRC=$PWD/kernel
```

Pass the result to `luxmips/distro/build-rootfs.sh` as `WIFI_KO=`; `/etc/lux.d/20-net.sh` in the root filesystem loads it and starts `wpa_supplicant`. An image that carries the module owes the driver's source: this directory is it.

On the device the driver works as a station and provides the P2P interface the Miracast receiver uses ([luxmips/src/luxmiracast/README.md](../../luxmips/src/luxmiracast/README.md) has the limits found there).
