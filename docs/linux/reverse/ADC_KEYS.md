# HC16xx / D3100 SAR ADC and panel keys

2026-11-17. Static analysis only (vendor RTOS + Linux GPL drivers, golden firmware, DB-D3100
schematics, board photos); the projector was not touched. Scripts: `scratchpad/parity-20261117/hwblocks/`.
Evidence tags as in `STANDBY_POWER.md` ([SRC] [DTS] [GOLDEN addr] [DISASM] [LIVE] [SCH] [PHOTO] [GUESS]).

## 0. Result in one screen

| Item | Finding | Ev |
| --- | --- | --- |
| Block | SAR ADC registers at `0x18818400` (used offsets `0x0c`, `0x70–0xd7`), plus per-channel "wait" registers in SYS at `0x18800160–0x18800173`. The PWM block sits inside the same 256-byte page at `0x18818410–0x18818433` | [SRC peripherals.ld `ADCCTRL`, `adc_16xx_reg_struct.h`] |
| Input | one dedicated analog pin `SARADC_IN0` (LQFP pin 93, supply `VADC_VDDA` 3.3 V), 8 bit, **0–2 V** | [SRC datasheet §2.11, pin table] |
| IRQ | `SAR_ADC_INTR` = 8+32+5 = 45 (RTOS numbering), Linux hwirq **37** (vendor Linux DT). Only "out_wait_end" is used | [SRC] |
| Clock / reset | gate `HC16_SAR_ADC_CLK` = `0x18800060` bit 12 (1 = gated) plus south-bridge clocks bits 28–31; **open** under loader and Linux. No reset bit known | [SRC hc_clk_gate.c][LIVE] |
| State left by our loader | key-ADC init for channel 0 and the auxiliary channel 5 already ran: SYS `0x18800160 = 0x040404f8`, `0x18800168 = 0x100010ff`, `0x18800170 = 0x10081000` exactly match the vendor init values | [LIVE linux-idle-1.vfd] |
| VF320 key map | ladder idle 1890 mV; 6 windows: POWER 0–100, OK 201–485, EXIT 486–774, RIGHT 775–1040, MENU 1041–1350, LEFT 1351–1550 mV | [DTS] |
| Physical keys | **yes**: a separate key board with at least **SOURCE** and **ESC** tact switches and ladder resistors; it continues out of frame, total key count not determined | [PHOTO soc-flash-hdmi-keys.png] |
| `hcfota-upgrade adc_key = 0x201` | a key **code** (KEY_NUMERIC_1), not a voltage; not in the key map; no code in the golden loader reads it → inert | [DTS][DISASM] |
| Linux driver | IIO ADC driver (polled, channel 0) + upstream `adc-keys`; effort **S**, risk **low** | §7 |

## 1. Hardware

- Datasheet: "1 channels data for SARADC, 8 bits, single-end input range 0 V to 2 V" [SRC
  `docs/hardware/datasheets/HiChip_D3100_Datasheet.pdf` §2.11, pin 93 `SARADC_IN0`]. The register file
  has six channels (`count_end_thr[6]`, `def_val[6]`, …); only channel 0 is bonded out on the D3100.
  The vendor also programs channel 5 (`set_mult_channel`, `def_val = 0xff`); what is connected to it
  internally is not determined.
- Reference board DB-D3100 V1.1 [SCH sheet 5]: `ADC8B_IN0` = 15 k (R34) from VDD33 to the node, 20 k
  (R32) to ground → idle **1.89 V, ADC = 241** (`0xf1`); keys add R40 2.4 k (UP 0.41 V, ADC 53), R39
  5.6 k (DOWN 0.75 V, 95), R38 10 k (LEFT 1.02 V, 130), R37 15 k (RIGHT 1.23 V, 157), R36 27 k (OK
  1.43 V, 183), R35 100 k (EXIT 1.74 V, 222). 241 / 1.89 V ≈ 127.5 codes/V → full scale ≈ 2.0 V,
  consistent with the datasheet.
- `0xf1` (241) is also the vendor's default calibration (`standby.c`), and `hc_16xx_query_adc.c`
  normalises raw values to 241 [SRC].

## 2. Register map (`0x18818400`, real offsets)

The header comments say `enable_ctl` = `0x86`, `status_ctl` = `0x88`; with `channel_read` being a
`uint32_t` at `0x84` the C layout (and the golden boot code) puts them at **`0x88` and `0x8a`**
[SRC][GOLDEN boot 0x826f9a2c: `*(u16*)(base+0x88) |= 0x40`].

| Off | Width | Field | Notes | Ev |
| --- | --- | --- | --- | --- |
| `0x0c` | 32 | `saradc_ctl`: bit 0 `saradc_pwd` (1 = power down), bit 5 `adc8b_sw_ldo_en_core`, [7:6] LDO vout sel, [15:8] `sar_clksel_core_div`, [18:16] `sar_clksel_core` | init: div `0x10`, clksel 4 (RTOS) / 3 (vendor Linux), pwd 0 | [SRC][GOLDEN] |
| `0x70` | 32 | `old_read_ch`: parts, [26:24] adc8b source sel, bit 30 `Average_sel`, bit 31 int latch | init: `&= 0x00ffffff`, then bit 30 = 1 | [SRC][GOLDEN] |
| `0x74` | 32 | bit 0 `sar_en` | 1 = converting; standby sets it | [SRC] |
| `0x84` | 32 | `channel_read` (10-bit data selects) | untouched | [SRC] |
| `0x88` | 16 | `enable_ctl`: [5:0] wait-chN counter-end int en, bit 6 `out_wait_end_int_en`, [13:8] chN counter-end int en | init: bit 6 | [SRC][GOLDEN] |
| `0x8a` | 16 | `status_ctl`: same layout, write 1 to clear | ISR reads and writes back | [SRC] |
| `0x8c` | 32 | `ctrl_reg`: [1:0] touch-panel mode (0), bit 15 `new_arc_mode_sel` (1), [21:16] chN `wait_val` enable, [29:24] `def_val_dis_chN` | init: bit 16+ch, bit 21 (ch5), bit 15 | [SRC][GOLDEN] |
| `0x90+ch` | 8 | `count_end_thr` | 9 | [SRC] |
| `0x96+ch` | 8 | `ave_thr` | 0x1e (ch0), 2 (ch5) | [SRC] |
| `0x9c+ch` | 8 | `def_val`: idle reference for the hardware compare | ch0 = calibration or 0, ch5 = 0xff | [SRC] |
| `0xa2+ch` | 8 | `cmp_def_val`: compare margin | 8 (ch0), 0xff (ch5) | [SRC] |
| `0xa8+2ch` | 16 | `count_thr` | 0x20 (ch0), 4 (ch5) | [SRC] |
| `0xc0–0xc7` | 8 | `read_data[8]` (old path) | not used by the 16xx drivers | [SRC] |
| `0xd0–0xd7` | 8 | **`read_data_2[8]`**: result of channel `ch` at index `ch>3 ? ch+2 : ch` (`IDMAP`) → ch0 = **`0x188184d0`** | read by key driver and standby | [SRC] |
| SYS `0x18800160+ch` | 8 | `wait_ch_ave_counter` | 0xf8 (ch0), 4 (ch5) | [SRC][LIVE] |
| SYS `0x18800168+2ch` | 16 | [9:0] `wait_ch_counter_threshold` | 0xff (ch0), 8 (ch5); live upper bits `0x1000` set, meaning unknown | [SRC][LIVE] |

## 3. Init sequence (vendor RTOS `hc_16xx_key_adc.c`, confirmed in golden boot `0x826f9a2c`)

1. `hc_clk_enable(SAR_ADC_CLK)` (module_system `hc_saradc_clk_init`) → `0x18800060` bit 12 = 0.
2. `set_mult_channel` (channel 5): ctl clksel 4 / div 0x10, touch mode 0, `count_end_thr[5]=9`,
   `ave_thr[5]=2`, `cmp_def_val[5]=0xff`, `count_thr[5]=4`, `ctrl_reg |= 1<<21`, `enable_ctl` bit 6,
   `ctrl_reg` bit 15, `old_read_ch &= 0x00ffffff`, `pwd = 0`, `Average_sel = 1`, `def_val[5]=0xff`,
   SYS wait ave 4, threshold 8.
3. Same for channel 0 with `ave_thr 0x1e`, `cmp_def_val 8`, `count_thr 0x20`, `def_val 0`, wait ave
   `0xf8`, threshold `0xff`.
4. Calibration (`hc_key_adc_adjust_init`): `sys_data.adc_adjust_value` from persistentmem; else eFuse
   customer word 0 (low byte, via `/dev/efuse`); then `def_val[0]` = `1890 * efuse / 1860`, or the flash
   value, or a fresh idle reading (`sar_en = 1`, 1 ms, read `read_data_2[0]` twice, 1 ms). The loader
   build leaves `sar_en = 1`.
5. `xPortInterruptInstallISR(SAR_ADC_INTR)`; input device `"adc_key"` (EV_KEY, EV_REP, EV_MSC).

## 4. Sampling, interrupt, conversion, debounce

- The hardware averages and compares with `def_val`/`cmp_def_val` and raises "out_wait_end" when the
  wait-state counter ends [SRC field names; exact semantics GUESS]. ISR: read+clear `status_ctl`,
  queue work; work reads `read_data_2[ch]`.
- Conversion to mV: `mV = raw * 1860 / efuse` (if eFuse valid and not yet trained) else
  `mV = raw * adc_ref_voltage / dyn_adjust` (`adc_ref_voltage = 1890`, `dyn_adjust` = idle raw).
- Debounce: a key is reported after **more than 5** consecutive samples in the same window (bootloader
  build: more than 1); key-up by timer 200 ms (RTOS) / 125 ms (vendor Linux) after the last sample;
  more than 10 out-of-window samples → re-learn the idle value into `def_val` (dynamic calibration);
  first-boot "training" accepts the idle value after two reads within ±2 and stores it in persistentmem
  if it differs from the stored one by more than 2.
- Vendor Linux driver bugs (do not copy): `key_map = kmalloc(sizeof(one entry))` then reads all 18 cells
  (heap overflow); `timer_clr_cnt` armed with `MS_TO_US(150 * 1000)` = 150 s; compatible string contains
  a space (`"hichip, hc16xx-key-adc"`); calibration via a binary-only `get_adc_default_val_512.o` [SRC
  `SDK-linux/.../hcdrivers/adc/`].

## 5. VF320 key map and related DT values

`key-adc@0 { adc_ref_voltage = <1890>; key-num = <6>; key-map = <min max code> × 6 }` [DTS], decoded by
`adc_keymap.py`:

| Key | Window mV | Centre mV | Raw at idle 241 | Matches reference ladder step |
| --- | --- | --- | --- | --- |
| KEY_POWER (116) | 0–100 | 50 | 0–13 | key to ground (not on the reference board) |
| KEY_OK (352) | 201–485 | 343 | 26–62 | 2.4 k (0.41 V) |
| KEY_EXIT (174) | 486–774 | 630 | 62–99 | 5.6 k (0.75 V) |
| KEY_RIGHT (106) | 775–1040 | 908 | 99–133 | 10 k (1.02 V) |
| KEY_MENU (139) | 1041–1350 | 1196 | 133–172 | 15 k (1.23 V) |
| KEY_LEFT (105) | 1351–1550 | 1450 | 172–198 | 27 k (1.43 V) |

The windows bracket the reference ladder voltages, so the VF320 ladder very likely reuses those
resistor values plus a direct-to-ground POWER key [GUESS]. This map is VF320-specific: the reference
DT (`hc16xx-db-d3100-v10.dts.avporig`) maps UP/DOWN/LEFT/RIGHT/OK/EXIT and has `hcfota-upgrade { key = <103>; }`.

- `standby { adc = <0 0 100>; }` = wake on the POWER window (see `STANDBY_POWER.md` §2).
- `hcfota-upgrade { adc_key = <0x201>; }`: `upgrade_detect_key()` [SRC `apps-bootloader/cmd/upgrade.c:225`]
  compares the value with the **key code** of EV_KEY / EV_MSC events from every `/dev/input/eventN`;
  0x201 = KEY_NUMERIC_1, which no ADC key produces. The golden loader does not contain this function at
  all (no `/hcrtos/hcfota-upgrade` path string; the node name only exists inside the DTB) → inert. Our
  SDK-based loader does contain it; only an IR remote sending KEY_NUMERIC_1 at boot could trigger it,
  and the VF320 remote has no digit keys.
- `touch-adc` disabled (resistive touch driver `hc_touch_adc.c`, not used).
- The golden app keeps `adc_adjust_val` across firmware updates (`software_update_handler`, golden
  `0x8004d920`).

## 6. Are there panel keys?

- [PHOTO `board-closeups/soc-flash-hdmi-keys.png`]: a separate key PCB above the SoC carries two tact
  switches with silk **SOURCE** and **ESC**, two resistor footprints between them (one populated), a
  mounting hole at the right end; the board continues past the left image edge, so more keys may exist.
  The DB-D3100 board names do not apply (customer board W01D3100-VF320).
- App semantics: `projector.c` treats `KEY_MENU` as the source/channel key (`KEY_MENU/*KEY_CHANNEL*/`),
  so SOURCE is probably the MENU window and ESC the EXIT window [GUESS]. The DT's POWER window plus the
  ADC standby wake suggest a power key to ground somewhere [GUESS].
- Not determined: number of keys, resistor values, connector. The read-only ladder sampling in §8 settles
  it in one minute with someone pressing keys.

## 7. Linux driver shape

- **IIO ADC driver** `hichip,hc16xx-saradc` (~150 lines): `reg = <0x18818400 0x100>, <0x18800160 0x14>`;
  map with plain `devm_ioremap` (no region request: the PWM shares the page and SYS is shared with
  everything). Probe: clear `0x18800060` bit 12 only if set (read-modify-write, never set bits), run §3
  for channel 0 only if `0x18800160` does not already hold `0xf8` (the loader did it), set `sar_en`.
  Channel 0 raw value = `read_data_2[0]`; scale = `adc_ref_voltage / idle_raw` (measure idle at probe,
  reject if < 200 or a key is held; optionally use the persistentmem value). No IRQ needed.
- **Keys**: upstream `adc-keys` (polled, `poll-interval = <50>`), nearest-threshold matching; DT fragment
  generated by `adc_keymap.py` (`keyup-threshold-microvolt = <1890000>`, press thresholds = window
  centres 50/343/630/908/1196/1450 mV). Debounce comes from the poll period; add a 2-sample filter in
  the IIO driver if needed.
- Alternative: one self-contained polled input driver (like `hc16xx-ir`), same effort.
- IRQ 37: optional later; IRQ delivery under the current port is unproven (IR IRQ 19 never fires).
- Effort **S**, risk **low**: the block is clocked and already initialised; the driver only reads, plus
  idempotent init writes.

## 8. Proposed read-only probe (not run)

`probe_hwblocks_ro.sh` reads `0x18800060` first and touches the ADC only if bits 12 and 28 are 0
(both are 0 in every dump [LIVE]); it then dumps `0x1881840c`, `0x18818470–0x188184d7` and samples
`0x188184d0` at ~5 Hz for 10 s while someone presses each panel key. `decode_probe.py` prints the
distinct raw levels and their mV. Justification: SAR_ADC and south-bridge clocks are open under Linux
(same gate values as the loader that initialised the block), the south-bridge APB also carries UART0
which Linux uses continuously, and the reads have no side effects (status bits are write-1-to-clear).

## 9. Not determined

| Item | Status |
| --- | --- |
| Number of panel keys, resistor values, which key is POWER | photo shows SOURCE + ESC only |
| What channel 5 measures; meaning of wait-threshold bit 12 (`0x1000`) | unknown |
| Exact semantics of `count_end_thr`, `ave_thr`, `count_thr`, "wait" counters | names only |
| eFuse customer word 0 / persistentmem `adc_adjust_value` on this unit | not read |
| SAR ADC reset bit | none found |

## 10. Files

`scratchpad/parity-20261117/hwblocks/adc_keymap.py` (DT decode, ladder, adc-keys fragment),
`probe_hwblocks_ro.sh` + `decode_probe.py` (proposed probe), `live_sys_decode.py` (SYS wait registers
from the on-disk dumps).
