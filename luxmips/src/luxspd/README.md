# luxspd — Shattered Pixel Dungeon on the VF320 (2026-11-17)

[Shattered Pixel Dungeon](https://github.com/00-Evan/shattered-pixel-dungeon) v4.0.3 (GPL-3.0,
Java + libGDX, commit `0fbf411d`; updated from v4.0.2 on 2026-12-05) as a LuxMIPS app. The game's Java code, unchanged, is
compiled ahead of time to C by [TeaVM](https://github.com/konsoletyper/teavm) 0.16.0 (C backend),
with libGDX classes from [gdx-teavm](https://github.com/xpenatan/gdx-teavm) (`5e3db3d6`) and a
LuxMIPS backend in this directory: software renderer, input, sound, system panel. One static
soft-float MIPS binary (musl), no JVM. SPD's own assets, converted for the device.

Third-party sources are fetched into `scratchpad/third_party/dl-*` by `make fetch` (pinned
commits/hashes in the Makefile) and patched there (`make patched`). Nothing upstream is edited
in place except TeaVM (patches below); FreeType 2.14.3, Tremor and libogg are built from source.

## Why this path

A JVM on the 74Kc without FPU was ruled out: interpreters (JamVM, Avian-style) are 20-50x
slower than compiled code and need a class library bigger than the free RAM. Measured on the
laptop (JVM, `java/probe`): SPD's live heap is 6.7-8.4 MB (`-Xmx10m` plays, `-Xmx8m` fails),
and the game logic itself is cheap (2.4M MIPS instructions per frame in a dungeon). TeaVM's C
backend turns all of it into C with a compacting GC and green threads; the rest is drawing.

## Files

| file | what |
|---|---|
| `ls_display.c` | framebuffer RGB565 mode + hardware scaler, present (bottom-up rows), stand-in display (PNG) for the laptop, timing, signals |
| `ls_gl.c` | software renderer for the OpenGL ES 2.0 subset SPD uses: textured quads in 16.16 fixed point, per-mode span loops, culling |
| `ls_input.c` | remote, USB keyboard/mouse, DualSense (evdev, grabbed), SSH terminal; system panel trigger |
| `ls_panel.c` | LuxMIPS system panel (VOLUME, RESUME, EXIT GAME) and the key legend overlay |
| `ls_audio.c` | 12-voice integer mixer, 48 kHz → `vf-play -`; WAV effects (μ-law), Ogg music through Tremor |
| `ls_stubs.c` | wrappers around third-party C: FreeType font memory, reduced-size pictures |
| `../luxgame.h` | shared with luxcube, luxanti and luxdoom: remote key codes (RK_*, same numbers as `LuxRemote`), framebuffer scaler ioctls, the panel's volume step, starting `vf-play -` |
| `ls_frames.c` | frame statistics per bench section (`mark NAME`: FRAMES lines, slowest frames with their GC time and major faults), GC timing hooks; in `luxspd-host-gcstress` the GC stress, heap verifier and allocation profile |
| `java/lux/` | the libGDX backend in Java (`com.luxmips.spd.*`), TeaVM plugin/policies, bench scripts |
| `java/lux/src/builder` | `LuxBuild`: runs TeaVM (C target, heap 6-24 MB) |
| `patches/teavm-00*.patch` | TeaVM fixes (applied to the checkout, see below); 0016 = regex Unicode block names by constant (`\p{InARABIC_PRESENTATION_FORMS_B}`, needed since SPD 4.0.3) |
| `java/lux/src/main/java/org/teavm/classlib/java/lang/TCharacter$UnicodeBlock.java` | the part of `Character.UnicodeBlock` SPD 4.0.3 uses (TeaVM 0.16 has none) |
| `tools/mkassets.sh` | SPD assets → device: effects to μ-law WAV, music to mono 22 kHz Vorbis q0, splashes half size |
| `tools/deploy.py` | install over SSH (repo transport): `--bin-only`, `--part assets/<dir>` |
| `tools/*.lsb` | bench scripts (`LUXSPD_BENCH=`): `title`, `game`, `play`, `remote` |
| `tools/check_save_load.sh` | `make check-save-load`: saves made by playing, closed like the menu closes the game, continued through SPD's own loader (also the projector's build: `RUN="qemu-mipsel -cpu 24KEc"`) |
| `tools/ls_icount.c`, `tools/ls_profile.py` | QEMU plugin: MIPS instructions per frame / per function (`make qemu-bench`) |
| `luxspd.sh`, `spd.app` | launcher (→ `/usr/local/bin/luxspd`, sets `oom_score_adj` 500) and app entry |

Build: `make fetch patched` once, then `make java` (Gradle + TeaVM, needs JDK 17 and ~8 GB for
Gradle), `make` (MIPS, `mipsel-linux-muslsf` GCC 11.2), `make dist`. `make luxspd-host` builds
the laptop version (stand-in display, `LUXSPD_SHOTS=` for PNGs). Install:
`VF320_HOST=<ip> python3 tools/deploy.py`. Installed files: `/usr/local/bin/luxspd`,
`/usr/local/bin/luxspd-bin` (14 MB), `/usr/share/games/luxspd/` (27 MB, 9.5 MB of it music),
`/usr/share/luxmips/apps/spd.app`. Saves, settings, badges: `/root/.local/share/luxspd`.

## Controls

When launched from LuxMenu, MENU on the projector remote opens Quick Settings and INPUT opens Sources. BACK resumes the game. Choose Main under Sources to leave. Press PLAY in either drawer to send that drawer’s original MENU or INPUT button to the game. VOL and MUTE control the projector. The game's own bindings below also apply when run standalone.

The IR remote sends one key at a time, so the D-pad has two modes, switched with INPUT.

| key | dungeon, WALK mode | POINTER mode, menus, windows |
|---|---|---|
| ▲ ▼ ◀ ▶ | walk (held: keep walking) | move SPD's pointer: jumps between buttons in menus, one tile over the map |
| OK | wait a turn / pick up | click |
| BACK | game menu | close (POINTER mode over the dungeon: back to WALK) |
| MENU (tap) | inventory | close |
| INPUT | WALK ⇄ POINTER | WALK ⇄ POINTER |
| PLAY | examine (twice: search around) | examine at the pointer |
| VOL− / VOL+ | zoom out / in | scroll lists, zoom over the map |
| MUTE | inventory | inventory |
| hold MENU 0.7 s, or MENU then INPUT | **system panel** | system panel |

DualSense (USB): SPD's own controller bindings. L stick walk, L3 wait/pick up, R stick pointer,
R2 click, L2 right click, ✕ attack, ○ examine, □ quickslots, △ bag, L1/R1 zoom, OPTIONS menu,
CREATE journal, PS system panel, touchpad (held) legend. Button and axis codes come from
`../luxpadmap.h` (luxpad's map file when there is one, else the layout of the driver, hid-generic
or hid-playstation); on hid-playstation the touchpad click arrives from the controller's separate
"Touchpad" device, which is read for that click only. USB keyboard/mouse: SPD's desktop keys.
A legend of the current mode is shown for 4 s after every mode/menu change.

**System panel**: the game is frozen (its clock stopped) and silent; VOLUME (30-cell bar,
`../luxvol/luxvol.h`), RESUME, EXIT GAME (SPD saves first). Sound is quiet by default (`vf-play -`
without `-v`). The game grabs the remote while it runs and gives the framebuffer back on exit.
The D-pad and left stick navigate the panel. Short taps are processed on each
evdev report, including a press and release queued in one poll. Host and MIPS
regressions cover quick volume changes, held-direction repeat and Cross on RESUME.
During play the D-pad likewise delivers each press and release, even when both
arrive between rendered frames. Run `make check-pad-reports` to exercise this
case through the game's evdev input loop.

## Display and renderer

SPD lays out a 640x360 screen (zoom 2); the renderer draws it at half size, 320x180 RGB565, and
the hardware scaler stretches that to 1280x720 (`LUXSPD_SCALE=1` draws 640x360). SPD's pixel art
is 2x pixels at that zoom, so half size loses little; text is generated at half size and drawn
1:1 (crisp). Per frame in a dungeon: ~35 draw calls, ~550 quads drawn, ~10 000 culled (the
whole level's tilemaps), ~190 000 pixels written (3.3x overdraw: water, tiles, walls, fog).

### Sharp text: the UI at full size, the picture doubled exactly (2026-11-23)

Why text was soft: (1) SPD's pixel font has a 100-unit grid on a 2048-unit em, so a font pixel
is `size * 100 / 2048` screen pixels. SPD's small text (size 6 at zoom 2 = 12 px glyphs) drawn
into the 320x180 picture came out at 0.29 picture pixels per font pixel, letters squeezed to a
third of their grid and anti-aliased. (2) The graphics layer then stretched 320x180 to the
1280x720 panel 4x with its only scale-up mode, a 4-tap windowed-sinc filter with edge preserve
(`hc16xx-fb/hcfb.c`, `generate_scale_coef`). The hardware also has a pixel-duplicating mode
(`SCALE_MODE_DUPLICATE`), but no ioctl selects it: that would be a kernel change.

`LUXSPD_UI=1` (default): the frame starts at 320x180 as before (the world: SPD draws its art 2x2
at 640x360 anyway, so nothing is lost); at its first draw through a camera other than the world's
(the HUD, the log, every window) or of a font page, `ls_target_hi()` doubles the picture into a
640x360 target and the rest of the frame is drawn there; glyphs are made at SPD's own size
(0.59 picture pixels per font pixel). Order is kept (nothing goes back to the small target). In
the dungeon that switch comes after the fog of war (world text, damage numbers, comes later
still). The picture is 640x360 and the scaler stretches it only 2x.

State 2026-11-23 16:45: built and tested on the laptop (shots, GC stress with heap verification
for both the split and the emulated second CPU); not yet measured on the projector, which was
busy with other studies and then off the network. The vfrt image with SPD's ops (`37a338fc`,
the menu-drift candidate `bc39cecb` plus `kernels_spd.c`; `make all r1-check` and the five test
scripts pass) is prepared, not installed: it needs a reboot of the projector.
On the laptop, the same screens at the panel's 1280x720 (the scaler approximated by bicubic):
the item name "Worn Shortsword" in the bag is unreadable at 320x180 and readable at 640x360;
doubled exactly, its letters are sharp pixel art.

`LUXSPD_SCPU=1` (default, needs a vfrt image with ops 0x500/0x501: `kernels_spd.c`): the
framebuffer is the panel's own 1280x720 with the scaler off; its 4 MiB of memory hold that page
and two 640x360 slots, cached on both CPUs. The UI target of a frame is a slot; right after the
refresh starts, the second CPU doubles it into the page (every pixel 2x2, rows in the panel's
scan order, ahead of the scan) while this CPU draws the next frame into the other slot. Without
such an image, with the lease taken, or when a job does not come back within 40 ms, this CPU
does the same doubling (`upscale2`), and with the framebuffer memory not where the second CPU may
write, the game uses the 640x360 picture and the scaler. `LUXSPD_SCPU=emu` runs the kernel on
the laptop (shots of the 1280x720 page).

Settings (environment, for trials; the defaults are the projector's): `LUXSPD_FPS` (30: every
second refresh of the ~63.85 Hz panel), `LUXSPD_PACE` (2: paced by the panel's scanline, a frame
that missed its refresh shown at once; 1: it waits for the next refresh; 0: the loop's own timer),
`LUXSPD_IDLEGC` (1: young collections while the hero waits, `LUXSPD_IDLEGC_MS` 350 ms after the
last input, once `LUXSPD_IDLEGC_PERCENT` 25 % of the heap is used again), `LUXSPD_SCALE`.

Console safety: on SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGABRT the game puts tty1 back into text mode
and the framebuffer mode back, then dies with the same signal (exit status and core as before).
The launcher does not `exec` any more: when the game was killed (out of memory, SIGKILL) it runs
`LUXSPD_CONSOLE_TEXT=1 luxspd-bin`, which only resets tty1. A console left in KD_GRAPHICS refuses
every VT switch, and the menu could not come back.

What made it fast (MIPS instructions per frame in QEMU, title / dungeon):

| step | title | dungeon |
|---|---|---|
| first build, 640x360, float transforms | 88M | 56M |
| draw at 320x180, scaler ×4 | 28.9M | 18.2M |
| per-mode span loops, object-space culling | 27.0M | 14.9M |
| textures ≤ 256x256 kept a second time as spread RGB565 + 5-bit alpha (blend = ~10 ops) | 24.6M | 12.4M |
| texel position stepped per row, edge slopes once per quad; "gray" (brightness) mode | 19.9M | 11.7M |
| vertex sources and transform in locals (`-fno-strict-aliasing` reloaded them per vertex) | | 11.4M |

Memory: SPD's title background layers (2048x1024 etc.) and hero/region splashes are drawn at
0.4x or less, so they are stored at half size (`mkassets.sh` appends `LXSPDSC2`; `ls_stubs.c`
decodes small, Java sees the original size, `ls_gl.c` samples the small copy): title textures
13.7 → 4.5 MB, and stb_image's decode peak for the biggest image ~16 → ~4 MB.

## Measured on the device

74Kc at 1188 MHz; DDR3 changed between runs (1066 → 1333 MHz), so rows are not strictly
comparable. fps capped at 30 (`LUXSPD_FPS`). Bench: `tools/play.lsb` (title 2.5 min, new warrior
game, walk, descend, walk). "worst" = slowest frame of a second.

| build | title | dungeon | RSS peak |
|---|---|---|---|
| first device build (640x360, DDR 1066) | 6-7 fps (155 ms/frame) | — | ~12 MB, heavy paging at start |
| half size + span loops (00:42, DDR 1333, others using memory) | 12-14 fps (draw 72 ms) | 25-30 fps (draw 20-30 ms) | VmHWM 18.0 MB |
| this build without monitor pool (01:03, DDR 1333, idle device) | 15.9 fps mean, median 17 (draw 55 ms) | **27.9 fps mean, median 30** (draw 21.7 ms median, worst-frame median 40 ms) | VmHWM 19.4 MB, nothing reclaimed (25 MB available) |

TeaVM heap: 6.1-6.8 MB in use at most (min 6, max 24 MB); live data after a full GC 2.5-3.2 MB.
Garbage collections were the remaining stutter: a collection compacts the whole heap
(several passes, DRAM-miss bound) and took 60-320 ms, every 7-8 s while walking. Most of that
garbage was TeaVM's monitors (a new `Monitor` for every `synchronized` entry; SPD enters a few
hundred per frame): they are now pooled, which cut the garbage while walking ~2.4x (laptop
allocation profile), so a collection every ~17 s. Not yet measured on the device (the device
went down at 01:08 for an unrelated DDR/kernel problem).

Sound: the mixer + Tremor were not measured on the device yet (the system was muted). On the
laptop the mixer thread is idle between 5 ms chunks; music is mono 22 kHz Vorbis q0.

### 2026-11-23: crash fixes, speed and pacing pass (74Kc 1008 MHz, DDR3-1066)

Bench: `LUXSPD_BENCH=` script with the five scenes (title 25 s; new warrior game; standing 25 s;
walking 60 s and a fight 60 s, both with a 0.7 s pause before every command like a player; the
inventory window 20 s), `LUXSPD_GLSTATS=1 LUXSPD_GCLOG=1`, launched through the menu FIFO, one
run each. Frame time = start of one frame to the next (what the eye sees); "work" = without the
wait for the panel; CPU = the game loop thread's `CLOCK_THREAD_CPUTIME` share of the wall time.
"Before" is the installed code (unpaced loop, previous renderer) with the reflective-constructor
fix and the frame statistics added; "after" is the installed build of this pass.

| scene | before: fps, ms p50 / p95 / worst | after: fps, ms p50 / p95 / worst | work p50 before → after | loop CPU before → after |
|---|---|---|---|---|
| title | 24.3, 38.5 / 57.1 / 150 | 23.6, 39.7 / 59.2 / 181 | 37.1 → 36.3 | 84 → 81 % |
| dungeon, standing | 43.3, 21.5 / 35.6 / 94 | 30.0, 31.5 / 44.9 / 130 | 20.0 → 16.5 | 81 → 51 % |
| walking | 34.7, 25.1 / 45.5 / 862 | 30.2, 31.5 / 43.0 / 258 | 22.7 → 17.8 | 79 → 56 % |
| fight (particles) | 34.6, 27.7 / 39.2 / 124 | 28.2, 31.9 / 48.3 / 319 | 26.1 → 20.4 | 84 → 66 % |
| inventory window | 26.6, 35.7 / 50.0 / 125 (574 quads) | 20.5, 45.8 / 70.1 / 122 (835 quads) | 34.2 → 44.2 | 84 → 85 % |

- Work per dungeon frame is 18-22 % lower (same in an unpaced run of the new build: standing
  50 fps, walking 47, fight 36). The fps column is lower by design: frames are now paced to every
  second refresh of the panel (31.3 ms, ~32 fps) instead of being shown whenever ready (they
  reached the panel 16, 31 or 47 ms apart anyway); standing and walking hold 31.5 ms steadily.
  The CPU left over goes to the system (the loop sleeps instead of drawing frames nobody sees).
- The inventory rows are not comparable: the bag held more after the scripted play (835 against
  574 quads, 189 against 134 draw calls). Its cost follows the draw calls (~55 us per quad in
  both runs: window frames are dominated by per-call work, text and item slots, not pixels).
- GC: walking had young collections of 117-131 ms before; after, the collections land while the
  hero waits (idle collections) and take 29-38 ms; a full collection runs in the first frame of a
  new scene (screen faded out). The walk's worst frame 862 → 258 ms.
- Run-to-run noise is large (±20 % per scene: the scripted play differs with timing, so the
  screen content does); renderer changes were therefore measured with a microbenchmark of the
  real `ls_gl.c` on the device (synthetic dungeon frame: water, two tile layers, sprites, fog).

What changed and what it bought:

| change | where | effect |
|---|---|---|
| tile blocks (16x16 texels: empty / opaque / mixed) skip empty quads, drop the alpha test for opaque ones; untransformed quads choose their span function once per quad | `ls_gl.c` `tex_fast`, `raster_quad` | dungeon 7.44 → 4.70 M MIPS instructions per frame (QEMU) |
| magnified spans in runs (fog of war: one texel per 12 pixels), repeated textures with a mask (water), one-texel rows | `ls_gl.c` `SPAN_LOOPS_FAST` | (in the line above) |
| empty tilemap cells (quads of size zero: 5 000 per frame) and off-screen rows culled before the transform | `ls_gl.c` `draw_quads` | (in the line above) |
| next row's target pixels and texels prefetched while a row is drawn | `ls_gl.c` `pref_row` | tile layer −31 %, frame −19 % on the 74Kc (microbenchmark); 2+ rows ahead is slower |
| no 64-bit division for 1:1, 2:1, 1:2 and unstretched axes | `ls_gl.c` `slope` | −2 % (microbenchmark) |
| frame pacing by the panel's scanline; a late frame is shown at once (`LUXSPD_PACE=2`, default) | `ls_display.c` | steady 31.5 ms standing/walking; with late frames waiting (`=1`) fights fell to 26.7 fps, p95 55.6 ms |
| idle collections (`LUXSPD_IDLEGC`), full collection at a scene change | `LuxApplication.java` | young GC out of movement (above) |
| interrupted `wait()` leaves the wait set (TeaVM patch 9) | `patches/teavm-0009` | floor change: one frame of 4.5 s → none (worst frame 34 ms on the laptop, see the soak below) |
| frame statistics, GC timing, per-frame major faults | `ls_frames.c` | the table above; the remaining hitches |

The 74Kc is memory-latency bound here: a standing dungeon frame is 3.9 M instructions in ~16 ms
(IPC ~0.25); a 16x16 tile touches 48 DRAM lines (16 of the target, 32 of its 4-byte texels) at
~210 ns each.

Where the rest goes: the remaining hitches of 100-300 ms while walking or fighting that are not
collections come with 15-35 major page faults each (~5 ms per fault: pages read back from the USB
stick). The game's working set (RSS 14-15 MB plus several MB in swap) is larger than the free
memory (~20 MB with the menu, Wi-Fi and the rest running).

Stability before installing (build `210c29f3`, the crash fixes of patches 7-9, console safety):
10.6 minutes of scripted play over six floors (five descents, 38 collections) ended by the
script; a menu `close` in the middle of a game: saved (`game.dat`, `depth1.dat` written at the
close) and exited with status 0 inside the menu's 2 s (the build before patch 9 was killed there
and lost the save); on the laptop, the GC stress with heap verification played four floors in
every build since patch 8 (the trigger state of patch 8's bug was hit 2-3 times per run).
A device stress run with a forced young collection every 2 s once took the projector off the
network: the box and the game kept running (22-26 fps for 9 more minutes) while heavy swap-in
from the USB stick starved the USB Wi-Fi dongle. Device sessions now run under a watchdog that
kills the game when memory runs out or swap-in runs high; GC stress stays on the laptop.

### 2026-12-08: DRAM misses and instructions per frame (laptop only, not yet on the device)

Measured without the projector: the MIPS build under `qemu-mipsel -cpu 74Kf` in `bwrap` (no laptop
devices), on the virtual clock, from the depth-3 save of `check-save-load-mips`; a QEMU plugin
counts instructions per frame and another models the 74Kc's L1 D-cache (32 KiB, 4-way, 32-byte
lines, write-allocate, `pref 0`/`pref 30`). Every frame's picture is hashed: before and after are
identical in all 5 833 frames of three scripts (fight, standing, inventory, item window, zoom,
two descents, menus, title, new game). The measuring kit is kept outside the tree.

| scene | instructions per frame (draw + update) | DRAM line fills per frame (demand misses) |
|---|---|---|
| fight | 8.47M → 6.68M (−21 %) | 49 000 → 18 200 (−63 %) |
| standing | 7.33M → 6.30M (−14 %) | 46 800 → 15 900 (−66 %) |
| inventory | 12.54M → 10.89M (−13 %) | 73 100 → 42 500 (−42 %) |
| item window | 18.59M → 16.20M (−13 %) | 81 300 → 50 300 (−38 %) |
| zoomed out | 9.27M → 8.40M (−9 %) | 52 000 → 21 400 (−59 %) |
| hit flash (~40 frames each hit) | draw 26M → 11M | |

(Misses without the laptop's stand-in present copy and the key legend. Estimate only: at
~210 ns per miss the fight frame loses ~6 ms of DRAM waits.)

| change | where | effect |
|---|---|---|
| culling summary per 16 quads of a vertex buffer drawn in the standard quad order (bounding box of the quads with a size, and which those are), kept up to date from `glBufferSubData` ranges; whole blocks off screen or empty skipped without reading vertices or indices; no index reads for standard quads; the next drawable quad's corners prefetched | `ls_gl.c` `qsum`, `draw_quads` | −26 000 load misses per frame (two corners of every tilemap quad were read to cull it: 8 000 quads, 16 000 lines) |
| the frame clear claims whole lines (`pref 30`) instead of reading them first | `fill_span` | −3 600 store misses |
| 1x1 texture in light blending (SPD's screen flash when the hero is hit) through per-channel tables | `raster_quad` | 19M → 4.4M instructions in each flash frame |
| colour mode: `colorize()` as tables per draw (identity channels shared); light mode skips texels that come out transparent | `px_color`, `px_light` | −0.2M (fight) |
| magnified texels (fog of war, stretched shades): the run's alpha and colour once per texel run | `frun_*` | −1M in the item window |
| tiles 1:1: the row loops of `fspan_plain`/`fspan_opaque` inside `raster_quad` (no call per row) | `raster_quad` | −0.5M (fight) |
| per-draw transform: zero products of unturned matrices left out, viewport terms cached (soft-float) | `setup_draw` | −0.1 to −0.4M |
| key legend: `ls_fb_dim` two pixels per word, `ls_fb_fill` clipped once | `ls_display.c` | −0.2M while the legend shows |

Then the world target in bands (`ls_gl.c` `ls_gl_flush`, `LUXSPD_STRIP`, off by default; 32 rows measured best): while
the frame is on the 320x180 target, each draw call's quads are transformed, culled and kept in one
bin per band of rows (64 bytes per quad, the draw state once per call; the frame's clear too); at
the move to the UI target the bands are drawn one after the other, every layer of a band while its
20 KiB stay in the D-cache, and each band is doubled into the UI target right away. The bands start
on the first kept quad's top edge, so the level's tiles (16 rows, four in five kept quads) never
straddle two. Draws without a fast texture copy, texture changes under kept draws and pixel reads
draw the bins first. Same kit, same game path for before and after (frame hashes identical:
scenes, long and title scripts; the long and scenes references of the first pass included):

| scene | instructions per frame | demand misses | prefetched lines | write-backs |
|---|---|---|---|---|
| fight | 6.67M → 6.83M (+2.4 %) | 18 300 → 14 800 (−19 %) | 23 100 → 17 400 (−24 %) | 38 000 → 27 800 (−27 %) |
| standing | 6.29M → 6.45M (+2.6 %) | 15 900 → 12 400 (−22 %) | 23 300 → 17 700 (−24 %) | 36 800 → 26 600 (−28 %) |
| inventory | 10.89M → 11.06M (+1.5 %) | 42 800 → 39 100 (−9 %) | 27 800 → 22 200 (−20 %) | 59 700 → 49 500 (−17 %) |
| item window | 16.19M → 16.36M (+1.1 %) | 51 100 → 48 200 (−6 %) | 34 600 → 29 300 (−15 %) | 69 500 → 59 500 (−14 %) |
| zoomed out | 8.40M → 8.76M (+4.3 %) | 21 800 → 18 200 (−17 %) | 21 000 → 19 000 (−10 %) | 39 000 → 32 100 (−18 %) |
| new game, depth 1 | 5.14M → 5.24M (+1.9 %) | 18 200 → 14 300 (−21 %) | 13 800 → 10 300 (−25 %) | 33 100 → 26 200 (−21 %) |

(Misses and write-backs without the present, which differs on the laptop; on the world target
alone, fight: 6 000 → 1 000 demand misses, 14 700 → 5 700 prefetched lines. The cost is the
binning, ~160 instructions per kept quad. Band heights 16/32/48: 16 moves the fewest lines in
total, 48 has the fewest demand misses, 32 lies between. Estimate only, at ~1.35 ns per
instruction and ~210 ns per demand miss: about −0.5 ms per fight frame, plus ~10 000 fewer lines
of DRAM traffic.)

## TeaVM patches (`patches/`, applied by `make patched`)

1. coroutine transformation: block-0 liveness (AIOOBE) and restoring float/array locals.
2. C runtime: classes 8-byte aligned (32-bit class pointer packing crashed).
3. cooperative monitors (`teavm.c.cooperativeMonitors`): `synchronized` never suspends a green
   thread (SPD's async-method count fell from 9013 to 20).
4. monitors in a GC-visible side table (the header-packed monitor was neither marked nor moved:
   garbage owners after a GC), monitor borrowing, monitor pool, `wait()` interrupted re-acquires
   the monitor before throwing (SPD interrupts its actor thread at every level change).
5. Deflater: `Z_BUF_ERROR` is not an error (saving failed).
6. GC and direct buffers: young GC unlinked old buffers, defragmentation followed a stale link.
7. `Constructor.newInstance` kept the new object in no GC root while its constructor ran
   (`methodInfo.call` is an intrinsic, not a call site): a collection inside a reflective
   constructor freed or moved it. SPD creates sprites, mobs, items and rooms that way; on the
   projector this was a SIGSEGV in `Image.texture` right after "new game" with a nearly full heap.
   The object is now allocated before `declaringClass.initialize()`, a real call that roots it.
   `make java` checks the generated C (`check-reflect-root`).
8. `GC.fixHeap()`, the first step of every *explicit* collection (`System.gc()`,
   `teavm_gc_collect`), formatted the allocator's current chunk as a free chunk even when it was
   used up: after an allocation that fitted its free chunk exactly, `currentChunk ==
   currentChunkLimit`, and the header went over the next object, a live one. Then a hang in
   `markFromRegion` (an object of size 0) or a SIGSEGV later. Collections that the allocator
   starts itself never had it (`getNextChunkIfPossible` checks); the idle collections of
   2026-11-23 and the full one at each scene change are explicit, so they would have hit it in
   normal play. `make java` checks it (`check-fixheap`).
9. An interrupted `wait()` stayed in the wait set: its listener was marked performed but not
   expired, so the next `notify()` on that object went to it (a no-op) and a real waiter behind it
   slept until its timeout. SPD at every level change: the main loop interrupts the idle actor
   thread and waits on it (`GameScene.waitForActorThread(4500)`); the actor thread wakes and
   notifies, the notify was lost, and the game stood still for **4.5 s on every floor change**
   (also in the build installed before 2026-11-23). Now one normal frame. `check-wait-interrupt`.
10. `Allocator.allocateMultiArray` (every `new T[a][b]`) allocated the inner arrays one by one in
   unmanaged runtime code, where neither the outer array (referenced by nothing yet) nor the
   pointer into its items is a GC root: a collection between two inner arrays freed or moved the
   outer one, and the next inner array's address was written into whatever lay there by then.
   SPD's `Maze` (maze rooms in level generation) does this: under GC stress the game crashed at
   the same floor change every time (a call through a class-0 header). Now the whole tree is one
   allocation, laid out in place. `check-multiarray`.
11. The C target's `CFileSystem.getByPath` kept a new file object only in a weak cache entry, then
   allocated (`HashMap.put`): a collection there cleared it and `File.mkdirs` got null
   (`NullPointerException`, "fatal error occurred while moving between floors" while saving).
   The object is now held until it is returned.
12. `GC.getNextChunkIfPossible` asks TeaVM's heap trace whether the rest of the allocator's chunk is
   free before it formats it (`MemoryTrace.assertFree`: an empty function except in
   `luxspd-host-gctrace`, below).
13. `Object.clone()` of an array (TeaVM's `cloneLowLevel`) took the item size from the *array class*
   (`isPrimitive(cls)`, never true) instead of its item type, so every array was copied with
   pointer-sized items: on the 64-bit laptop each `float[]`/`int[]` clone wrote as many bytes again
   past the end of the new array (SPD clones its item and room probability tables at every floor:
   `Generator.Category`, the level builders), on the 32-bit projector `byte[]`, `short[]`, `char[]`
   and `boolean[]` clones would do the same and `long[]`/`double[]` clones copy half (SPD's code
   clones neither, which is why the projector never showed it). Also: the original is now held in
   a shadow stack root while the copy is allocated (a collection there could move it).
   `check-clone-root`.
14. `Class.forName` (TeaVM's reflection dependency listener) handed on only the classes found by
   name *up to the moment its analysis reached `forName`*; a class reached later was in the
   runtime's name table but its `Class` object never flowed on into `getDeclaredConstructors()`,
   so it got no constructor data. SPD saves name each stored object's class and `Bundle.get()`
   creates it again with `Class.forName` and the no-argument constructor: for every `Level`
   (`SewerLevel`, ...), some rooms, painters, builders and seeds that was "Constructor not
   found", the level came back null and **no save could be continued** (below). Now every
   `forName` result also receives the classes found later. `check-reflect-by-name` (generated C)
   and `check-save-load` (the game, below).
15. `teavm_file_close` (`core/src/main/resources/org/teavm/backend/c/file.c`) now calls `fflush()`
   and `fsync()` before `fclose()` on files opened for writing (`(O_ACCMODE) != O_RDONLY`). SPD
   saves `X` by writing `X.spdtmp`, closing it, deleting `X` and renaming `X.spdtmp` to `X`
   without syncing; on F2FS on the USB stick, a power cut right after a save could leave `X`
   pointing at unflushed data. Measured on the device: 10-20 ms per 3 KiB write+fsync (30 ms full
   `sync`), so 3-4 files add ~40-80 ms inside LuxMenu's 2 s close window. `check-file-fsync`.

### Save/load fix and checks (2026-11-28)

All saves appeared corrupted on load because of patch 14, not because the save files on disk were
broken: every one of the six save slots on the projector (`game1`..`game6`) passed
`gzip -t` and JSON parsing, and all six continued cleanly once constructor reflection was fixed.
Patch 15 hardens saves against power cuts on F2FS by syncing written files on close.

Checks:
- `make java` runs `check-reflect-by-name` (all 1532 public concrete game classes with a
  no-argument constructor, including `SewerLevel`..`HallsLevel`, have reflection metadata) and
  `check-file-fsync` (`teavm_file_close` calls `fsync(fileno(handle))` before `fclose`).
- `make check-save-load` (`tools/check_save_load.sh`) plays a new game, descends, closes the game
  the way LuxMenu does (SIGTERM, SIGKILL after 2 s), and continues three times through SPD's own
  loader (`LuxBench` `load SLOT`), verifying every `.dat` file with `gzip -t` and Python's JSON
  parser. The same script verifies the MIPS binary under QEMU
  (`RUN="qemu-mipsel -cpu 24KEc" sh tools/check_save_load.sh ./luxspd build/check-save-load-mips`)
  and `luxspd-host-gcstress` (`LUXSPD_GCSTRESS=400 LUXSPD_GCVERIFY=1`).

Measured on the projector (with patch 14 installed, before adding patch 15): five save/menu-close/load
cycles across four floors exited cleanly in 360-500 ms (status 0), and all six slots
loaded on a copy and closed in 250-820 ms (status 0), well inside LuxMenu's 2 s timeout.

Host GC stress (`make luxspd-host-gcstress`): `LUXSPD_GCSTRESS=400` collects before every 400th
allocation (every fourth time a full collection), `LUXSPD_GCVERIFY=1` walks the whole heap before
and after each of them and aborts at the first bad object header (saying whether the program or
the collector broke it). With the same script (new game, four floors, fights, inventory) a build
without patch 8 crashed on floor 2, one with it played to the end; without patch 7 level
generation failed (`ClassCastException` in `ConnectionRoom.createRoom`). `LUXSPD_GCVERIFY=2` also
checks every reference (`ls_heapcheck.c`: each must point at a live object's start),
`LUXSPD_THROWLOG=1` logs every exception thrown (and aborts on one that is already freed), and a
broken heap prints the allocations near the damage. Floor-change stress (`descend` 15 times, a
collection every 549-560 allocations, eight runs): before patches 10-11 five of eight crashed;
with them six of eight played all 16 floors.

The rest was patch 13, found with tools that are still there (all in the stress builds):

- `LUXSPD_GCVERIFY=1` also checks at the start and end of *every* collection (the allocator's own
  and `System.gc()` too, not only the forced ones), that the free list names free chunks and
  that `GC.lastChunk` is the heap's last thing (resizing trusts it), and at every allocation that
  the free chunks ahead of the allocator are untouched (`FREE LIST`).
- `LUXSPD_VCLOCK=1` runs the game on a virtual clock (clock reads, sleeps, TeaVM's event wait,
  `Math.random`, the music thread's reports): a run repeats exactly, so a heap break happens at
  the same allocation every time. Same data directory path: the path is in allocated strings.
- `LUXSPD_WATCH=off,...` with `LUXSPD_WATCH_FROM=n`: hardware write watchpoints on heap offsets
  from forced collection n on (or the same under `gdb -x` with `watch -l`, which is what caught
  the clone: a deterministic run, the broken header's offset, every write to it with a backtrace).
- `LUXSPD_GCGUARD=1` write-protects the free chunks ahead of the allocator between collections: a
  write through a stale reference into free memory faults at the writer.
- `make luxspd-host-gctrace`: TeaVM's own heap map (`TEAVM_MEMORY_TRACE`): every allocation,
  free, mark, move and new free chunk is checked against it.

Result with patches 10-13: 60 of 60 virtual-clock runs (collections every 500-559 allocations)
play all 16 floors, 13 of the 60 broke the heap before patch 13; under real-time load (30 runs
at once) 30 of 30 (5 to 10 of 30 failed in each of five such batches before); 15 of 15 in the
trace build; 30 of 30 with every reference checked at the start and end of every collection
(`LUXSPD_GCVERIFY=2`, virtual clock, collections every 300-329 allocations).

Also outside TeaVM: gdx-teavm's FreeType binding handed FreeType the address of a Java array,
which the GC moves (glyphs vanished after the first compaction): `ls_stubs.c` copies the font.
Build flags for TeaVM's C: `-fwrapv -fno-strict-aliasing -fno-delete-null-pointer-checks`
(float formatting broke at `-O2` without `-fwrapv`).

## Known issues / next steps

- Memory is now the biggest source of stutter after GC (major faults, above). Candidates: drop
  the RGBA copy of textures that have a fast copy and are not drawn in colour modes; a smaller
  TeaVM heap minimum; the menu's own memory while a game runs.
- Windows (inventory, journal) cost per draw call, not per pixel: 45 ms frames with a full bag.
  Look at SPD's text and item-slot drawing (one draw call per glyph run) and batch in `ls_gl.c`.
- Fights and windows still go over the 31 ms slot (work p95 39-65 ms, before 2026-12-08). The
  world target is now drawn in bands (above); what is left on it per fight frame is ~1 000 demand
  misses. The UI target's doubling (14 400 lines written per frame) and the texels' first rows are
  the larger remaining items; then the second CPU (see vf320-scpu notes: 0.58x the 74Kc per pixel).
- TeaVM's monitors (`getMonitor`, `ObjectMonitors`, `Thread.currentThread`, enter/exit) are
  ~424 000 instructions of a fight frame (6 %): every `synchronized` block looks the monitor up
  in the side table four times or more (`monitorExitSync`, `monitorReleased`, `isEmptyMonitor`,
  `deleteMonitor`). A fast path from our C side is not possible: `--wrap` only reaches calls
  between object files, and these calls are inside the generated `TObject` code; a cache in front
  of the table would also have to follow every GC move. It needs a TeaVM patch (keep the Monitor
  in a local through exit and release) and `make java`.
- Title scene ~24 fps: large rotated layers sampled from RGBA8888; a fast-format copy for the
  half-size layers (1 MB each) would help if memory allows.
- Sound (mixer + Tremor CPU) is still not measured separately (vf-play ~5 % CPU in fights).
- Remaining garbage is SPD's own (`Char.buffs()` copies, `HashSet` iterators).
- The CJK fonts are not installed (English/Russian and other Latin/Cyrillic languages work).
