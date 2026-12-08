# HC16xx / D3100 PWM, LEDs, fan, thermal (+ watchdog, eFuse, RTC, GPIO keys)

2026-11-17 factory analysis, updated 2026-11-18 with Linux register readback. Evidence tags as in
`STANDBY_POWER.md`. Scripts: `scratchpad/parity-20261117/hwblocks/`.

## 0. Result in one screen

| Item | Finding | Ev |
| --- | --- | --- |
| PWM block | `0x18818410` (`PWMCTRL`), 6 channels, counter clock 27 MHz (37 ns) / divider; no own clock gate, no IRQ line in `peripherals.ld` | [SRC] |
| PWM on the VF320 | only **pwm@0 on pad T00 function 4** (`SD_PWM0`; datasheet name PWM_1 on pin 96) = `backlight-pwmdev` of the LVDS node | [DTS][SRC pinmux] |
| Backlight frequency | `backlight-frequency = <0xc350>` is used as **period_ns = 50000 → 20 kHz** (not 50 kHz). Live `0x1881841c = 0x05470000`: high 1351, low 0 → 50.0 µs, **100 % duty** | [SRC lvds.c][LIVE BOOTLOADER_BUILD_2026-06-23.md] |
| LEDs | no status-LED GPIO; `upgrade_led` uses **T04, the same pad as `lcd-power`**: the "LED" is the panel/light supply, blinked during HCFOTA | [DTS][GOLDEN] |
| `libws2811.a` | a stub: creates a task that sleeps 2 s in a loop; no register access; not linked in the golden | [DISASM] |
| Fan | connector **J5 FAN+ / FAN− / NC** on the Bluetooth strip (2-wire, no tach). No fan code or DT entry anywhere (SDK, golden, companion protocol) → **not SoC- or companion-controlled; most likely always powered** | [PHOTO][SRC][DISASM] |
| Thermal | **no on-die temperature sensor, no thermal ADC channel, no over-temperature logic** in datasheet, SDK, vendor Linux drivers or golden. Only proxy: the RTL8733BU Wi-Fi RF thermal meter | [SRC][DISASM] |
| Watchdog | `0x18818500`, IRQ 23 (Linux), gate `0x60` bit 22, reset `0x80` bit 23; already used for restart by our kernel | [SRC][LIVE] |
| eFuse / chip id | eFuse controller `0x18818e00` (from golden code), 256 bits; chip id `0x18800000 = 0x1600ab01` | [GOLDEN][LIVE] |
| RTC | external AT8563 driver only; not on the VF320 | [SRC][DTS] |
| GPIO keys | driver exists, no node on the VF320 | [SRC][DTS] |

## 1. PWM

### 1.1 Registers (HC16xx layout) [SRC `drivers/pwm/pwm_reg_struct.h`, vendor Linux `pwm-hc.c`]

| Off | Field | Notes |
| --- | --- | --- |
| `0x00` | [29:16] `pwm_clksel` (divider), bit 30 `pwm_clken`, bit 31 `pwm_enable` | common to all channels |
| `0x04+n` (byte) | bit 4 `polarity`, bit 7 `channel_en` | n = 0..5 |
| `0x0c+4n` | [15:0] `low_level_counter`, [31:16] `high_level_counter` | in divided 27 MHz ticks |

`h = duty_ns / div / 37`, `l = (period_ns − duty_ns) / div / 37`; `CONFIG_RANGE_AUTO_SET` picks the
smallest `div` with `div·37·65535 > period_ns`. Frequency = 27 MHz / (div · (h + l)). The PWM page is
shared with the SAR ADC (`0x18818400`); the vendor Linux DT overlaps the two `reg` ranges.

Channel → pads (function number) [SRC `hc16xx_pinmux.h`]: PWM0: L00(4), L11(4), L15(5), B00(5), B03(5),
B10(5), B21(5), R03(3), **T00(4)**; PWM1: L10, L16, B02, B11, B22, R02, T09; PWM2: L06, L14, L17, B01,
B06, B23, R07, R08, T12, T19; PWM3: L04, L07, L18, B05, B14, B24, R05, T11, T20; PWM4: L05, L08, L19,
B04, B16, R06, T14, T21; PWM5: L09, L20, B07, B18, T10, T13, T14.

### 1.2 VF320 use

- DT: `pwm@0 { pinmux-active = <0x60 4>; devpath = "/dev/pwm0"; }`; `lvds@… { backlight-pwmdev =
  "/dev/pwm0"; backlight-frequency = <0xc350>; }`; `lcd { pwm-power-duty = <0x64>; }` [DTS].
  `lvds.c` stores `backlight-frequency` into `pwm_backlight.period_ns` [SRC `lvds.c:557`];
  `LVDS_SET_PWM_BACKLIGHT(duty%)` sets `duty_ns = period/100*duty`. `pwm-power-duty` (100 %) is read by
  `api_pwm_backlight_ws_init` (golden `0x8004825c`) and by the boot logo path (golden boot `0x826db0c4`,
  "pwm backlight_value") as the brightness ceiling [GOLDEN].
- Live factory state: PWM0 enabled, 100 % [LIVE quoted in `docs/bootloader/BOOTLOADER_BUILD_2026-06-23.md`].
- What PWM0 drives: the DT calls it backlight; the board has an LED-engine connector `LED+ / LED−` with
  an `R080` (80 mΩ) sense resistor and a power inductor next to it [PHOTO board-top-full.png]; the
  reference design drives its LED driver's `EN/PWM` pin from a SoC line `BL_EN` [SCH]. So PWM0 is most
  likely the light-engine dimming input [GUESS]; the light also needs the companion's PC7 (opcode C6).
- Linux driver shape: mainline `pwm_chip` (`hichip,hc16xx-pwm`, ~150 lines, `.apply` computing div/h/l,
  `.get_state` reading back the loader's 100 %) + optional `pwm-backlight`. Map with `devm_ioremap`
  (shared page). Effort **S**, risk **low–medium**: duty 0 or a wrong polarity darkens the projector, so
  the driver must adopt the running state and never reset the channel at probe.

## 2. LEDs and the T04 overlap

- `lcd-power-gpios-rtos = <0x64 1>` and `upgrade_led { led-gpio = <0x64 0>; }` both name **pad 0x64 =
  T04** (GPIO_T bit 4, SD_D3 pad, function 0) [DTS][SRC pinpad.h].
- `lcd-power` semantics in `lvds.c`: `LVDS_SET_GPIO_POWER(0)` ("close") drives `active`,
  `LVDS_SET_GPIO_POWER(1)` drives `!active`; with `active = 1`, **T04 low = powered**. Live: T04 output 0
  in loader and Linux [LIVE `0x18800354`]; the golden standby drives it to 1 [GOLDEN `0x800476e0`].
- `upgrade_led` in the golden (boot `0x826daba0`/`0x826daaf4`, main `0x80058b50`/`0x80058a1c`): init T04
  = 0 (powered), during an upgrade toggle 700 ms / 700 ms, end: error → `active` (0), success → 1. So the
  "LED" is the panel/light supply itself: the picture flashes while an HCFOTA runs. The vendor's sister
  board `cb-d3100-v10-projector_c1_ak02` uses T04 as backlight enable **and** upgrade LED the same way
  [SRC DTS]. Resolution: intentional sharing, consistent polarity (`led on` = 0 = powered). Our loader is
  built without `CONFIG_BOOT_UPGRADE_SHOW_WITH_LED`, so it never blinks T04 [SRC configs].
- No other LED in DT. Photos: D7/D8 on the Bluetooth strip and a round part on the key board are
  unidentified (LED or not: not determined) [PHOTO].
- `libws2811.a`: one object, `ws2811_start(pin)` allocates 8 bytes and starts `ws2811_run_thread`, which
  loops `enter/exit critical; usleep(2000000)` — no GPIO or register writes; no `ws2811` string in the
  golden [DISASM `mipsel-linux-objdump` of the archive]. No addressable LED support exists.

## 3. Fan

- [PHOTO `board-closeups/bt-strip-u5.png`, `old-unit-2026-11-16/bt-area-closeup.png`]: J5 (3-pin, white
  header) next to U5, silk **FAN−, NC, FAN+**; C433 sits beside it. No tach line. Q10/Q11 (SOT-23) and
  R114/R120/R123 are nearby, but Q10 carries a "TX" label (UART path); no switching element can be traced
  to FAN− from the photos.
- Firmware: no "fan" string in the golden main or boot image, no fan node or driver in any vendor DT,
  SDK source or app; only pwm@0 is enabled and it is the backlight; the golden standby pad-parking list
  (`STANDBY_POWER.md` §3.1) is a generic list, not a fan control [SRC][DISASM].
- Companion: the golden Bluetooth driver never sends the AC6956C pin/PWM opcodes (0xe0 pin function,
  0xe1 GPIO polarity, 0xeb PWM param); the AC6956C reference uses 0xeb for an LCD backlight, not a fan
  [SRC `ac6956cgx.c`][DISASM `0x800ea620`].
- Verdict: **not software-controlled; most likely runs whenever the board supply is up**, including in
  vendor standby (medium confidence). A multimeter on FAN+/FAN− vs GND (running, golden standby) settles
  whether a hardware switch exists. LuxMIPS: nothing to drive; no fan-speed control possible.

## 4. Thermal

- Datasheet: no sensor section; only "Ta = 25 °C" characterisation; POK = supply monitor [SRC datasheet].
- SDK RTOS + vendor Linux drivers: no thermal/tsensor driver or register; the only "temperature" hit is a
  camera sensor table (`dvp/gc0328`) [SRC grep].
- Golden: only "Color Temperature" UI strings; no temperature read, no over-temperature shutdown
  [DISASM strings].
- SAR ADC: the single channel is the key ladder; no thermistor [SCH][DTS].
- Prebuilt Wi-Fi libraries and our RTL8733BU driver contain the Realtek RF **thermal meter**
  (`halrf_do_thermal`, `thermal_value` in TX power / crystal tracking) [SRC]. That is the only
  temperature-like reading on the board: relative units, Wi-Fi module only (bottom side, near the SoC).
  Exposing it (debug print `DBG_RF_TX_PWR_TRACK` or a small proc read) is effort S.
- Context: two hard hangs after ~5 h at 1188 MHz were attributed to heat without data (memory
  `vf320-overclock`). Without a sensor, a soak test at fixed clock is the only check.
- **Verdict: no on-die temperature sensor exists or is exposed.**

## 5. MISC

### 5.1 Watchdog [SRC `drivers/watchdog/{watchdog.c,wdt_reg.h,wdt_reg_struct.h}`, vendor Linux `hc_watchdog.c`]

| Item | Value |
| --- | --- |
| Base / IRQ | `0x18818500` (`WDT0`); `WTD_INTR` = 8+23 (Linux 23, vendor DT `hichip,watchdog`, `timeout-sec = 30`) |
| `+0x00` count | up-counter, timeout at overflow from `0xffffffff − ticks` |
| `+0x04` conf | [1:0] clkdiv (/32, /64, /128, /256), bit 2 en, bit 3 overflow (RO), bit 4 ien, bit 5 wdten |
| Clock | gate `0x18800060` bit 22 (open [LIVE]); `watchdog.c`: 24 MHz/32 (`usec*24/32`); `hw_watchdog_reset` assumes 27 MHz/128 with conf `0x26` — inconsistent, ±12 % |
| Reset | `0x18800080` bit 23 pulsed by `CONFIG_SYS_RST_WDT` (set in our loader config) |
| Modes | `CONFIG_WDT_MODE_WATCHDOG` (wdten) or TIMER (ien → notifier); golden: `CONFIG_DRV_WDT`, 20 s, app feeds in its main loop (`api_watchdog_init`, `loop_watchdog_feed`) and stops it before standby |
| Linux now | `board_restart()` writes count `0xfffffffa`, conf `0x26` |

Linux driver shape: mainline `watchdog_device` (start/stop/ping/set_timeout, `restart` handler replacing
`board_restart`), clkdiv 3 for long timeouts (24 MHz/256 → max ≈ 45 800 s). Do not copy the vendor's
`t * 1000000 * 24` arithmetic (32-bit overflow above 178 s). Effort S, risk low (a wrong timeout only
reboots).

### 5.2 eFuse and chip id

- Layout [SRC `hcuapi/efuse.h`]: 256 bits; zone 0–1 unique ID (vendor), zone 2 HiChip reserved, zones 3–7
  customer (customer word 0 = SAR ADC calibration in the key-ADC driver), bits 248–255 write protect.
- Driver `libefuse.a` is binary; the golden code shows the controller at **`0x18818e00`**: `+0x00` [1:0]
  command (1 = read, 2 = program), `+0x08` status (bit 31 ready; bits 26/27 program done/error),
  `+0x10–0x2c` 256 data bits, `+0x40` program key `0x16004843` [GOLDEN `0x80436cfc`, `0x80436d6c`,
  `0x80436fa4`]. A read needs a write (command 1); programming burns fuses irreversibly.
- `EFUSE_GET_CHIPID` enum: D3100 = 301 [SRC `chipid.h`]; SoC id register `0x18800000 = 0x1600ab01`
  [LIVE]. The golden also derives an obfuscated ID from the unique ID (`0x804373b0`).
- Linux: read-only nvmem driver (refuse command 2), effort S, risk medium only because of the program
  path; not needed for any current feature. Not included in the read-only probe (no gate known).

### 5.3 RTC

Only `drivers/rtc/AT8563` (external I²C RTC) exists. The VF320 has `CONFIG_DRV_RTC` off, every I²C master
disabled in the DT, no "8563" string in the golden; `RTC_INTR` (8+22) exists in `peripherals.ld` but no
internal RTC register block is defined. **No RTC on the VF320**; time comes from NTP [SRC][DTS][DISASM].

### 5.4 GPIO keys

`drivers/gpio/hc_gpio_key.c` polls DT-listed GPIOs (10 ms debounce) and reports key codes; vendor Linux
`gpio-key-hc.c` is the same. No `gpio-key` node in the VF320 DT and `CONFIG_DRV_GPIO_KEY` is off
[SRC][DTS]. If a hidden power button turns up on a GPIO, mainline `gpio-keys` is enough.

### 5.5 POK (power OK)

3.3 V supply monitor at SYS `0x18800450`, IRQ 8+32+26; DT node enabled but the driver is not built in
the golden. Details in `STANDBY_POWER.md` §6.

## 6. Proposed read-only probes (not run)

All in `probe_hwblocks_ro.sh`, decoded by `decode_probe.py`:

| Register | Why safe |
| --- | --- |
| `0x18800060/64/8c`, `0x80–0x88`, `0x74`, `0x9c`, `0x380–0x3b0`, `0x160–0x170`, GPIO `0x50–0x58`, `0x350–0x358`, pinmux bytes `0x188004a1–a5/ae`, `0x18800560/64/65/6e/73`, `0x200`, `0x450`, `0x470`, `0x490` | SYS block = clock/reset/pinmux controller, always clocked; the same range is dumped by the loader every boot and was read under Linux before |
| PWM `0x18818410–0x18818430` | read only after `0x60` bit 28 = 0; south-bridge APB (same bus as UART0 `0x18818300`, in constant use by Linux); no PWM gate exists; `0x1881841c` was read live before without harm |
| WDT `0x18818500/04` | after `0x60` bits 28 and 22 = 0 (both 0 in all dumps) |
| Timer scratch `0x18818a00`, `0x18818a0c`, `0x18818a70` | after bits 28 and 23 = 0; shows the boot flag (COLD/WARM) |

Not proposed: eFuse `0x18818e00` (no gate known, read needs a write), any write to PWM duty (would
change the picture brightness; only with someone watching the picture).

## 7. Not determined

| Item | Status |
| --- | --- |
| Whether PWM0 really dims the light engine (vs. panel) | DT + photo only; a duty write test watched on the wall would prove it |
| Fan supply path (always on vs. hardware switch) | needs a multimeter |
| What T04 switches physically | panel or light supply |
| Identity of D7/D8 and the round part on the key board | photo resolution |
| WDT counter clock (24 vs 27 MHz) | vendor code inconsistent |
| eFuse controller clock gate | none known |

## 8. Files (`scratchpad/parity-20261117/hwblocks/`)

`probe_hwblocks_ro.sh`, `decode_probe.py` (probe + decoder, PWM frequency/duty decode verified against
the live `0x05470000`), `live_sys_decode.py` (gates/GPIO from on-disk dumps), `adc_keymap.py`.

### LuxMenu backlight control, 2026-11-18

With the normal Linux image and the lamp on, the test unit reported SYS gate
0x0e0c0f8e, T00 mux 0x04, PWM clock control 0xc0010000, channel 0 control 0x80
and counter pair 0x05470000 (capture in `scratchpad/controls-20261118/pwm-before.log`).
The menu adopts that route and preserves its 1351-tick
period. A duty change writes one 32-bit word at 0x1881841c. The control range is
5–100% in five-point increments so the menu stays visible. Range and percentages
refer to the electrical duty cycle. The relationship to lumens requires optical measurement.

Settings → Picture → Lamp brightness writes PWM0. Image brightness on the same
page adjusts post-mixer RGB gain. Both work while displaying the menu, games
or video. Lamp brightness saves to `/var/lib/luxmips/lamp` after a half-second
without edits, and OK recalls the factory 100%. The backend requires the D3100
compatible, open APB gate, T00 function 4, divider one, normal polarity, active
channel and recognised duty encoding. It yields to a kernel PWM driver.

`make -C luxmips/src/luxmenu check-lamp` verifies fixed total ticks across the
whole slider, foreign-register refusal, persistence and rollback. The native
MIPS build of `sim/test_lamp.c --roundtrip` previews 65% for four seconds, then
restores the exact initial 0x05470000 word. Its preference storage is isolated
in a temporary directory. On the running D3100 the native test read back
0x05470000 → 0x036e01d9 → 0x05470000 with clock control 0xc0010000 and channel
controls 0x00000080 preserved (`scratchpad/controls-20261118/lamp-live.log`).
The board identifies itself with two NUL-delimited compatible strings,
`hichip,hc16xx-d3100` and `hichip,hc16xx`.
