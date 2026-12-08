# VF320 hardware — current evidence and older DTB interpretation

Updated2026-11-16. Current observations are in
[boot/UART/audio diagnostics](../linux/BOOT_UART_SOUND_2026-11-15.md).
The older extraction below describes a software configuration, not proof that
every enabled codec/controller node is physically populated. In particular,
its old UART, USB-controller and physical-codec conclusions were incorrect.

Historical source: device DTB carved from `analysis/firmware/extracted-safe-patch/firmware_projector.bin` →
`analysis/firmware/extracted-safe-patch/device_dtb.dts` (+ `device.dtb`), cross-checked with firmware strings and
the hclinux D3100 Linux DTS. Use TRUE golden and current live evidence when these differ.

## SoC / memory
- **HiChip D3100** (hc16xx), main MIPS core with MMU. Linux reports74Kc,
  one CPU at1008MHz; AVP is not a second ordinary Linux SMP CPU.
- DDR3 **128 MiB**, SPI NOR **16 MiB**. Current Linux uses `mem=71M` to preserve
  hardware/media regions; remaining DDR must not be treated as free RAM.
- **Console UART0:** physical `0x18818300`, Linux `ttyS0`, HCRTOS `/dev/uart0`,
  1152008N1, TX=T22 and RX=T23. `/dev/ttyUSB*` names belong to the laptop adapter.
- **Companion UART1:** physical `0x18818600`, Linux `ttyS1`, HCRTOS `/dev/uart1`,
  AC6955F Bluetooth/amp/backlight control. The older `0x18818900` console claim
  was not the working port.

## Peripherals (from device DTB)
| block | detail |
|---|---|
| **Display** | Current framebuffer/panel configuration is1280×720; custom loader has the STBYB fix and panel SPI initialization. Older RGB/reference-LVDS node labels alone do not establish the actual panel wiring. |
| **Audio** | Live quiet playback uses I2SO DMA mirrored into SPO with AC6955F C7 control and T05 enable. `cs4344`/`cjc8988` DT nodes are software configuration, not confirmed physical DACs. The board carries an XA9106B amp; TCS4336B is a buck converter. |
| **Input** | `key-adc@0`, `adc_key=0x201` — **ADC keypad** (the keymap that breaks on wrong fw). |
| **WiFi** | USB **RTL8733BU** (Realtek RTL8731BU/8733BU family, 2.4/5 GHz, USB 2.0). Driver string `rtl8733bu` ×213 in firmware. GPIO `wifi_pw_enable`. |
| **USB** | Two **MUSB** controllers, not EHCI/OHCI. Current HCRTOS topology: USB1 hosts RTL8733BU; USB0 is the external-hub/storage path. Mainline bulk-OUT uses PIO to avoid the known TX-DMA fault. |

Physical connector-to-pad routing on the replacement unit remains under test:
adapter TX and the brown HDMI-breakout terminal both switch low/high, grounds
measure0V difference, yet T23 GPIO input stays high during a confirmed low.
This does not identify a broken wire, a particular board component or a missing
software gate. Keep that distinction when diagnosing the new unit.
With adapter TX disconnected, driving T23 as GPIO subsequently produced internal
0/1 readback and approximately0/4.91V at the free brown terminal (measured with a meter).
The output path therefore has external evidence; the external-input path remains
unresolved. Reference-board HRX_SCL has a2.2k pull-up to5V, consistent with that
high level; a separate level shifter on this unit has not been established.

## Build-config implications (RTOS, applied)
- WiFi prebuilt: **`BR2_PACKAGE_PREBUILTS_RTL8733BU=y`** (was wrongly RTL8811CU; fixed in
  `..._projector_um_cast_defconfig`). Confirmed linked into the cast build.
- For Linux: a `_cast_aic8800d` variant exists too (different WiFi module, AIC8800D) — not
  ours; ours is Realtek RTL8733BU.

## How this was extracted (reproducible)
```python
# find FDT magic d00dfeed in the decompressed firmware, read totalsize, carve, dtc -I dtb -O dts
import struct; d=open("analysis/firmware/extracted-safe-patch/firmware_projector.bin","rb").read()
o=d.find(b"\xd0\x0d\xfe\xed"); n=struct.unpack(">I",d[o+4:o+8])[0]
open("device.dtb","wb").write(d[o:o+n])   # then: dtc -I dtb -O dts -o device_dtb.dts device.dtb
```
