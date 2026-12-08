# The kernel

`kernel/` is a complete Linux source tree: `torvalds/linux` at tag `v7.4-rc5`, commit `fe6ff8d5d675c01793b9f051d16055dd4aa75244` (2026-11-29) with the VF320 port applied. There is no history and nothing to patch. This is the kernel the projector runs since 6 December 2026 (`7.4.0-rc5-vf320-rc1134`, built with `vf320_defconfig` and `vf320-1188-mem87.dts`, and updated on 7 December with the `luxstick` stick-guard initramfs); the port moved from 7.4-rc2 without a conflict and matches the earlier `rc1133` port.

[PROVENANCE.md](PROVENANCE.md) in this directory lists every file that differs from upstream and where it comes from, including the reviewed substitutes for the 73 originally unmarked SDK paths. The platform, scaler and interface-header notes describe the compatibility checks. To see the port as a diff, compare with the upstream commit:

```sh
git clone https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git
git -C linux checkout v7.4-rc5
diff -ruN linux kernel -x .git | less
```

## What the port adds

| Where | What |
|---|---|
| `arch/mips/hc16xx/`, `arch/mips/include/asm/mach-hc16xx/` | the platform: board setup, interrupt controller, early console, CPU clock from the device tree |
| `drivers/clk/hc16xx/` | clock gates, dividers and muxes |
| `drivers/usb/musb/hc16xx.c` | MUSB glue; host mode, PIO for bulk OUT, and PIO for every transfer on USB1 (the soldered Wi-Fi): the HS-DMA wedges on short bulk-IN packets there; `hc16xx_hsdma.c` is the vendor's DMA part, not built |
| `drivers/video/fbdev/hc16xx-fb/` | framebuffer driver `hc16xx_fb` with the hardware scaler, and the public compatibility headers for its user API (`hcuapi/`) |
| `drivers/gpu/drm/tiny/hc16xx-drm.c` | KMS driver for the same graphics layer |
| `drivers/tty/serial/8250/8250_of.c` | polled transmit for the D3100 UART (`hichip,d3100-uart`) |
| `arch/mips/Kconfig`, `Kbuild.platforms`, `kernel/cpu-probe.c`, `kernel/traps.c`, `init/main.c`, `drivers/usb/musb/musb_host.c`, Kconfig and Makefile wiring | small edits |
| `arch/mips/configs/vf320_defconfig`, `vf320_hidps_defconfig` | configurations (below) |
| `arch/mips/boot/dts/hichip/vf320.dts`, `vf320-1188.dts`, `vf320-1188-mem87.dts` | board device trees (below) |

Sound, the IR receiver, HDMI input, uinput and Wi-Fi are out-of-tree modules (`clean_dev/linux_modern/audio-port/kernel`, `clean_dev/linux_modern/golden-port/kernel`, `clean_dev/linux_modern/hdmi-rx`, `luxmips/src/luxremote/kmod`, `ports/rtl8733bu`).

## Configurations

| File | What |
|---|---|
| `arch/mips/configs/vf320_defconfig` | the configuration of the installed kernel, complete (not minimised); builds device-mapper (`CONFIG_BLK_DEV_DM=m`, `CONFIG_DM_MULTIPATH=m`) for the stick guard |
| `arch/mips/configs/vf320_hidps_defconfig` | Earlier HID evaluation configuration. The default already includes `HID_PLAYSTATION=m`. |

Both configurations build `evdev` as a module. LuxMenu and the games read the IR receiver and controllers through its event devices. Earlier installations supplied a separate copy of the module.

`CONFIG_INITRAMFS_SOURCE` points to `../clean_dev/linux_modern/port-kit/initramfs/initramfs.spec`, relative to `kernel/`. That list and the paths inside it are resolved from the directory the kernel is built in, so build in the tree (no `O=`), or let `build-mainline.sh` set the path.

The initramfs needs one built file: the static mipsel BusyBox at `clean_dev/linux_modern/port-kit/initramfs/busybox`. `build-busybox.sh` next to it builds it from the unmodified upstream BusyBox 1.36.1 tarball (checked against `busybox-1.36.1.sha256`; set `BUSYBOX_TARBALL` or let it download), the committed `busybox-1.36.1.config` and the same Bootlin compiler, statically linked; `build-kernel.sh` runs it when the binary is missing. The build is reproducible (`build-busybox.sh --check` compares). `clean_dev/linux_modern/port-kit/tests/test_initramfs_init.py --uimage OUT/vmlinux.uImage` unpacks the initramfs of a built kernel and runs its `/init` under qemu-mipsel in user namespaces.

The init script (`clean_dev/linux_modern/port-kit/initramfs/init`) supports the `luxstick` stick guard (`/dev/lux/boot`, `/dev/lux/swap`, `/dev/lux/root`) automatically when `/bin/luxstick` (`luxmips/src/luxstick`) and the device-mapper modules (`dm-mod.ko`, `dm-multipath.ko`, `dm-round-robin.ko`) are packed into the initramfs, and falls back to plain `/dev/sda*` partitions otherwise (or when `lux.stickguard=0` is on the kernel command line). The published `initramfs.spec` packs them as the installed kernel does (`/bin/luxstick`, `/lib/modules/dm-*.ko`, from `initramfs/stick/`). `build-kernel.sh` fills `initramfs/stick/`: it builds `luxstick` with the musl toolchain (`make fetch` in `luxmips/src/luxcube`, or `MUSL=`), builds the kernel once with the list without the guard to get this kernel's three modules, and then lets `build-mainline.sh` build the initramfs again and link the kernel. `STICKGUARD=0 ./build-kernel.sh` builds a kernel without the guard.

## Device trees

| File | What |
|---|---|
| `kernel/arch/mips/boot/dts/hichip/vf320.dts` | Default 1008 MHz, 71 MiB board tree from the rollback pair. |
| `kernel/arch/mips/boot/dts/hichip/vf320-1188.dts` | Optional 1188 MHz, 71 MiB board tree. Set `DTS="$PWD/kernel/arch/mips/boot/dts/hichip/vf320-1188.dts"` when running `./build-kernel.sh`. |
| `kernel/arch/mips/boot/dts/hichip/vf320-1188-mem87.dts` | 1188 MHz, 87 MiB (`mem=71M mem=16M@112M`) daily-driver board tree. |
| `clean_dev/linux_modern/port-kit/dts/hc16xx-d3100-staticfb-turbo1008-luxroot.dts` | the same board file one step earlier: no audio gates, no audio node, the generic UART compatible. Sound does not work with it |
| `clean_dev/linux_modern/port-kit/dts/hc16xx-d3100.dts`, `-staticfb.dts`, `-staticfb-turbo1008.dts` | the lineage up to there |
| `clean_dev/linux_modern/port-kit/dts/*turbo960*`, `*turbo1104*`, `*ram*` | July experiments with other CPU clocks and memory maps; the memory maps corrupted memory on a second unit |

The exported board sources include the infrared receiver and the USB-storage delay setting used on the device. Compiled with `dtc`, the resulting 1008 MHz and 1188 MHz DTBs match the properties and reservations of the hardware-tested blobs. The build script invokes `dtc` directly for the selected board.

## Building

```sh
ln -s /path/to/mips32el--glibc--stable-2025.08-1 clean_dev/linux_modern/toolchain-7x
clean_dev/linux_modern/port-kit/initramfs/build-busybox.sh   # optional: build-kernel.sh does it
./build-kernel.sh --check     # prerequisites only
./build-kernel.sh             # JOBS=3 ./build-kernel.sh to limit the load
```

`build-kernel.sh` runs `make vf320_defconfig` when `kernel/.config` does not exist and hands over to `clean_dev/linux_modern/port-kit/build-mainline.sh`, which builds `vmlinux`, the modules and the DTB, packs `vmlinux.uImage` with `scripts/mk_linux_uimage.py`, installs the modules into `rootfs/` under the output directory and writes a manifest with hashes. It also builds the Wi-Fi driver from a copy of `ports/rtl8733bu/driver` (`out/rtl8733bu-build`) and installs `8733bu.ko` into the bundle's `extra/`. `CONFIG=`, `DTS=`, `OUT=`, `TC_BIN=`, `WIFI_SRC=` (another driver tree), `WIFI=0` (no Wi-Fi module), `STICKGUARD=0` and `MUSL=` change the defaults.

By hand it is the usual:

```sh
export ARCH=mips CROSS_COMPILE=mipsel-linux- PATH=$PWD/clean_dev/linux_modern/toolchain-7x/bin:$PATH
make -C kernel vf320_defconfig
make -C kernel -j3 vmlinux modules
kernel/scripts/dtc/dtc -I dts -O dtb -o dtb.bin kernel/arch/mips/boot/dts/hichip/vf320.dts
```

The loader wants a legacy uImage of the gzip-compressed `vmlinux.bin` with load address `0x80000000`; `build-mainline.sh` shows the steps. `build-kernel.sh` constructs the fixed uImage header fields directly (Linux, MIPS, kernel, gzip) and passes them to `mk_linux_uimage.py`.

The kernel image and `dtb.bin` go to the first partition of the USB stick, the modules into the root filesystem. `scripts/install_linux_usb_bundle.py` (wrapped by `scripts/install_linux_usb_artifacts.sh`) installs a build and keeps the previous kernel and device tree beside it. The older `drm1` build recipe and two KMS host checks are in `clean_dev/linux_modern/artifacts/linux-mainline-drm1/repro/`.
