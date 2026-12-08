# VF320 vendor audio effects: what happens to sound between the decoder and the speaker

2026-11-17. Static analysis on the laptop only, plus Unicorn emulation of the vendor objects. The
projector was not touched. Sources: the SDK (`SDK-rtos/`), the PRISTINE vendor app copy
(`SDK_variants/hclinux-2024.02.y.2/hclinux/SOURCE/applications/hcprojectorapp/hcprojector_app/`),
the TRUE golden firmware (`analysis/golden_reverse/`), the golden English UI strings
(`scratchpad/parity-20261117/golden_en_strings.txt`), and `docs/linux/reverse/AC6955F.md`. Scripts and
outputs are in `scratchpad/parity-20261117/audio/` (index in §9).

**Evidence tags**

| Tag | Meaning |
| --- | --- |
| [SRC] | vendor source or header in the repo (SDK headers, `i2so_platform_reg.c`, PRISTINE app) |
| [DWARF] | debug info of the prebuilt object (struct and parameter names, source lines, inlined names) |
| [DISASM] | disassembly of the prebuilt object |
| [GOLDEN addr] | TRUE golden main image (base `0x80001000`): Ghidra pseudocode, raw disassembly, or an instruction match of the SDK object (`match_golden.py`, relocated fields masked) |
| [EMU] | the vendor object run under Unicorn (`emu_lib.py`, `emu_effects.py`) |
| [GUESS] | inference not shown by any of the above |

**Three facts about the material that shape everything below**

1. The effect libraries (`libtwotone.a`, `liblrbalance.a`, `libeq6.a`, `libdrc.a`, `libdrc24.a`,
   `libspectrum.a`) and `aplugin/libauddsp.a` carry **full DWARF**. Their names are not obfuscated, and
   all were built with GCC 7.4 `-mips2 -msoft-float -Os`. `libauddrv.a` (the driver that calls them)
   and `lib3a.a` have no DWARF and use obfuscated names. The driver's behaviour therefore comes from the
   golden pseudocode of `i2so_platform_*`, whose names are still in the golden's log strings.
2. `libauddrv.a` references every effect as a **weak** symbol: `audio_*_init` are weak defaults, and
   `audio_*_handle`/`_deinit` and `dsp_eq_*`/`dsp_pbe_*` are weak undefined. An effect exists in a
   firmware only if its library was linked in. The golden links twotone, lrbalance, libdrc and
   libauddsp. It does **not** link eq6, drc24 or spectrum: its eq6 calls are `jal 0x80000000`
   (`0c000000`, a weak symbol resolved to 0) [GOLDEN `0x802f6520`, `0x802f6530`].
3. **All effects are software, running on the main CPU** inside `i2so_platform_transfer`. The SoC
   audio block contributes an 8-bit volume with a hardware ramp, and nothing else in this area (§4).

## 0. Result in one screen

| Effect | Implementation | Parameters | In golden? | Linux plan, effort |
| --- | --- | --- | --- | --- |
| Sound Mode (Standard/Music/Movie/Sports/User) + Treble + Bass | `libtwotone.a`: RBJ low shelf 300 Hz and high shelf 5 kHz, Q = 0.7071, Q24 DF-I biquads | index −10..10 = 1.2 dB/step (±12 dB). The driver forces presets: Music bass 5/treble 5, **Movie bass 8/treble 5**, Sports −3/−3, Standard 0/0, User = app values | **yes**, UI strings + `0x803b7a00` | in-driver biquads with headroom; S |
| Balance | `liblrbalance.a`: Q15 gain on the opposite channel | index −24..24, 0.5016 dB/step, max −12.04 dB | **yes** `0x803b7fd8` | trivial; on a mono speaker mostly meaningless; S |
| DRC / limiter, **always on** | `libdrc.a` (C++ `audio_drc2`): soft-knee look-ahead peak limiter with makeup gain | knee 20 dB, attack 10 ms, release 100 ms; golden sets **makeup +6 dB, ceiling 0 dBFS** at app start | **yes**, initialised on every I2SO open | replace the current soft limiter with a look-ahead limiter; M |
| 10-band EQ (`SND_IOCTL_SET_EQ_BAND`) | `libauddsp.a` (HiChip code inside a Rockbox tree): float RBJ design → Q24 biquads, 32-sample crossfade | 32 Hz..16 kHz, Q = q/10, gain = g/10 dB | linked, **no UI** (CLI only) | optional; M |
| PBE "perceptual bass enhancement" | `libauddsp.a` = Rockbox `pbe.c` | strength 0..100, precut −45..0 (default −25) | linked, **no UI** (CLI only) | low value on this speaker; S–M |
| 6-band presets EQ6 | `libeq6.a`: 6 Q24 biquads per preset | Normal/Classic/Jazz/Rock/Pop | **not linked** (weak stubs) | skip |
| drc24, spectrum, 3A (AEC/AGC/NS) | `libdrc24.a`, `libspectrum.a`, `lib3a.a` | – | **not linked** | skip (3A is for the microphone) |
| Hardware volume | SND0 `+0x091` step, `+0x092` target, `+0x093` current | 0..100 → linear table `round(v·255/100)` | used **only for mute** | already in snd-vf320 |
| System volume | companion opcode **0x14** (0..100), polled every 200 ms | default 50 | **yes**: volume lives in the companion, not the SoC | hybrid 0x14 + SoC; M |

**The five most important findings**

1. **The golden runs a limiter with +6 dB makeup gain on everything it plays** [GOLDEN `0x802f6f78`,
   `0x8001e858`, `0x8004893c`]. `audio_drc_init` is called on every I2SO PCM open. It has no on/off
   flag, and the app sets gain = 12 × 0.5 dB and ceiling = 0 × 0.5 dB from two system parameters. The
   library's own default makeup gain is +12 dB. A hidden page ("VERSION INFO:
   WS_HCD3XXX_PROJECTOR_%s", fields `peak_dBFS:`/`gain_dBFS:`) edits both values.
2. **Volume is applied in the companion, not the SoC.** The golden sends the system volume (0..100)
   as opcode 0x14 from a 200 ms polling thread [GOLDEN `0x8005ccb8`→`0x8005cc74`→`0x800eb738`]. The SoC
   I2SO volume register is changed only to mute (save, set 0, restore) [GOLDEN `0x80047550`].
3. **The driver overrides the app's sound-mode values.** In `i2so_platform_ioctl` Movie is bass +8
   (+9.6 dB @300 Hz) and treble +5 (+6 dB @5 kHz), while the app table says treble 6/bass 5. Music is
   +5/+5 and Sports −3/−3 [GOLDEN `0x802f6958`].
4. **The vendor biquads are numerically poor.** Direct form I with Q24 coefficients and a truncating
   `>>24` holds its state at 16-bit sample scale, with no headroom and with hard saturation. In
   emulation, Music/Movie/Sports add a **DC offset of −270…−580 LSB (−35…−42 dBFS)** and error at
   −62…−77 dBFS. A Movie bass boost hard-clips a −0.2 dBFS 100 Hz sine on 78 % of samples, *before*
   the limiter can act [EMU]. The EQ6 16-bit path also skips its first section (§3.3) [DISASM][EMU].
5. **The EQ and PBE are GPL Rockbox code.** `libauddsp.a`'s compile units are
   `rockbox/lib/rbcodec/dsp/{dsp_filter,eq,pbe}.c` and `rockbox/lib/fixedpoint/fixedpoint.c` [DWARF].
   Rockbox's fixed-point DSP was written for FPU-less CPUs, and its GPL licence fits a GPL kernel or
   userspace, so LuxMIPS can reuse it legally instead of reverse engineering it. The golden never
   exposes either effect.

## 1. Signal chain in the golden firmware

```
decoder / cast / HDMI → audsink (format copy, downmix, Hermite/WebRTC resample)
  → i2so_platform_transfer [GOLDEN 0x802f61ec], in order, on the stream's PCM (16 or 24 bit):
      dsp_eq_process      0x8030482c   Rockbox-tree EQ, passes through unless enabled (golden: never)
      dsp_pbe_process     0x80304ff4   Rockbox PBE, passes through unless strength > 0 (golden: never)
      audio_twotone_handle 0x803b7a00  if handle && onoff              ← Sound Mode / Treble / Bass
      audio_eq6_handle     → 0x80000000 weak stub, handle is always NULL (not linked)
      audio_lrbalance_handle 0x803b7fd8 if handle && onoff             ← Balance
      audio_drc_handle     0x803b5cb8  if handle (always set)          ← limiter, +6 dB makeup
  → I2SO DMA ring → hardware volume (SND0+0x092 target, ramp) → I2SO → SPO (L05 fn 3, "spdif-out")
  → JieLi companion FIBER input → companion volume (0x14) → companion DAC → XA9106B amp
       amp mute = companion C7, amp enable = SoC T05 (GPIO 0x65)
```

`i2so_platform_hw_params` [GOLDEN `0x802f6f78`] initialises, on every open that is not a bypass:
`audio_drc_init(rate, ch, 16|24)` → `dev+0xe0`, `dsp_eq_init`, `dsp_pbe_init`,
`audio_twotone_init(rate, ch, bits, 0, 0)` → `+0xe8`, `audio_lrbalance_init` → `+0xfc`, and the
eq6 weak stub → `+0x10c`. The bass/treble/on-off and balance values are copied from **globals**
(`0x81e5cfb4..0x81e5cfc4`) that the ioctls set, so a setting survives a stream close and reopen.
Twotone and eq6 initialise only at 44.1 or 48 kHz; at other rates their handle is NULL and the effect
is silently bypassed [DISASM `audio_twotone_init`; EMU: 32 kHz → NULL].

Ioctl dispatch in `i2so_platform_ioctl` [GOLDEN `0x802f6958`]. Codes are from `hcuapi/snd.h` [SRC]:

| ioctl | code | what the golden driver does |
| --- | --- | --- |
| `SET_VOLUME` / `GET_VOLUME` | `0x8001080b` / `0x4001080c` | §4 |
| `SET_TWOTONE` | `0x80100813` | clamp bass/treble to ±10; mode 0 → 0/0, 1 → 5/5, 2 → **8/5**, 3 → −3/−3, else (4 = User) the passed values; store onoff |
| `SET_LR_BALANCE` | `0x80080814` | clamp ±24, store index and onoff |
| `SET_EQ6` | `0x80080815` | store mode (≤5) and onoff only; there is no library behind it |
| `SET_EQ_ONOFF` / `SET_EQ_BAND` | `0x20000818` / `0x80100819` | `dsp_eq_enable` / `dsp_set_eq_coefs(band, cutoff, q, gain)` |
| `SET_PBE` / `SET_PBE_PRECUT` | `0x2000081a` / `0x2000081b` | clamp 0..100 → `dsp_pbe_enable`; clamp −45..0 → `dsp_pbe_precut` |
| `SET_AUTO_MUTE_ONOFF` | `0x2000081c` | `dev+0x124`, drives the (absent) mute GPIO |
| `SET/GET_DRC_PARAM` | `0x8008081f` / `0x4008081f` | `audio_drc_set_param(gain, peak)` / `get_param` (floats) |
| undocumented `_IOW/_IOR(SND, 35, 101 bytes)` | `0x80650823` / `0x40650823` | write/read the 101-entry volume table at `0x81da0b24` |

Golden callers: the app's `set_twotone` is at `0x8004cf5c` (called from UI handlers `0x8004d058`,
`0x8004d1f0`), `set_balance` at `0x8004d374` (from `0x8004d414`), and DRC parameters at `0x8001bc20` (from
app init `0x8001e858` and the hidden page `0x8001bd38`). The EQ/PBE/EQ6/twotone ioctls also appear in
the `sound_test` CLI (`0x803ce468`–`0x803cee34`, strings "pbe <0-100>", "audio eq6 mode %d").

## 2. User-visible settings

Golden UI strings [GOLDEN strings 17–20, 76/77, 126, 129, 132]: **Sound Mode** (Standard, Music, Movie,
Sports, User), **Treble**, **Bass**, **Balance**, Volume, Mute. There are **no** EQ, Rock/Pop/Jazz,
"Sound output (Speaker/SPDIF)" or "Digital output RAW/PCM" strings. Those exist only in the PRISTINE
app (`setup/setting/sound.c`), so the golden UI does not have them.

| Setting | PRISTINE app [SRC] | Golden driver result [GOLDEN `0x802f6958`] | dB (twotone) |
| --- | --- | --- | --- |
| Standard | treble 0, bass 0 | 0 / 0 (sections bypassed) | flat |
| Music | treble 5, bass 5 | bass 5, treble 5 | +6.0 @300 Hz shelf, +6.0 @5 kHz shelf |
| Movie | treble 6, bass 5 | **bass 8, treble 5** | +9.6 / +6.0 |
| Sports | −3, −3 | −3, −3 | −3.6 / −3.6 |
| User | stored P_BASS/P_TREBLE, −10..10 | as passed, clamped ±10 | ±12 max |
| Balance | P_BALANCE → `SET_LR_BALANCE` | clamp ±24 | ≤ −12.04 on one side |

Factory defaults in the PRISTINE app: Standard, treble 0, bass 0, balance 0, EQ off, EQ mode Normal,
volume 50 [SRC `public/factory_setting.c`]. The golden factory init writes volume (param `0x1f` →
`0x81e23ef2`) = 50, and its two DRC parameters `0x81e24018` = 0 and `0x81e24019` = 12 [GOLDEN
`0x8004893c`]. A PRISTINE quirk: `sound_mode_map_get` returns {treble, bass} for the presets but
{P_BASS, P_TREBLE} for User. The swap is harmless because User uses `sound_mode_pre_text` instead [SRC].
The golden UI's own Treble/Bass/Balance step and range are **not determined**; the driver clamps them
as above.

## 3. The algorithms

### 3.1 Treble/Bass: `libtwotone.a` (`twotone/audio_twotone.c`, golden `0x803b73f0`–`0x803b7b70`)

| Item | Finding | Ev |
| --- | --- | --- |
| Filters | per channel: bass = **RBJ low shelf, f0 = 300 Hz, Q = 0.7071 (S = 1)**; treble = **RBJ high shelf, f0 = 5 kHz, Q = 0.7071**. A fit of all 84 tables gives 0.000 dB rms error | [DWARF names `bass_48000_300_6p0dB`…][DISASM tables] fit: `analyze_twotone.py` |
| Steps | 21 precomputed tables per filter and rate, −12.0…+12.0 dB in 1.2 dB steps; `lut[index+10]`; index 0 → coefficient pointer NULL = section bypassed | [DISASM `set_bass`/`set_treble`] |
| Rates | 44100 and 48000 only; anything else → `init` returns NULL (bypass) | [DISASM][EMU] |
| Format | `struct biquad_t {b0,b1,b2,a1,a2}` int32 **Q24**; DF-I; 64-bit accumulate (`mult`/`mfhi` + `sltu` carries); result `>>24` **without rounding** (the SDK header's inline version rounds, the library does not); state x1/x2/y1/y2 int32 at sample scale | [DWARF `iir_ctx_t`][DISASM `iir_filter`] |
| Output | saturate to int16 or to 24 bit (`0xff800000..0x7fffff`); no pre-attenuation | [DISASM `filter_no_drc`] |
| Measured | Music +5/+5 at 48 kHz: 50 Hz +6.4, 300 Hz +3.0, 1 kHz +0.2, 5 kHz +3.1, 16 kHz +6.1 dB; Movie: 50 Hz +9.9 dB | [EMU `emu_twotone.txt`] |
| Defects | DC offset −477 (Music), −580 (Movie), −273 (Sports) LSB; error 4.8–26 LSB rms against an ideal float filter. Movie with a 100 Hz sine at −0.2 dBFS: 3742 of 4800 samples hard-clipped | [EMU `emu_twotone_noise.txt`] |
| Cost | 270 instructions per stereo frame with both sections on, 52 in bypass → ≈13 M instr/s at 48 kHz (≈1 % of 1188 MHz if IPC ≈ 1 [GUESS]) | [EMU] |
| Switching | `set_bass`/`set_treble` swap the coefficient pointer without resetting state, so a click on change is possible | [DISASM][GUESS for the audible effect] |

Coefficient values: `out/twotone_coefs.csv`. Example, 48 kHz bass +6.0 dB:
`b0 16940211, b1 −32762092, b2 15857633, a1 −32771030, a2 16011691` (÷2²⁴).

### 3.2 Balance: `liblrbalance.a` (`lrbalance/libaudiolrbalance.cpp`, golden `0x803b7b74`–`0x803b80e0`)

- `struct audio_lr_balance_t {linscale_q_t left_gain, right_gain}`, Q15 (0x8000 = 1.0) [DWARF].
- `set_balance(i)`: i < 0 → left 1.0, right = scale(−i); i > 0 → right 1.0, left = scale(i); range
  ±24 [DISASM]. `calc_scale_from_index(n)`: log value = −4109·n/20 in Q13, ×log2(10) (27213/8192), then
  2^x by a Padé(1,1) rational approximation, (23873 + x)/(23873 − x) [DISASM].
- Measured: 0.4963 dB per step; index ±24 → −12.04 dB; Q15 values 30950 (1), 26047 (4), 16388 (12),
  8196 (24). The 16-bit cost is 13 instructions per frame, and index 0 is a pass-through [EMU `emu_lrbal.txt`].
- The speaker is mono (XA9106B). Whether the companion sums L+R or uses one channel is **not
  determined**, so on this product Balance only lowers loudness or does nothing useful [GUESS].

### 3.3 Six-band presets: `libeq6.a` (`eq6/libaudioeq6.c`), **not in golden**

`eq_filters[10] = {mode, fs, biquad_t coef[6]}`, 5 modes × {44.1, 48} kHz [DWARF][DISASM]. Each
preset = low shelf 125 Hz (S = 0.8), peaks at 250/500/1000/2000 Hz (Q = 1.4), high shelf 4 kHz
(S = 0.8). Gains in dB (fit error 0.000 dB, `out/eq6_analysis.txt`):

| Mode | 125 LS | 250 | 500 | 1k | 2k | 4k HS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| NORMAL | −12 | −12 | +9 | −12 | −12 | −12 |
| CLASSIC | +3 | +2 | −3 | −3 | 0 | +3 |
| JAZZ | +1.5 | +3 | −1.5 | −1.5 | 0 | +3 |
| ROCK | +4.5 | +1.5 | −1 | −1.5 | 0 | +4.5 |
| POP | −2 | +1.5 | +4.5 | +4.5 | +1.5 | −2 |

"NORMAL" is a −12 dB curve with a +9 dB bump at 500 Hz and looks like a test table [GUESS]. Mode OFF
is `memcpy`. **The 16-bit path runs sections 1..5 only**: its loop starts at `iir_ctx[1]` (`+36`), while
the 24-bit loop starts at `+16` [DISASM]. Emulation confirms it: against a "sections 1..5" float model
the residual is 2.7 LSB at 1 kHz and 44 LSB for noise, against "0..5" it is 99/123 LSB
[EMU `emu_eq6_check.txt`, `emu_eq6.txt`]. Cost 652 (16-bit) and 770 (24-bit) instructions per frame.
Not linked in golden (§0 fact 2), so it is irrelevant for parity.

### 3.4 10-band EQ: `libauddsp.a` `eq.c` (golden `0x80303d40`–`0x80304c80`)

- 10 `eq_filter {biquad_t, iir_ctx_t[2]}` entries plus a state machine IDLE/ACTIVATING/HOT/DEACTIVATING
  with a 32-sample raised-cosine crossfade (`win33`) when it is switched on or off [DWARF].
- `dsp_set_eq_coefs(band, cutoff, q, gain)`: band 0 → low shelf, band 9 → high shelf, others peaking;
  `Q`/`S` = q/10, gain = gain/10 dB; gain 0 disables the band (mask bit). Design is the RBJ cookbook in
  soft-float (`design_peaking/low_shelf/high_shelf`), converted to Q24 by `iir_to_biquad` [DWARF][DISASM].
  The shelves get S = q/10 = 1.4 from the app, i.e. S > 1, which overshoots [GUESS].
- PRISTINE app: bands 32, 64, 128, 250, 500, 1k, 2k, 4k, 8k, 16k Hz, q = 14 (1.4), gain −120..120 in
  steps of 4 (±12 dB, 0.4 dB). Presets in 0.1 dB, bands 32 Hz…16 kHz [SRC `factory_setting.c`]:
  Normal {24,0,0,0,0,0,0,0,0,24}; Rock {40,36,32,24,8,−8,8,24,32,40}; Pop {−8,0,16,24,32,40,24,8,0,−16};
  Jazz {32,24,16,8,0,−16,0,16,32,40}; Classic {40,32,24,8,−16,8,24,32,32,40};
  Voice {0,−16,−12,−8,8,32,28,24,20,16}; User all 0.
- Golden: linked and initialised, but only the CLI enables it, and the UI has no strings for it.
  Cost **not measured**.

### 3.5 PBE: `libauddsp.a` `pbe.c` (golden `0x80304d94`–`0x80305720`)

Rockbox's Perceptual Bass Enhancement. Strength 0..100 (0 = off), precut default −25 (`.data
pbe_precut`; the Rockbox unit is 0.1 dB, so −2.5 dB [GUESS]) [DWARF][DISASM]. `pbe_update_filter`
immediates: band-split coefficients at 80/250/575 Hz with group-delay buffers `b0/b2/b3`; a bishelf
20 Hz/16 kHz; peaks at 64 Hz (q 28, +53), 2 kHz (q 28, +58), 7.5 kHz (q 43, −82) and 10 kHz (q 43, −29),
in Rockbox units of 0.1 [DISASM; meaning per Rockbox, GUESS]. Golden: linked, CLI only.

### 3.6 DRC / limiter: `libdrc.a` (`drc/audio_drc_wrap.c` + `drc/audio_drc2.cpp`, golden `0x803b5b40`–`0x803b73e0`), always active

| Item | Finding | Ev |
| --- | --- | --- |
| Config | `audio_drc2_cfg_t {peak_dBFS, transition_width_dBFS, gain_dBFS, attack_msec, release_msec, alpha_attack, alpha_release, flags}` | [DWARF] |
| Wrapper defaults | peak = `level_limit` (bss, 0.0), width **20.0 dB**, gain = `gain_dBFS` (**12.0**), attack **10 ms**, release **100 ms** | [DISASM `audio_drc_init`, `.data.gain_dBFS` = 12.0f, `.LC0` = 20.0f] |
| Golden setting | app init: `level_limit` = p10 × 0.5, gain = p11 × 0.5 (`FUN_80003560` = soft-float multiply) → **ceiling 0 dBFS, makeup +6 dB**. The hidden page steps the displayed values by 1.0 dB with bounds −12/+12, and the setter rejects a level limit > 0 ("bad level limit") | [GOLDEN `0x8001e858`, `0x8001bc20`, `0x8001bd38`, `0x8001c4a0`, `0x8004893c`] |
| Engine | `AudioDrc<T>` (T = int16 or int32): `peak_dB_div20`, `width_dB_div20` (log domain Q13), `post_gain` (Q15), `SoftKnee {thr, thr−w/2, thr+w/2, inv_2width}`, `alpha_A/alpha_R`, `StereoDelay` (look-ahead ring with a max-tree = sliding-window peak of both channels), `last_gain[2]`; `do_drc` inlines `q_log10`, `soft_knee`, two `iir` smoothers and `q_pow10`, then `clip` | [DWARF] |
| Type | stereo-linked, soft-knee, look-ahead **peak limiter/compressor with makeup gain**; output latency = look-ahead length | [DWARF][GUESS for "linked"] |
| Static curve (1 kHz sine, output peak) | golden +6/0: input −60…−12 dBFS → output +6.0 dB (transparent gain); −9 → −3.0, −6 → 0.0, −3 → −0.8, −1 → 0.0 dBFS. Library default +12/0: everything at or above −12 dBFS in comes out at −0.2…−1.0 dBFS. Gain 0, limit −6: the 20 dB knee starts acting near −12 dBFS in (−9 → −10.2, −3 → −6.8 dBFS) | [EMU `out/emu_drc.log`] |
| Timing (−40 → −3 → −40 dBFS steps, golden setting) | gain falls from +6.0 to +2.4 dB about 100 samples (≈2 ms) **before** the loud part arrives, holds +2.2 dB through it, peak −0.76 dBFS, no overshoot. That is look-ahead (output delayed by ≈2 ms [GUESS]; the cross-correlation test was ambiguous with a periodic signal). After the loud part the gain recovered to only +4.8 dB within ≈50 ms and **stayed at +4.8 dB** for the remaining 330 ms instead of returning to +6.0 dB (a fixed-point stall in the release smoother? [GUESS]) | [EMU] |
| Cost | 628 instructions per stereo S16 frame ≈ 30 M instr/s at 48 kHz (≈2.5 % at 1188 MHz if IPC ≈ 1 [GUESS]) | [EMU] |
| `libdrc24.a` | C 24-bit variant (`drc24/audio_drc.c`), not linked in golden | [GOLDEN match 2/13 generic] |

### 3.7 Libraries present but unused, and helpers

- `libspectrum.a`: Q14 FFT spectrum (`snd_spectrum_run/stop`) for visualisers; 0/6 symbols in golden.
- `lib3a.a`: `hcaec_*`, `hcagc_*`, `hcns_*` (WebRTC-style echo cancellation, AGC and noise
  suppression for a microphone path; headers `hcaec.h`/`hcagc.h`/`hcns.h`); no DWARF; not linked (only
  5 small generic helpers match).
- `libswxf.a` is not audio: it is the image scaler/rotator (`swxform.h`).
- `libauddrv.a` also holds templated downmixers (mono, 2.1, 5.0…7.1 → stereo), and `libauddsp.a`
  holds the Hermite and WebRTC resamplers. These do format conversion, not effects.

## 4. SoC audio hardware features

| Feature | Finding | Ev |
| --- | --- | --- |
| Volume | `i2so_platform_set_volume`: clamp 0..100, store `dev+0xcc`, write `SND0+0x092` (target) = `table[v]` from `0x81da0b24`; v = 0 also writes `+0x091` = 1 | [GOLDEN `0x802f520c`] |
| Volume table | linear: `round(v·255/100)` (0, 3, 5, 8 … 128 @50 … 255); can be replaced through ioctl 35 | [GOLDEN `0x81da0b24`, `0x802f6958`] |
| Ramp | `+0x091` = step, `+0x092` = target, `+0x093` = current (read). `audio_mute` sets a step derived from the buffered bytes, target 0, and polls `+0x093` up to 10 × 2 ms | [GOLDEN `0x802f5bd4`]; register names [GUESS] |
| Gain law (code → dB) | **not determined**. Quiet3: target 255 with PCM peak 128 sounded "very quiet", 191 inaudible | [analysis/golden_reverse/audio/QUIET3_CALIBRATION_20261116.md] |
| Init volume | `sysdata.volume` if readable, else DTS `volume` (golden `0xff`); clamped to 100. DTS `fade-step` is absent → `fade_en = 0` | [SRC `i2so_platform_reg.c`][GOLDEN DTS] |
| Mute GPIO | `mute-polar`/GPIO via `dev+0xbc`; golden DTS i2so has none → no-op | [GOLDEN `0x802f5a60`, DTS] |
| EQ/DRC/tone/dither in hardware | none: every effect ioctl ends in a CPU library; no dither found | [GOLDEN `0x802f6958`] |
| SPDIF out | SPO fed from the I2SO DMA (`SND_SPO_SOURCE_I2SODMA`), pin L05 fn 3. `SPDIF_BYPASS_RAW/PCM` (SPO DMA) bypass the I2SO effects by design; the golden has no SPDIF UI | [SRC `snd.h`][GOLDEN DTS] |
| I2SI in | `i2si` node disabled in golden (`volume = 0xff`) | [GOLDEN DTS] |

## 5. Volume

- **Golden:** one system volume (param `0x1f`), 0..100, default 50 [GOLDEN `0x80049974`, `0x8004893c`].
  Key handler `0x8005d0e8` adds the step and clamps 0..100. `0x8005cb70`: volume 0 → 0x14 = 0 at once;
  otherwise it starts once a thread (`0x8005ccb8`) that every 200 ms sends any changed value through
  `0x8005cc74` → `0x800eb738` (opcode enum `0xb` = wire 0x14, waits ≤12 × 20 ms for the ACK). The SoC
  I2SO volume is **not** part of the curve. The companion's 0x14 → dB law is **not determined**.
- **Mute** (`0x8001cbb4`): toggle. Mute: save SoC volume and set it to 0, C7 = 1, wait 500 ms,
  T05 low (unless param `0x42`), stored volume param → 0. Unmute: restore SoC volume, C7 = 1,
  500 ms, T05 high, 1000 ms, C7 = 0, restore the param [GOLDEN `0x8001cbb4`, `0x80047550`].
- **PRISTINE app** (not the golden): 33 bar steps × 3 → 0..99 to `SND_IOCTL_SET_VOLUME` (SoC), and on the
  C2 board to the companion as `60 + vol·3/10` when no headset is connected [SRC `volume/volume.c`].
- Volume during cast: DLNA/AirPlay events (`HCCAST_MEDIA_EVENT_SET_VOLUME`, `[dlna]volume_level`)
  exist; their mapping is **not determined**. Per-source volume memory: none found (a single param).

## 6. Bluetooth from the audio side (with `AC6955F.md` §2/§10/§12)

| Mode | Route | Opcodes | Ev |
| --- | --- | --- | --- |
| Receive ("Bluetooth Receive Mode", "Blue tooth Reception") = A2DP sink | phone → companion → its own DAC → amp. The SoC stream is not mixed in: FIBER and sink are exclusive companion sources (a `vf-play` C8 = 1 kicked the chip out of sink mode) | 0x40 power on to RX (it unmutes the amp itself; C7 = 1 after it silences the prompts), 0x44/0x45 state, 0x4a play/prev/next | [AC6955F.md §10, §12][SRC `bt.c` `BLUETOOTH_SET_BT_POWER_ON_TO_RX`, backlight off in speaker mode] |
| Transmit ("BT Send", "Bluetooth transmit mode") = A2DP source | SoC → SPDIF → companion → BT speaker or headphones; on connect the app mutes the local amp (`CMD_VALUE_MUTE`, 0x4a = 6) and sets the video delay; on disconnect it unmutes (0x4a = 7) | 0x02 ×3, 0x06/0x07 inquiry, 0x08 connect, 0x09, 0x14 volume (also sent while connected) | [SRC `bt.c`][AC6955F.md §2]; "audio = FIBER input" [GUESS] |
| A/V delay | `optset.video_delay` default **500 ms**, golden param `0x48` = `0x81e2402a` = 500, used for BT-TX latency (`video_delay_ms_set/zero`) | – | [SRC][GOLDEN `0x8004893c`] |

## 7. LuxMIPS plan

Today: `snd-vf320` scales every sample (quadratic volume × `peak`, soft limiter knee 0.75 FS), and
`luxvol` holds 31 levels from −66 to +12 dB. Recommendation: **one fixed-point effect stage inside
snd-vf320's copy path** (every client gets it, no alsa-lib plugin chain, no extra latency), driven by
ALSA kcontrols that `luxvol`/the settings UI write. A userspace mixer daemon is only worth it once a
second simultaneous stream is needed.

| Effect | How to reproduce / beat it | Effort | Risk |
| --- | --- | --- | --- |
| Sound Mode, Treble, Bass | same RBJ shelves (300 Hz/5 kHz, Q 0.7071, 1.2 dB/step, vendor presets incl. Movie 8/5), coefficients computed at runtime for any rate (no 44.1/48-only tables); Q30 coefficients, DF-I with 64-bit accumulator and **rounding or error feedback** (no DC offset), and a **pre-gain of −max(boost)** that the volume stage compensates, so no hard clipping | S | low |
| Balance | Q15 per-channel gain, or drop it (mono speaker) | S | none |
| DRC / limiter | replace the knee clipper with a look-ahead (1–2 ms) stereo-linked peak limiter: ceiling −0.5 dBFS, attack ≤1 ms, release 100 ms; makeup = vendor +6 dB as the default "loud" setting | M | low; adds 1–2 ms latency |
| Night mode | the same DRC with threshold −24 dBFS, ratio 3:1, slower release | S on top of DRC | low |
| Loudness compensation | volume-dependent bass low-shelf (~100 Hz) + small treble shelf, e.g. 0 dB at level ≥ 20 rising to +9/+3 dB at the lowest levels, inside the same biquads | S | low |
| Speaker EQ / protection | high-pass ~120–180 Hz (12 dB/oct) before any bass boost, so boost goes into usable range; needs a measured speaker response (**not determined**) | M (measurement) | medium (excursion at +12 dB levels) |
| 10-band EQ / PBE | reuse GPL Rockbox `eq.c`/`pbe.c` directly if wanted; not in golden UI | M | low |
| Volume | keep the SoC-side curve (`luxvol`), but consider the vendor split: 16-bit SPDIF at −66 dB leaves ≈5 bits; use companion 0x14 for coarse steps (with `vf-companiond` as the one owner) once its curve is measured | M | medium (companion epoch/ownership) |
| BT sink / transmit | Linux only orchestrates the companion (0x40/0x02, C7/C8 ownership); for transmit, add the 500 ms A/V delay in luxplay | M | medium |

CPU and instructions. A biquad section per channel costs about 5 MAC + 1 extract. In the kernel use
plain MIPS32 `madd`/`msub` on HI/LO (ac0), because the kernel must not touch DSP accumulators 1–3
without saving user state. In userspace, DSP ASE rev2 adds `extr_r.w` (rounding extract), the ac1–ac3
accumulators and `dpaq_s.w.ph`. Estimate ≈15–25 instructions per section per channel, against the
vendor's ≈60. A chain of 2 shelves + HPF + loudness (4 sections) + limiter is ≈300–400 instructions per
stereo frame, i.e. ≈15–20 M instr/s or ≈1.5 % CPU at 1188 MHz [GUESS, from the vendor EMU counts above].

## 8. Not determined

| Item | Status |
| --- | --- |
| DRC look-ahead length in samples; whether the release stall (+4.8 instead of +6.0 dB) is real | measured with a periodic signal only; repeat `emu_effects.py drc` with noise/impulse input |
| Hardware volume register gain law (dB per code) | only "255 very quiet" known |
| Companion 0x14 volume curve, and whether it acts before or after the FIBER input | needs a measurement |
| Golden UI step and range for Treble/Bass/Balance; whether the sound mode is re-applied at boot | UI handlers not traced |
| Whether the companion sums L/R for the mono amp (does Balance matter?) | unknown |
| `dsp_eq`/PBE cost and exact PBE gain units | not measured; units from Rockbox |
| Volume during cast (DLNA/AirPlay mapping) | strings only |
| Whether the SoC stops its I2SO stream in BT sink mode | not traced |

## 9. Files (`scratchpad/parity-20261117/audio/`)

| File | Content |
| --- | --- |
| `libs/<lib>/` | extracted objects of the SDK libraries (twotone, lrbalance, eq6, drc, drc24, spectrum, 3a, auddrv, auddsp) |
| `dwarf_dump.py`, `out/dwarf_*.txt` | DWARF dump: compile units and flags, structs, function signatures, globals |
| `out/*.s.dis`, `out/*.dis` | disassembly with source lines and relocations |
| `elfsym.py`, `biquad.py` | symbol/relocation reader; Q24 decode, frequency response, RBJ fits |
| `analyze_twotone.py`, `out/twotone_analysis.txt`, `out/twotone_coefs.csv` | all 84 bass/treble tables, LUTs, fits |
| `analyze_eq6.py`, `out/eq6_analysis.txt`, `out/eq6_coefs.csv` | EQ6 preset tables, fits |
| `match_golden.py`, `out/golden_match.tsv` | instruction match of every library symbol against the golden image |
| `emu_lib.py` | Unicorn loader for ET_REL objects (REL relocation, soft-float/libc stubs, instruction counter) |
| `emu_effects.py`, `out/emu_twotone.txt`, `out/emu_eq6.txt`, `out/emu_lrbal.txt`, `out/emu_drc.log` | responses, gains, DRC curve and timing, costs |
| `emu_twotone_noise.py`, `out/emu_twotone_noise.txt` | DC offset and error of the twotone biquads |
| `emu_eq6_check.py`, `out/emu_eq6_check.txt` | proof of the EQ6 16-bit section-0 skip |


## 10. LuxMIPS PCM implementation (2026-11-18)

The VF320 ALSA playback driver processes 48 kHz stereo with independent 300 Hz
and 5 kHz shelves. A single write of two integers to
`/sys/module/snd_vf320/parameters/tone` selects bass and treble from −10 to +10.
Each step changes the shelf by 1.2 dB relative to the midband. A positive gain
reserves input headroom equal to the largest boost. Volume, mute and the existing
peak limiter still apply after filtering. Standard (0, 0) bypasses both shelves.
Filter changes crossfade over 256 stereo frames (5.3 ms).

LuxMenu exposes Standard, Music (+5, +5), Movie (+8, +5), Sports (−3, −3) and
User in Settings → Sound and in the Settings drawer. Adjusting a band starts
from the audible preset and switches to User. Selecting another preset retains
the saved User pair. OK restores Standard on the mode row or centers the selected
band. The menu stores the mode and both User levels in
`/var/lib/luxmips/sound-profile` and restores them when it starts.
Any source submitted to the VF320 ALSA PCM receives the same processing.

Run `make -C clean_dev/linux_modern/audio-port check` for independent PCM response,
neutral bypass, headroom, transitions and stereo tests. Run
`make -C luxmips/src/luxmenu check-sound` for preset selection, limits, persistence
and rollback after a failed save.
