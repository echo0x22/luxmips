# Discrepancies & gotchas (things the brief/old notes got wrong)

Caught while mapping the vendor tree — fix these on the port, don't inherit them.

1. **uImage load address is `0x80000000`**, entry = the ELF entry from
   `readelf -h vmlinux` (varies per build). The often-quoted `0x80001000` is
   `kernel_entry` (`_text+0x1000`), **not** the mkimage `-a` load address.
2. **Console is uart0 @`0x18818300` = `ttyS0`** (CORRECTED 2026-07-04, verified on
   hardware). The earlier "uart0 is disabled, use uart1 @0x18818600" note was WRONG
   for this port: uart0 is the live console; uart1 @0x18818600 is `ttyS1`. uart0 RX
   looked dead only because the **SoC gates the receiver on RTS** — fixed by setting
   **MCR=0x03 (DTR\|RTS) + FCR FIFO** (`board.c` late_initcall). cmdline:
   `console=ttyS0,115200 earlycon=uart8250,mmio,0x18818300,115200n8`.
   This was the July unit's fix, not the diagnosis for the replacement projector.
   On 2026-11-16 MCR is already03; adapter/cable voltage switching is confirmed
   at the HDMI-end brown terminal, but GPIO-mode T23 still reads high. See
   [current UART evidence](../../../docs/linux/BOOT_UART_SOUND_2026-11-15.md).
3. **`mips,cpu-interrupt-controller`** — the vendor DTS has a stray space
   (`"mips, cpu-..."`); mainline needs the exact string.
4. **CPU compatible** — vendor DTS says `"MIPS 74Kc"`; mainline idiom is
   `"mti,mips74Kc"`.
5. **Do NOT `select MIPS_GIC`** — it was selected-but-inert in the vendor tree
   (no `gic` node in the DT). Selecting it on 7.x just drags in dead code.

## Toolchain — CONFIRMED BLOCKER (tested 2026-07-03)
The Codescape `mips-mti-linux-gnu-gcc` is **6.3.0**. Linux **7.1 requires GCC
≥ 8.1** (`Documentation/process/changes.rst`; `scripts/min-tool-version.sh`).
Tested: `make ARCH=mips CROSS_COMPILE=mips-mti-linux-gnu- malta_defconfig`
against `../linux` → **"Sorry, this C compiler is not supported / too old."**
So GCC 6.3 is a hard NO for 7.x (it's fine only for a 6.x-LTS validation pass).
The toolchain itself is otherwise correct — it emits `ELF 32-bit LSB, MIPS32
rel2` objects (verified), just too old.

**Get a modern mipsel o32 toolchain (GCC ≥ 13):** easiest is a Bootlin prebuilt:
```
# https://toolchains.bootlin.com  →  "mips32el" (o32, little-endian), glibc, stable
wget https://toolchains.bootlin.com/downloads/releases/toolchains/mips32el/tarballs/\
mips32el--glibc--stable-2024.05-1.tar.xz
tar xf mips32el--glibc--stable-*.tar.xz -C /opt/
export CROSS_COMPILE=/opt/mips32el--glibc--stable-*/bin/mipsel-linux-
export TC_BIN=/opt/mips32el--glibc--stable-*/bin
```
The kernel forces `-msoft-float -EL -mabi=32` itself (from `CONFIG_CPU_*`), so a
default-hard-float mips32el toolchain is fine for kernel builds. `build-mainline.sh`
honours `CROSS_COMPILE`/`TC_BIN` overrides.

## Our 4.4 patches — mostly evaporate on 7.x (see PORT_PLAN §6)
- `mem=76M` is the **load-bearing** fix (bootloader RAM window, not a cache/DMA
  bug) → encode in the DTS memory node + reserved-memory.
- ext4/crc + zram/swap → plain Kconfig fragment (`config/`).
- ext4 `flush_dcache_page` nicety → **likely DROP** (7.x iomap/folio readahead
  already does `flush_dcache_folio`).
- the c-r4k **icache-alias blast** and `dma-default.c` 74K post-flush → **DROP**
  (red herrings, per our own debugging).
- `CONFIG_LBDAF` is **gone** from mainline — do not carry it; keep the userspace
  `mkfs.ext4 -O ^huge_file` convention instead.
