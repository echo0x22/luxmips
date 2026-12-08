# luxdoom — Doom on the VF320, natively (2026-11-16)

When launched from LuxMenu, MENU on the projector remote opens Quick Settings and INPUT opens Sources. BACK resumes the game. Choose Main under Sources to leave. Press PLAY in either drawer to send that drawer’s original MENU or INPUT button to the game. VOL and MUTE control the projector. The game's own bindings below also apply when run standalone.

doomgeneric (id Software's Doom engine, GPL, Chocolate-Doom based; source downloaded to
`scratchpad/third_party/dl-doomgeneric/`, commit e257a095) + `doomgeneric_vf320.c`:

- Video: a 432x200 8-bit frame (widescreen, see below) -> RGB565 lookup -> 432x200 framebuffer mode
  -> graphics-layer hardware scaler to 1280x720 (432x200 at Doom's 1.2 pixel aspect is 16:9). Rows
  are written bottom-up (upside-down panel). The screen console is put into KD_GRAPHICS while it runs.
- Input: every /dev/input/event* (the IR remote, USB keyboards) and, when started from an SSH
  terminal, that terminal (keys are auto-released, terminals send no key-up).
- Remote: D-pad walk/turn + menu cursor; OK fire + menu select; back = use + menu back; menu = Doom
  menu; input = automap; play = 'y'; volume -/+ strafe; mute = next weapon; always run.
- Saves: `./.savegame/doom2.wad/doomsavN.dsg` relative to `/root/.local/share/luxdoom`.
- Installed as an app: `/usr/local/bin/luxdoom` (engine), `/usr/local/bin/doom2` (launcher),
  `/usr/share/games/doom/DOOM2.WAD` (14 MB, not in the repo), `/usr/share/luxmips/apps/doom2.app`.
- System panel (every LuxMIPS game): hold MENU ~0.7 s, or MENU then INPUT quickly, or PS on a
  controller: game pauses (picture frozen, no sound), VOLUME (system level, 0..30), RESUME, EXIT GAME.
  The earlier "hold BACK to exit" rule was dropped once the panel had EXIT.
  The remote legend is an overlay over the darkened picture edges, in Doom's own HUD font.
- Game controller (USB, e.g. DualSense on the USB-C port): left stick walk/strafe,
  right stick turns proportionally (posted as mouse movement), R2/L2 fire, cross use + menu select,
  circle automap + menu back, square use, triangle/R1 next weapon, L1 previous, options = menu,
  create = automap, PS/touchpad = system panel, D-pad = arrows. Button and axis codes come from
  `../luxpadmap.h`: luxpad's map file when there is one, else the layout of the driver
  (hid-generic or hid-playstation). On hid-playstation the touchpad click arrives from a separate
  device that luxdoom does not use, so there only PS opens the panel.

- Sound: `i_sound_vf320.c`, a 16-channel mixer (48 kHz stereo) piping into `vf-play -`; loudness
  follows the system volume (luxvol, also in the system panel); `LUXDOOM_VOLUME=0..100` forces the
  ALSA control instead. Pipe shrunk to 4 KiB for low latency. Measured while
  the demo plays: luxdoom ~17 % CPU, vf-play ~8 %. No music yet (MUS needs an OPL synthesiser).
  `stub/SDL_mixer.h` only satisfies an include in doomgeneric's i_sound.c.

Build: `cd luxmips/src/luxdoom && /usr/bin/make` (static MIPS binary, ~1.5 MB). Run on the projector:
`doom2`.

GZDoom is not an option on this hardware: it presents even its software renderer through
OpenGL/Vulkan (no 3D GPU here) and needs far more than the ~60 MiB of RAM.

## Widescreen (2026-11-16: smaller borders)

The build copies doomgeneric to `build/src` and applies `patches/0001-widescreen.patch`, a port of
Crispy Doom's widescreen idea: `SCREENWIDTH` 432 (432 × 200 with Doom's 1.2 pixel aspect is 16:9
within 1.3 %), the 3D view widens with the vertical scale and projection of the 320-wide view
(`centerxfrac_nonwide`, `yslope`, light tables, weapon sprite scale), so the same pixels show the
same scene and the sides show more. All 320-wide graphics (menus, HUD text, status bar numbers,
intermission, finale) are drawn `WIDESCREENDELTA` = 56 in; full-screen pictures get black pillars;
the status bar's sides are filled with the view-border flat (GRNROCK / FLOOR7_2). The remote legend
is no longer in black bars: it is an overlay over the darkened picture edges for 10 s at start,
4 s after the system panel, and whenever Doom's menu is open or the game is paused. The previous
binary stays on the device as `/usr/local/bin/luxdoom.43`. Not yet checked on the wall.

## Speed (2026-12-08, from docs/perf/2026-11-23/game-luxdoom.md)

- `patches/0002-tryruntics-run-due-tic.patch`: Chocolate Doom's later `TryRunTics()` wait loop.
  doomgeneric returned before running the tic that had just become due, so every tic was drawn
  twice in real play. Under qemu (FreeDM demos, real time): 700 of 1400 frames repeated the
  previous gametic before, 0 of 700 after; 4.63-5.05 M instructions per tic before, 2.04-2.26 M
  with all of this section.
- `patches/0003-present-without-copy.patch` + `doomgeneric_vf320.c`: the 86.4 KB copy into
  `DG_ScreenBuffer` was the identity; the platform layer converts `I_VideoBuffer` directly.
- `doomgeneric_vf320.c`: `pref 30` (PrepareForStore) per destination cache line in the 8-bit to
  RGB565 pass, so the old frame is not read back from DRAM (pbench on the device: 1.40 -> 1.05 ms
  for this pass without dither; not yet timed in the game). The remote legend is recorded once and
  stamped row by row into the frame (no 172.8 KB composite buffer and copy, no glyph lookups per
  frame): 0.74 M -> 0.12 M extra instructions per legend frame.
- `patches/0004-drawer-locals.patch`: local texture/colormap pointers in `R_DrawColumn` and
  `R_DrawSpan` (-16/-15 % instructions there; the study measured at most 2 % in time).
- Every presented frame is bit-identical to the previous build (FreeDM demos 1-3 under qemu,
  legend on and off, dither on and off: 11,836 frames each).

## Speed, second pass (2026-12-08)

Instructions per timedemo frame under qemu (FreeDM demos 1-3, 11,839 frames, legend off), each
change measured on its own; kept only with at least 3 % and bit-identical frames:

- `-mno-abicalls -fno-pic` (Makefile): -3.9 %. The toolchain built PIC code (GOT loads, calls
  through `$t9`) even for this static binary. libc stays PIC; ld's la25 stubs make the calls
  into it work (the "linking abicalls files with non-abicalls files" warnings are expected).
  `-mno-shared` alone: -1.8 %.
- `-funroll-loops` on `r_draw.c` only: -6.5 % (`-O3` there: 0 %, `-O3` everywhere: -0.4 %).
- LTO for the engine (`-flto`, not for the two platform files): -10.4 %.
- `doomgeneric_vf320.c`: the 8-bit to RGB565 lookup through the DSP ASE's indexed load
  (`lhx`, 4 instead of 5 instructions per pixel): -4.8 %.
- `patches/0005-column-lump-cache.patch`: `R_GetColumn` skips `W_CacheLumpNum` while the zone
  is unchanged (`Z_Generation`), slow paths out of line: -3.0 %.
- Together: 2.18 M -> 1.66 M instructions per frame (-23.9 %). Every presented frame identical
  to the previous build: demos 1-3, dither on and off, legend off and always on.
- Measured and dropped (under 3 %): `R_DrawSpan` spot with `ext`/`ins` (-1.4 %), locals in
  `R_RenderSegLoop` (-2.5 %). Not tried: CLUT8 page flipping (needs a hardware test).
- These are instruction counts; the drawers are partly bound by DRAM misses on the projector, so
  the gain in time is smaller. Not yet timed on the projector.
