# HC16xx / D3100 standby and power-down (vendor behaviour, LuxMIPS options)

2026-11-17. Static analysis only: vendor RTOS SDK (`SDK-rtos/`), the pristine vendor app
(`SDK_variants/hclinux-2024.02.y.2/hclinux/SOURCE/applications/hcprojectorapp/`), the TRUE golden
firmware (`analysis/golden_reverse/`), board photos and the DB-D3100 schematics. The projector was
not touched. Scripts: `scratchpad/parity-20261117/hwblocks/` (§10).

**Evidence tags**

| Tag | Meaning |
| --- | --- |
| [SRC] | vendor source in the repo (`SDK-rtos/components/...`, vendor app, vendor Linux GPL drivers) |
| [DTS] | golden device tree `analysis/golden_reverse/device-golden.dts` (identical in boot and main image) |
| [GOLDEN addr] | golden firmware, Ghidra pseudocode `decompiled/{main,boot}/functions/<addr>.c` |
| [DISASM] | `mipsel-linux-objdump` of `extracted/partitions/firmware_projector.bin` (base `0x80001000`) or `extracted/boot_uncompressed.bin` (base `0x826d0000`) |
| [LIVE] | register dumps already on disk (`scratchpad/re-20261116/live/*.vfd`, decoded by `live_sys_decode.py`) or live values quoted in earlier docs. Read as files only |
| [SCH] / [PHOTO] | DB-D3100 reference schematics / photos of the board |
| [GUESS] | inference not shown by the above |

## 0. Result in one screen

| Question | Answer | Ev |
| --- | --- | --- |
| What is "standby" on the VF320? | A **polling loop on the main CPU at 24 MHz** with all PLLs off, most clock gates closed, the panel, amplifier and Bluetooth chip switched off. It waits for the IR power key or the ADC power key and then **reboots through the watchdog**. Nothing is resumed. | [SRC][DISASM] |
| Warm resume (suspend-to-RAM)? | **No.** `CONFIG_STANDBY_REAL_MODE` is not built; no DDR self-refresh entry exists anywhere in the golden boot or main image. Wake = WDT reset = full boot. | [DISASM] |
| Who enters it | (1) the golden **bootloader on every cold power-up** (`CONFIG_BOOT_STANDBY`), (2) the app on KEY_POWER (confirm box), auto-sleep timer, CEC standby | [GOLDEN 0x826d8c44, 0x826dad44, 0x8001b98c][SRC] |
| Wake detectors | SoC IR block `0x18818100` (FIFO polled, NEC decoded in software) and SAR ADC channel 0 (`0x188184d0` polled). No GPIO, timer or companion wake on this board | [SRC][DTS] |
| DT `standby { ir = <0x140 0x300>; adc = <0 0 0x64>; }` | IR scancodes 0x140 = NEC addr 0x01 cmd 0x40 (VF320 remote POWER) and 0x300 = NEC addr 0x03 cmd 0x00 (origin unknown). ADC: channel 0, window 0..100 (mV-like units, scaled to raw 0..12) = the KEY_POWER window of the panel key ladder | [DTS][SRC] |
| CPU during standby | MCPU (74Kc), code locked in I-cache, data/stack in D-cache, interrupts off. SCPU: still in reset in the boot-time standby; in the app-time standby its clock is switched to 24 MHz but it is not stopped | [SRC][DISASM] |
| `pok` driver | 3.3 V supply monitor ("power OK", brown-out) in SYS `0x18800450`; DT node enabled but **driver not built** in the golden | [SRC][DTS] |
| Rails/GPIOs switched | T04 (`lcd-power`) → 1, LVDS pad DN6 → 0, PWM0 duty 0, GPIO backlight L01 → 0, amp: C7 mute then T05 → 0, Bluetooth 0x03 power off, I2S/SPDIF pads low. **No fan, Wi-Fi or DDR rail control** | [GOLDEN][DTS] |
| Our loader today | built **without** `CONFIG_BOOT_STANDBY`: plugging in boots straight to Linux. Linux has no power-off: `board_halt()` only disables interrupts | [SRC clean_dev/bootloader/configs][SRC arch/mips/hc16xx/board.c] |
| Recommendation | (a) display-off standby in Linux now (S); (b) true standby = reuse the vendor standby code in **our loader**, entered on request from Linux via the Timer7 scratch byte (M) | §8 |

## 1. The three vendor standby entry points

### 1.1 Cold-boot standby in the golden bootloader

Golden boot `main` `0x826d8c44` calls, in this order: `upgrade_detect` (`0x826daa4c`, USB HCFOTA
check), `boot_enter_standby(1, {"standby"})` (`0x826dad44`), PQ, LCD, backlight, then loads the
firmware [GOLDEN 0x826d8c44]. The SDK source is `apps-bootloader/source/cmd/standby.c` [SRC]; the
path string of that file is in the golden boot image, i.e. it was built with `CONFIG_BOOT_STANDBY=y`
(the shipped `hichip_hc16xx_db_d3100_v10_projector_cast_bl_defconfig` has it off) [DISASM][SRC].

Boot-mode flag [SRC `apps-bootloader/source/main.c:boot_mode_setup`]: byte `0x18818a70`
(south-bridge Timer7 register, "only cleared by power-off") reads garbage after power-up → the loader
writes `0xa5` (COLD) and clears the slot byte `0x18818a71`; on any later reset it finds a valid value
and writes `0x5a` (WARM). `/dev/standby` ioctl `STANDBY_GET_BOOTUP_MODE` returns WARM iff the byte is
`0x5a` [SRC `standby_common.c`].

`boot_enter_standby` only acts on COLD [SRC][GOLDEN 0x826dad44]:

1. `/dev/backlight` ← 0; `/dev/lvds`: `LVDS_SET_PWM_BACKLIGHT(0)`, `LVDS_SET_GPIO_BACKLIGHT(0)`,
   `LVDS_SET_GPIO_POWER(0)`; `/dev/mipi` `MIPI_DSI_GPIO_ENABLE(0)`; `/dev/lcddev` ← 0.
2. Golden-only (not in the SDK source): pads **L02, L03, L05** (I2S MCLK, LRCK, DATA/SPDIF) as GPIO
   output 0; 500 ms; `LVDS_SET_GPIO_OUT {pad 0x95 = LVDS_DN6, 0}`; 500 ms [GOLDEN 0x826dad44].
3. `ioctl(STANDBY_ENTER)` → §3. On wake the WDT resets the SoC, the flag is now WARM, so the loader
   skips standby (and, in the golden, also skips the USB upgrade check, which runs on COLD only) and
   boots the app.

So a golden VF320 plugged into power shows nothing until the remote or the panel POWER key is
pressed. Our loader has `# CONFIG_BOOT_STANDBY is not set` [SRC `clean_dev/bootloader/configs/*`].

### 1.2 App-level power-off

Pristine app: KEY_POWER release → with `CONFIG_APPS_PROJECTOR_LVGL_MBOX_STANDBY=y` (set in the
vendor projector defconfig) a message box "enter standby?" opens; OK, or a second POWER press, calls
`enter_standby()` [SRC `projector.c:419`, `public/osd_com.c:1201-1260`]. The auto-sleep timer
(off/1/2/3 h, 60 s countdown) and CEC standby call the same function [SRC `setup/setting/auto_sleep.c`].

Golden `enter_standby` = `0x8001b98c` [GOLDEN], with helpers resolved by their strings and pad
constants:

| # | Golden call | Effect | Ev |
| --- | --- | --- | --- |
| 1 | `0x8005d088` | if muted in the UI: send C7=0, clear flag, restore i2so volume | [GOLDEN] |
| 2 | `0x800460f0` | `hdmi_rx_leave`, HDMI hot-plug disable | [GOLDEN strings] |
| 3 | `0x800448d8` | media player close [GUESS from call shape] | [GOLDEN] |
| 4 | `0x80048d78` | save `sys_data` to `/dev/persistentmem` | [GOLDEN strings] |
| 5 | `0x800476e0` | **T04 output 1** (`lcd-power` pad, §6) | [GOLDEN] |
| 6 | `0x800eb7b4(1)` | Bluetooth action 9 = opcode **0xC7 = 1 (amp mute)**, waits for ACK | [DISASM jump table `0x81b67700`] |
| 7 | `0x800476b8` | **T05 output 0** (amplifier enable off) | [GOLDEN] |
| 8 | `0x800eb670` | action 6 = opcode **0x03 Bluetooth power off** | [DISASM] |
| 9 | `0x800eb484` | close `/dev/uart1` (Bluetooth deinit) | [GOLDEN] |
| 10 | `0x80047708` | **L05 output 0** (SPDIF to the companion) | [GOLDEN] |
| 11 | `0x800480fc(0)` | `/dev/backlight` ← 0, `LVDS_SET_PWM_BACKLIGHT(0)`, `LVDS_SET_GPIO_BACKLIGHT(0)` | [GOLDEN] |
| 12 | ioctls | `LVDS_SET_GPIO_POWER(0)`, `MIPI_DSI_GPIO_ENABLE(0)`, `/dev/lcddev` ← 0 | [GOLDEN] |
| 13 | `0x800470a4(0)`, `0x800467a8`, `0x80046838(0)` | OSD off (`FBIOBLANK`), logo off, `/dev/dis` display off | [GOLDEN strings] |
| 14 | `0x800481d4(0x95,0)` | `LVDS_SET_GPIO_OUT` LVDS_DN6 ← 0 (golden-only) | [GOLDEN] |
| 15 | `0x800487a4`, `0x80009000` | `/dev/watchdog` `WDIOC_STOP`, `taskDISABLE_INTERRUPTS` | [GOLDEN] |
| 16 | ioctl `0x20002703` | `STANDBY_ENTER` on `/dev/standby` | [GOLDEN] |

Delays of 200 ms after steps 6, 7, 8 and 100 + 1000 ms after step 13. No C6 (backlight enable via
PC7) is sent here; what PC7 does after 0x03 is not determined.

### 1.3 Kernel driver `/dev/standby`

[SRC `drivers/standby/{standby.c,standby_common.c,standby_dev.c,standby_priv.h}`, uapi `hcuapi/standby.h`]

| ioctl (base 39) | Effect |
| --- | --- |
| 0 `SET_WAKEUP_BY_IR` | up to 16 scancodes (`struct standby_ir_setting`) |
| 1 `SET_WAKEUP_BY_GPIO` | `{pinpad, polarity}`, 4 consecutive matches |
| 2 `SET_WAKEUP_BY_SARADC` | `{channel, min, max}`, 3 consecutive matches |
| 3 `ENTER` | `standby_enter()`; refused while any `standby_locker` is held |
| 4 `SET_PWROFF_DDR` | `{pinpad, polarity}`: a GPIO that cuts DDR power (unused) |
| 5/6 `LOCKER_REQUEST/RELEASE` | named reference counts that block ENTER |
| 7 `GET_BOOTUP_MODE` | COLD/WARM from `0x18818a70` |
| 8 `SET_WAKEUP_TIME` | seconds, compared with `0x18818a0c` (unused here) |
| 9 `GET/SET_BOOTUP_SLOT` | byte `0x18818a71`: slot nr[3:0] + feature[7:4] (logo on/off) |
| 10 `DDR_SCAN` | DDR BIST test mode (`CONFIG_STANDBY_DDR_SCAN`) |

DT `/hcrtos/standby` properties read by `standby_get_dts_param`: `gpio`, `ddr-gpio`, `ir`, `adc`,
`queryadc` (a channel that wakes when it leaves its window), `time`. The golden version also reads
`adc-val-alt` (2 cells, unknown use) [GOLDEN 0x8009e538]; the VF320 DT sets only `ir` and `adc`.

## 2. Decoding the VF320 DT node

| Property | Cells | Meaning | Ev |
| --- | --- | --- | --- |
| `ir` | `0x140` | NEC scancode `addr<<8 | cmd` (normal NEC: address and command bytes both have valid inverses) = address 0x01, command 0x40 = POWER on the VF320 remote (`rc-hcdemo` entry `{0x140, KEY_POWER}`) | [SRC `standby.c:__ir_nec_bytes_to_scancode`][memory vf320-remote] |
| `ir` | `0x300` | address 0x03, command 0x00. No keymap in the SDK contains it; probably a second remote model's power key [GUESS] | [SRC] |
| `adc` | `<0x00 0x00 0x64>` | channel 0, min 0, max 100. Not raw codes: the monitor compares `raw` with `def_val*min/1860 .. def_val*max/1860`, `def_val` = ADC calibration byte (persistentmem `sys_data.adc_adjust_value`, else eFuse customer word 0, else `0xf1`). With `0xf1`: raw 0..12 ≈ 0..94 mV, i.e. the key that shorts the ladder to ground = `KEY_POWER` window `0..100 mV` of `key-adc@0` (`ADC_KEYS.md`) | [SRC `standby.c:standby_saradc_interrupt`, `hc_key_adc_adjust_init`][DTS] |

Sister vendor boards use the same scheme: `cb-d3100-v10-projector_c1_ak02` has
`adc = <0 0 100>` with a one-key ladder `<0 50 116>` (POWER); HY300 wakes from GPIO T04 instead
[SRC `SDK-rtos/board/hc16xx/projector/*/dts`].

## 3. What `STANDBY_ENTER` does (golden = `standby_enter_reboot`)

Golden `standby_enter` `0x8009eaec`: if no locker, store `0x18818a0c` (Timer0 count) as entry time
and call `0x81e1d600`, which is `standby_enter_reboot` (the non-`REAL_MODE` path) [DISASM]:

| Step | Source function (golden address) | Registers | Ev |
| --- | --- | --- | --- |
| 1 | `taskENTER_CRITICAL` | interrupts off for good | [SRC][DISASM] |
| 2 | cache line size: 16 (SCPU, processor 0) / 32 (MCPU, processor 1); the standby code runs on the MCPU with 32-byte lines (corrected 2026-11-23: `docs/soc/system.md` F-SYS-9, measured SCPU Config1) | — | [SRC][DISASM][2B] |
| 3 | `standby_set_cpu_clock` (`0x8009da3c`) | arm WDT as a safety net (`hw_watchdog_reset(50000 µs)`: `0x18818504=0`, `0x18818500=-(us*27/128)`, `0x18818504=0x26`); SoC id `0x18800000[31:16]==0x1600` → SCPU clock select `0x1880009c[10:8]=5` (24 MHz), MCPU select `0x18800074[10:8]=6` (24 MHz), `0x18800074` bit 22 = 1 (apply); disarm WDT | [DISASM][SRC] |
| 4 | — | `0x18800064 = 0` (open all gates of bank 1) | [DISASM] |
| 5 | `standby_clock_usb(0/1)` (`0x8009dad4`) | intended: USB UTMI `+0x380` host mode, POWER `+0x01` SUSPEND. The code does pointer arithmetic on `uint32_t *` and writes **USB base `+0xE00` and `+0x04`** instead (USB0 `0x18844000`, USB1 `0x18850000`); the Linux MUSB glue uses `+0x380` byte offset. Effect on the PHY: not determined, probably none | [DISASM][SRC] |
| 6 | `standby_init` (`0x8009d7a4`) | IR block init (§4.1), SAR ADC `0x18818474` bit 0 = 1 (`sar_en`) and `def_val` load; prints `ADC KEY Default Val` | [SRC][GOLDEN strings] |
| 7 | `standby_prepare_enter(16)` (`0x81e1d77c`, `standby_cache.S`) | jump to KSEG1, `cache Fill_I` + `Fetch_Lock_I` over `.standby.text` (golden `0x81e1c960–0x81e1d880`), back to KSEG0, touch every word of `.standby.data/.bss` (loads D-cache), switch `sp` to the 2 KiB `standby_stack` | [SRC][DISASM `0x81e1d7c0: cache 0x14 / 0x1c`] |
| 8 | `standby_close_clocks` (`0x8009db40`) | §3.1 | [SRC][DISASM] |
| 9 | `standby_wakeup_monitor(&standby_ctrl)` (`0x81e1d544`) | endless poll: IR, GPIO, ADC, timer, queryadc (§4); on a hit → `standby_exit` → `standby_reboot` (§5) | [SRC][DISASM] |

### 3.1 `standby_close_clocks` (HC16xx, not `REAL_MODE`)

Golden prologue (not in the SDK source): pads **R10, R09, R04, R02, B08, B09, R00, R08, T01, T02,
T00 (PWM0), T14/T19 (UART1 to Bluetooth), L03, L04, T21, T22, T23, L02** each configured as GPIO
output 0 [DISASM `0x8009db40–0x8009dd0c`]. It is a generic list: R00/R04/R08/R10 are LCD power pads
on the sister board `cb-d3000-v10-projector-c2` [SRC DTS].

Then, as in the SDK source (`0xbb88000xx` constants in the source are a typo that truncates to
`0xb88000xx`; the golden writes `0x18800060`, `0x64`, `0x8c` = 0 with a read-back wait) [SRC][DISASM]:

| Group | Writes (1 = gated in `0x60/0x64/0x8c`) | Ev |
| --- | --- | --- |
| open everything | `0x18800060 = 0x18800064 = 0x1880008c = 0` | [DISASM] |
| HDMI TX PHY | only if `/hcrtos/hdmi` status okay (it is disabled on the VF320) | [DISASM][DTS] |
| misc analog | `0x18800490` bit 5 = 1 (cleared again by `standby_reset_cpu_clock`), `0x18800470` bits 5, 4, 3 = 1, `0x18800200` bit 16 = 1 — meaning not determined | [SRC][DISASM] |
| digital PLLs | `0x18800380` (MCPU), `0x188003b0` (SCPU), `0x18800390`, `0x188003a0`: bit 31 ← 0, bit 30 ← 1. [LIVE] bit 31 is set exactly on the PLLs in use (`0x380` MCPU 1188 MHz, `0x3a0` ≈ 500 MHz = VE), so bit 31 = enable, bit 30 = power-down [GUESS] | [SRC][LIVE] |
| SDIO LDO | `0x18800184` bit 25 = 1, bits 23, 24 = 0; gate SD_MMC (0x60.1) and bit 11 | [SRC] |
| VDAC | `0x18804004` bit 0 = 1, `0x18804084` bits 8–10 = 1 | [SRC] |
| LVDS PHY | `0x18800440` bit 2 = 1, bits 0/1 = 0; `0x1886010f`/`0x1886014f` bit 3 = 0; gates LVDS (0x8c bits 7, 8) | [SRC][DISASM] |
| MIPI, CVBS ADC, HDMI RX PHY | `0x18800064` bit 28; `0x18800180` bits 24–29; `0x18814000–0x18814030` (same values as `hc_clk_disable_all`), gates HRX (0x8c bits 11, 12) | [SRC] |
| gates closed | `0x60` bits 0, 1, 2, 3, 7–11, 13, 25; `0x64` bits 2, 3, 5–10, 12, 13, 15–18, 22–25, 28, 30; `0x8c` bits 0–3, 7–12, 14, 16–27 | [SRC] |
| gates left open | `0x60`: **SAR_ADC (12)**, DDR_PHY_APB (14), DFI (15), UART1/2 (16, 17), **WATCHDOG (22)**, **TIMER (23)**, **south-bridge clocks (28–31, IR + GPIO + UART0 live there)**; `0x64`: VOU_HD, VE, GE, UART3_4, HDMI_TX, SPO, BOOTROM, **CPU1 (31)**; `0x8c`: 4–6, 13, 15, 28–31 | [SRC] |
| DDR | the `CONFIG_CLOSE_DDR` tail (gate values `0x0e0f2f8e/0x7fffffff/0xffffffff`, controller writes `0x18801004`, `0x1883e038=0x3bc4011a`, `0x1883e042=0xf110`, DFI gate) is **absent**: golden code ends after the `0x60` bits 3, 10, 9, 8, 7 [DISASM `0x8009e3ec–0x8009e428`]; constant `0x3bc4` occurs nowhere in the boot or main image | [DISASM] |
| `standby_ddr_set` | absent (no `ddr-gpio`) | [DISASM][DTS] |

The code runs from locked cache, so DDR is not needed while waiting. Whether DDR keeps a clock
(and its contents) during standby depends on which PLL feeds the DDR PHY: not determined, and
irrelevant because wake is a reboot.

## 4. Wake detection

### 4.1 IR (SoC IR block `0x18818100`, pad L14 function 1)

`standby_ir_init` [SRC `standby.c:368`, registers in `standby_priv.h`]:

| Off | Name | Value written | Meaning |
| --- | --- | --- | --- |
| `0x00` | CFG | `0x80 | 3` | bit 7 enable; low bits sampling select `(12*8)>>5 = 3` (8 µs per FIFO unit) |
| `0x01` | FIFOCFG | `0x80 | 32` | bit 7 FIFO reset; FIFO threshold 32; reading it returns the fill count in bits 6:0 |
| `0x02` | TMO_THRESHOLD | `24000/(8<<7) − 1 = 22` | end-of-frame timeout ≈ 23.5 ms |
| `0x03` | NOISE_THRESHOLD | `80/8 = 10` | glitch filter 80 µs |
| `0x06` | IER | `3` | FIFO + timeout interrupt enable (not serviced: interrupts are off) |
| `0x07` | ISR | write `3` to clear | bit 0 FIFO, bit 1 timeout |
| `0x08` | FIFO | read | bit 7 = 1 space / 0 pulse; duration `((x & 0x7f) + 1) * 8 µs` |

The monitor reads ISR, drains `FIFOCFG & 0x7f` bytes, merges equal-level runs, runs the Linux-derived
NEC state machine (header 9 ms ± 1.1 ms, bits 562 µs units) and compares the scancode with the DT
list [SRC `standby_ir_rx_interrupt`, `standby_ir_nec_decode`]. This is the same block and protocol the
LuxMIPS `hc16xx-ir` driver uses; there the IRQ (19) never fires either, which matches the vendor's
choice of polling here.

### 4.2 SAR ADC channel 0

`standby_saradc_interrupt`: `raw = *(u8*)(0xb88184d0 + ch')` (`ch' = ch>3 ? ch+2 : ch`), window as
in §2, **3 consecutive loop iterations** inside the window → exit. The loop has no delay, so the
"debounce" is three reads of the same latched sample [SRC][GUESS]. `queryadc` is the inverse (wake when
the value leaves the window, e.g. a lid or power-good divider); not used here. Register map:
`ADC_KEYS.md`.

### 4.3 Not used on the VF320

GPIO wake (DT `gpio`, 4 matches), timer wake (DT `time`, Timer0 count `0x18818a0c`), `ddr-gpio`,
companion-chip wake. On other HiChip designs the Bluetooth chip receives IR/ADC keys itself and
switches the SoC supply (`ac6956cgx.c` opcodes 0xe4 IR key, 0xe5 ADC key, 0xe7 IR power key, 0xea
`SET_BT_POWER_PINPAD_OFF`, and the vendor app calls `BLUETOOTH_SET_POWER_PINPAD_OFF` "so soc can
standby") [SRC]. The golden VF320 driver knows none of these opcodes and powers the chip off instead
(`AC6955F.md` §2) [DISASM].

## 5. Exit = watchdog reboot

`standby_exit` → `standby_reboot` (golden `0x81e1ce04`) [SRC][DISASM]:

1. `standby_reset_cpu_clock`: `0x18800490` bit 5 = 0; WDT safety net; MCPU select back to 4 (strap
   900 MHz), `0x74` bit 22 = 1; SCPU left to the bootloader.
2. `0x18818504 = 0`, `0x18818500 = 0xfffffff0`, `0x18818504 = 0x26` (enable + reset enable, clkdiv 2),
   spin. The WDT overflows within 16 ticks and resets the SoC.

`CONFIG_STANDBY_REAL_MODE` would instead call `standby_ddr_refresh_mode_exit` (`0x1883e038 =
0x33c00012`, `0x1883e03c = 4`, `0x1883e042 = 0xf000`, `0x1883e08f = 0x80`, `0x1883e03e = 0xcc`,
`0x18801033` bit 0 = 0) and return to the caller; its `close_clocks` only puts DDR into
self-refresh and nothing restores PLLs or gates. The function body exists in the golden standby
section (`lui 0x33c0` at `0x81e1cdac`) but is unreachable [SRC][DISASM]. There is no tested warm-resume
path in any vendor build.

## 6. Rails and GPIOs involved

| Signal | Pad / path | Run state | Standby | Ev |
| --- | --- | --- | --- | --- |
| `lcd-power-gpios-rtos = <0x64 1>` | **T04** (GPIO_T bit 4; SD_D3 pad). The LVDS driver drives `active` for `LVDS_SET_GPIO_POWER(0)` ("power close") and `!active` for 1, so with `active = 1` the line is **low = powered** | out 0 in loader and Linux [LIVE `0x18800354` bit 4] | 1 | [SRC `lvds.c:129`][LIVE][GOLDEN] |
| `upgrade_led led-gpio = <0x64 0>` | same pad T04 (see `PWM_FAN_LED_THERMAL.md` §2) | — | — | [DTS] |
| `lcd-backlight-gpios-rtos = <0x01 0>` | **L01**, active 0 → run = 1 | out 1 [LIVE `0x18800054` bit 1] | 0 | [SRC][LIVE] |
| backlight PWM | PWM0 on **T00** fn 4, `/dev/pwm0`, 20 kHz, 100 % | duty 100 % [LIVE `0x1881841c = 0x05470000`] | duty 0, then pad parked low | [DTS][LIVE][GOLDEN] |
| LVDS pad DN6 | `0x95` = `PINPAD_LVDS_DN6` (LVDS ch1 is in GPIO mode) | not determined | 0 | [GOLDEN] |
| panel STBYB / RESET / SPI | LVDS CP1 `0x98` / CN1 `0x99` / DP4, DP5, DN5 | — | via `/dev/lcddev` ← 0 | [DTS] |
| amp mute | companion PB11 via opcode **C7** | 0 | 1 | [DISASM] |
| amp enable | **T05** (`0x18800354` bit 5) | 1 under Linux [LIVE] | 0 | [GOLDEN][LIVE] |
| Bluetooth chip | opcode **0x03** power off | on | off (no SoC reset/power line exists) | [DISASM] |
| backlight enable | companion PC7 via **C6** | 1 | not sent by the standby code; not determined after 0x03 | [DISASM] |
| audio pads | L02, L03 (boot path), L05 (both) | I2S / SPDIF | GPIO out 0 | [GOLDEN] |
| Wi-Fi module | `wifi_pw_enable` **disabled** in DT → no power switch; USB suspend attempted (§3 step 5) | on | on, unclocked USB | [DTS][DISASM] |
| DDR power | `ddr-gpio` absent | on | on | [DTS] |
| fan | no control anywhere (see `PWM_FAN_LED_THERMAL.md` §3) | — | — | [SRC][DTS] |
| 3.3 V monitor (`pok`) | SYS `0x18800450`, IRQ `POK_OUT_INTR` = 8+32+26 | driver not built (no strings in golden) | — | [SRC][DISASM] |

POK registers [SRC `drivers/pok/pok.{c,h}`]: init writes `0x450 = 0`, byte `+1 = 0x08`, `+2 = 0`,
`+3 = 0x0c`, byte `+0 = 0x31`; status bit 17 = VDD33 above threshold, bit 11 = falling (< 2.5 V)
flag, bit 10 = rising (> 3.1 V) flag; clear by writing `0x0c` to byte `+3`; re-arm `0x0c000401`
(rise) / `0x0c000831` (fall). Useful later for "save on power loss"; not needed for standby.

## 7. Clocks and resets summary

| Item | Register | Note | Ev |
| --- | --- | --- | --- |
| clock gates | `0x18800060/64/8c`, 1 = gated | live under loader and Linux: `0x60 = 0x0e0c0f8e`, `0x64 = 0x3cc94f50 / 0x3cf9cf50`, `0x8c = 0xf8009e7f / 0xffff9e7f`; SAR_ADC, WATCHDOG, TIMER, SB clocks and CPU1 all open | [LIVE] |
| resets | `0x18800080/84/88` | all 0 in both dumps; WDT IP reset = `0x80` bit 23 (pulsed by `CONFIG_SYS_RST_WDT`) | [LIVE][SRC `arch/mips/init_hook.c`] |
| CPU clock selects | `0x18800074[10:8]` MCPU (4 = 900 MHz strap, 6 = 24 MHz, 7 = digital PLL `0x380`), `0x1880009c[10:8]` SCPU (5 = 24 MHz, 7 = digital PLL `0x3b0`, bit 19 = PLL select), `0x74` bit 22 = apply | live: MCPU 4 (loader) / 7 (Linux), SCPU 0 | [SRC init_hook.c][LIVE] |
| chip id | `0x18800000` | `0x1600ab01` | [LIVE] |
| scratch that survives WDT reset | `0x18818a70` boot flag, `0x18818a71` slot, `0x18818a00` (`0x5991` = reboot into USB upgrade; bits 30/31 keep USB clocks for hcprogrammer) | [SRC] |

## 8. LuxMIPS: proposals

### 8.1 (a) Warm standby with IR wake — "display-off standby" (effort S, risk low)

Linux stays running; only the visible and audible parts are switched off. Everything below is
already done by our own code somewhere (loader, `snd-vf320`, `hc16xx-ir`):

1. Panel/light: fb blank + video plane off (`DE_VIDEO_PLANE.md`), PWM0 duty 0 (or channel disable,
   `0x18818414` bit 7), companion **C6 = 0**, then T04 = 1, L01 = 0, LVDS DN6 = 0 in that order (vendor
   order). Wake: reverse order, C6 = 1 last (as the loader does).
2. Audio: C7 = 1, T05 = 0 (amp off; vendor order mute → 200 ms → disable).
3. Optional: Wi-Fi `ip link set wlan0 down` / unbind; stop the SCPU job runner.
4. Wake: the existing `hc16xx-ir` evdev KEY_POWER (scancode 0x140, also 0x300) handled by a small
   user-space daemon; panel keys once `ADC_KEYS.md` is implemented (KEY_POWER window).

CPU clock: lowering the MCPU clock under a running Linux is not recommended: timekeeping takes its
rate from `/clocks/fdig` (`OVERCLOCK_2026-11-16.md`). Kernel suspend-to-idle (`s2idle`) does not help
until the IR IRQ works: the IR driver polls with an hrtimer, which is frozen in s2idle, so nothing
would wake the system.

### 8.2 (b) True low-power standby

**B1, recommended: let our loader do what the golden loader did** (effort M, risk medium because it
needs a new loader; RULE 3 applies).

- Linux `poweroff` (new `pm_power_off` in `arch/mips/hc16xx/board.c`, or a user-space step before
  `reboot`) writes a request into the WDT-surviving scratch area, e.g. slot byte `0x18818a71` feature
  nibble (an unused value such as `0xf0`) or the low half of `0x18818a00` with a new magic, then does
  the existing WDT restart (`board_restart`).
- Loader: build with `CONFIG_BOOT_STANDBY=y` + `CONFIG_DRV_STANDBY=y` (`CONFIG_STANDBY_IR_WAKE_UP`),
  change the condition in `cmd/standby.c` from "COLD" to "COLD and standby on plug-in is wanted, OR
  request flag set" (clear the flag first), and add the golden-only extras: I2S pads low, LVDS DN6 low,
  companion C7=1 / 0x03 before entering. The vendor driver, DT node and wake logic are reused unchanged
  and are proven on this exact board by the golden.
- Wake = WDT reset = normal boot (≈ 20–30 s to a Linux login; `BOOT_UART_SOUND_2026-11-15.md` timings).
- Test path: USB-loaded loader first (no flashing), then HCFOTA via `vf-boot fota` with the CH341A on
  hand.

**B2: the same loop inside Linux** (effort M–L, risk medium): port `standby.c` + `standby_cache.S` as
the `pm_power_off` handler after `kernel_power_off()` has synced and unmounted. Needs a linker section
for cache locking (the vendor relies on `.standby.*` sections and `__STANDBY_*` symbols), and the I-cache
lock code must run with interrupts and the second CPU quiet. Gains nothing over B1 except no loader
change.

**B3: SCPU as the standby monitor** (effort M, risk medium): Linux shuts down; the SCPU (24KE,
already runs our `vfrt` firmware, `vf320-scpu` memory note) polls the IR FIFO and ADC channel 0 from
cached DDR, after the MCPU has switched itself to 24 MHz and spins (or is held in reset; reset control
of the MCPU itself is not known). On a hit the SCPU arms the WDT (`0x18818500/04`). Constraints from the
memory note: the SCPU must not execute uncached from DDR, must not `wait` with interrupts off, and the
current `vfrt` start is only ~50 % reliable. CPU1 gate (`0x64` bit 31) must stay open, and DDR must stay
clocked (do not copy the vendor PLL power-down blindly; keep the PLL that feeds the DDR PHY, which is
not determined). Interesting only if the loader must stay untouched.

**Warm resume (suspend-to-RAM)**: no vendor code path is tested (§5); needs DDR self-refresh
entry/exit, PLL restore and a MIPS suspend path in the kernel. Effort L, risk high. Not recommended now.

**Role of the SCPU in the vendor standby**: none. In the boot-time standby it has not been started; in
the app-time standby its clock select drops to 24 MHz and its gate stays open, so it keeps running
whatever the AVP firmware was doing (presumably idle) until the WDT reset [SRC][DISASM].

## 9. Not determined

| Item | Status |
| --- | --- |
| Board current in golden standby vs. Linux idle vs. display-off | never measured; needed to judge B1 vs 8.1 |
| What T04 switches physically (panel supply or light-engine supply) and what LVDS DN6 does | DT names only; vendor sister boards use T04 as backlight enable or power key |
| Whether PC7 (backlight enable) and PB11 keep their state after Bluetooth opcode 0x03 | not determined |
| Meaning of SYS `0x18800200` bit 16, `0x470` bits 3–5, `0x490` bit 5, PLL bit 30 | written by the vendor, not named |
| Which PLL clocks the DDR PHY; DDR state during standby | not determined |
| Effect of the misaddressed USB suspend writes (`+0xE00`, `+0x04`) | probably none |
| Source of IR scancode 0x300; use of the golden `adc-val-alt` property | unknown |
| Whether MCPU can be held in reset from the SCPU (for B3) | not found in the SDK |

## 10. Files (`scratchpad/parity-20261117/hwblocks/`)

| File | Content |
| --- | --- |
| `live_sys_decode.py` | decodes gates, resets, clock selects, PLLs, SAR wait registers and the T/L GPIO pads from the on-disk `*.vfd` dumps (file-only) |
| `adc_keymap.py` | decodes `standby`, `key-adc@0`, `hcfota-upgrade` from the golden DTS; scancodes, ADC windows, adc-keys fragment |
| `probe_hwblocks_ro.sh`, `decode_probe.py` | proposed read-only live probe (not run) and its decoder; gate-checked before touching any south-bridge block |

Golden references used: boot `0x826d8c44` (main), `0x826dad44` (`boot_enter_standby`), main
`0x8001b98c` (`enter_standby`), `0x8009e538` (DT parse), `0x8009eaec` (`standby_enter`), `0x81e1d600`
(`standby_enter_reboot`), `0x8009da3c` (CPU clock), `0x8009dad4` (USB), `0x8009db40` (close clocks),
`0x81e1ce04` (WDT reboot), `0x81e1d77c` (cache lock), BT dispatch `0x800ea620` / table `0x81b67700`.
