# luxpower — sleep, wake, power off, and panel keys (VF320 / HiChip D3100)

`luxpower` is a small static C utility (MIPS 74Kc, integer-only, zero FPU) implementing:

- **`luxpower sleep [--panel]`** — display-off standby in the vendor's order (`docs/linux/reverse/STANDBY_POWER.md` §1.1, §8.1):
  1. PWM0 duty → 0 (`0x1881841c`, period kept);
  2. JieLi companion `C6 = 0` (LED driver enable PC7);
  3. GPIO backlight `L01 = 0`;
  4. optionally (`--panel` / `off`) panel supply `T04 = 1`;
  5. Display Engine HD graphics layer (`0x18808300`) and video plane (`0x18808190`) off;
  6. JieLi companion `C7 = 1` (amplifier mute), wait 200 ms, amplifier enable `T05 = 0`.
  Saves changed state to `/run/luxpower.state`. Leaves Wi-Fi up so the phone remote can wake the projector.
- **`luxpower wake`** — reverses `sleep` cleanly, restoring `T05`, `T04`, `L01`, display layers, PWM0, unmuting `C7 = 0` after 200 ms only if audio is open, and turning light on (`C6 = 1`) last.
- **`luxpower off`** — `sleep --panel` (drops panel supply `T04 = 1`).
- **`luxpower poweroff`** — `off`, then `sync` and `/sbin/poweroff`.
- **`luxpower status`** — decodes the relevant hardware registers without writing.
- **`luxpower panel [--watch]`** — polls the projector's own top-panel SAR ADC key ladder (`0x188184d0`, `docs/linux/reverse/ADC_KEYS.md`) at ~30 Hz with debounce and injects standard evdev events via `uinput` as `"LuxMIPS panel keys"`.

Every register write verifies the HiChip D3100 device tree compatible and checks existing pinmux/direction before doing read-modify-write.

## Build & Test

```sh
/usr/bin/make              # luxpower (static mipsel) + luxpower-host (ASan/UBSan)
/usr/bin/make test         # test/test_luxpower.py (31 checks on host register/ADC model)
/usr/bin/make fpu-check    # verifies zero FPU instructions in MIPS object
```

## Startup on Device

Started at boot by `/etc/lux.d/53-panel-keys.sh` (`luxmips/distro/profile/etc/lux.d/53-panel-keys.sh`).
