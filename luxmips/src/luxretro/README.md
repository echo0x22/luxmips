# LuxRetro — Native Libretro Emulator for VF320 (`luxretro`)

`luxretro` is a lightweight, zero-FPU native libretro frontend for the VF320 projector (MIPS32r2 74Kc, soft-float). It runs official libretro cores directly on `/dev/fb0` (RGB565 with hardware DE scaling via `HCFBIOSET_SCALE` and row-flipped projection buffer) and streams low-latency stereo PCM audio through `/usr/local/bin/vf-play`.

## Installed Cores (`/usr/lib/luxretro/cores/`)

All cores are compiled with `mipsel-linux-muslsf-gcc -march=74kc -msoft-float -O2` (`0` FPU instructions) and use the isolated soft-float runtime in `/usr/lib/luxretro/`:

| System | Core file | Upstream core | Resolution | VF320 74Kc benchmark (`--bench 60`) | ROM directories (`/root/roms/<sys>` or `/mnt/stick/roms/<sys>`) | Extensions |
|---|---|---|---|---|---|---|
| **NES / Famicom** | `fceumm_libretro.so` | FCEUmm | 256×224 | **83.4 fps** | `nes` | `.nes`, `.fds`, `.unf` |
| **Super Nintendo** | `snes9x2005_libretro.so` | Snes9x 2005 | 256×224 | **132.9 fps** | `snes` | `.sfc`, `.smc` |
| **Game Boy Advance** | `gpsp_libretro.so` | gpSP | 240×160 | **133.1 fps** | `gba` | `.gba` |
| **Game Boy / Color** | `gambatte_libretro.so` | Gambatte | 160×144 | **213.3 fps** | `gb` | `.gb`, `.gbc` |
| **Sega Mega Drive / SMS / GG** | `picodrive_libretro.so` | PicoDrive 2.05 | 320×224 | **132.6 fps** | `md` | `.md`, `.bin`, `.gen`, `.smd`, `.sms`, `.gg` |

PlayStation 1 titles (`.cue`, `.pbp`, `.chd` in `psx`) continue to run through `/usr/local/bin/luxpsx` (`pcsx_rearmed` MIPS32 dynarec) and appear alongside all retro and native games in the unified LuxMenu **Games** launcher (`S_GAMES`).

### Building the cores

`./build-cores.sh` fetches the five cores at the commits the installed ones were built from
(`scratchpad/third_party/dl-libretro/`), builds them with the musl soft-float toolchain
(`make fetch` in `../luxcube` downloads it) and the recipes below, and writes
`build/cores/*.so` and `build/runtime/` (`ld-musl-mipsel-sf.so.1`, `libgcc_s.so.1`,
`libstdc++.so.6`, all for `/usr/lib/luxretro/`). `CFLAGS`/`LDFLAGS` are `-march=74kc -msoft-float`.

| Core | Commit | Recipe |
|---|---|---|
| FCEUmm | `77468e56` | `make -f Makefile.libretro platform=unix` |
| Snes9x 2005 | `a79dfe90` | `make platform=unix` |
| gpSP | `5819380c` | `make platform=unix HAVE_DYNAREC=0` (memmap.c's three-argument call fixed by the script) |
| Gambatte | `138bcbbf` | `make -f Makefile.libretro platform=unix` |
| PicoDrive | `1890c293` | `make -f Makefile.libretro platform=unix use_sh2drc=0` |

## Controls & In-Game Quick Menu

When launched from LuxMenu, MENU on the projector remote opens Quick Settings and INPUT opens Sources. BACK resumes the game. Choose Main under Sources to leave. Press PLAY in either drawer to send that drawer’s original MENU or INPUT button to the game. VOL and MUTE control the projector. The game's own bindings below also apply when run standalone.

The frontend opens its input devices at startup. LuxMenu shares the controller during managed play. A device plugged in
later is not picked up until the game is started again (no hotplug).

- **Game controller (USB):** which evdev code is which control comes from `../luxpadmap.h`:
  luxpad's map file when there is one, otherwise the layout of the driver, so a DualSense works on
  `hid-generic` and on `hid-playstation`. A controller's motion-sensor device is skipped.
  - **Cross:** B · **Circle:** A · **Square:** Y · **Triangle:** X
  - **L1 / R1:** L / R · **L2 / R2:** L2 / R2 · **Options:** Start · **Create:** Select
  - **D-pad, left stick:** Directions (the left stick is also the core's left analog stick)
  - **PS:** Quick Settings in LuxMenu, Retro Quick Menu when run standalone. In LuxMenu, open Sources and press PLAY to reach the Retro Quick Menu. The touchpad is unused.
- **Projector IR remote:**
  - **D-Pad:** Directions
  - **OK:** A button · **PLAY:** B button (since 2026-12-05; OK is the main button)
  - **BACK:** short press = Start (sent on release)
  - **MENU:** short press = Start when run alone; under LuxMenu MENU opens Quick Settings, and PLAY in that drawer sends Select; held 0.45 s = Quick Menu
  - **BACK:** held 0.7 s = Quick Menu; a short press does nothing in the game
  - **INPUT (Home):** Toggle the Quick Menu
  - **VOL− / VOL+ / MUTE:** no effect while a game runs (the remote is grabbed); sound can only be
    switched on or off in the Quick Menu
- **USB keyboard:** Arrows or W/A/S/D = Directions, Z = B, X = A, C = Y, V = X, Q / E = L / R,
  Enter = Start, Right Shift or Tab = Select, Esc or F1 = Quick Menu
- **In-Game Quick Menu** (Up/Down select, Left/Right change a value, OK / Cross / Start choose,
  BACK / PLAY / Circle resume):
  - Resume Game
  - Save State (Slots 0–3) & Load State (Slots 0–3)
  - Aspect Ratio (`Auto`, `4:3`, `16:9 Fill`)
  - Audio (`On`, `Muted`)
  - Restart Game
  - Save & Exit to LuxMenu (writes atomic `resume.state` + `save.srm` with `.tmp` + `fsync` + `.bak`)

## Video and Sound Path

- Each frame goes from the core straight into the framebuffer in one pass: rows bottom-up and centred, converted to RGB565 on the way, whole destination cache lines claimed with `pref 30` (the mapping is cached, so a plain store would read the line from DRAM first) and the source prefetched ahead. No copy of the frame is kept; the Quick Menu reads its background back from the framebuffer.
- An RGB565 core that asks for `RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER` (FCEUmm built with `WANT_32BPP=0`) draws straight into the framebuffer (bottom row, negative pitch); the present is then only the cache write-back. The installed FCEUmm is an XRGB8888 build and is converted (`LUXRETRO_DITHER=1`: ordered dither).
- `--headless` converts and shows nothing.
- Sound: the pipe to vf-play holds 8 frames (133 ms) instead of the default 16 (267 ms), which was the sound's lag behind the picture. `LUXRETRO_PIPE_FRAMES=N` sets another depth (0 = the default pipe).
- gpSP's options are registered (`SET_CORE_OPTIONS_INTL`), so it mixes at its default 32768 Hz instead of 65536.

## Persistence (`/var/lib/luxmips/saves/<sys>_<rom>/`)

- `save.srm` (`save.srm.bak`): Battery-backed Cartridge SRAM
- `resume.state` (`resume.state.bak`): Automatic resume state saved on exit and loaded automatically by default (or skipped with `--fresh`)
- `slot0.state` .. `slot3.state`: Manual save-state slots from the Quick Menu
