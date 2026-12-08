# luxcube — Minecraft Classic (ClassiCube) on the VF320, natively (2026-11-16)

[ClassiCube](https://github.com/ClassiCube/ClassiCube) (open-source C client compatible with
Minecraft Classic, BSD-3-Clause; commit `2b01bee8`, 2026-11-15, downloaded to
`scratchpad/third_party/dl-classicube/`) + a LuxMIPS platform layer in this directory.
Singleplayer, offline, software-rendered, played with the IR remote. Static soft-float MIPS
binary, no dynamic dependencies.

| file | what |
|---|---|
| `luxcube_config.h` | build configuration, force-included into every ClassiCube file (no upstream file is edited) |
| `lc_window.c` | window backend: framebuffer mode + hardware scaler, layouts (wide + overlay legend, classic + legend bars), system panel drawing, screenshots |
| `lc_input.c` | remote (gamepad 0 with our bindings), USB keyboard/mouse, SSH terminal, system panel logic, test scripts |
| `lc_gfx.c` | graphics backend: fixed-point software rasterizer (no float per vertex or pixel), split rendering with the second CPU |
| `lc_spans.h`, `lc_spans_types.h` | the spans and the resumable polygon row walker, shared by both CPUs |
| `lc_scpu_kern.c` | the resident split-render kernels, also built into luxcube for emulation |
| `lc_audio.c` | audio backend: 8-voice integer mixer → `vf-play -` |
| `lc_bench.c` | `LUXCUBE_BENCH=1` (+ per-stage profile in `luxcube-prof`), autosave on exit, heap accounting, offline policy |
| `patches/0001-mips-crash-register-dump.patch` | upstream fix: its MIPS crash-register dump never compiled (`greps`, `String_Format3` with 2 args) |
| `classicube`, `classicube.app` | launcher script (→ `/usr/local/bin/`) and app entry (→ `/usr/share/luxmips/apps/`) |
| `options-default.txt` | defaults (ClassiCube reads it before `options.txt`): view distance 32, 30 fps cap, full-block stepping, ... |
| `tools/lc_icount.c`, `tools/lc_profile.py` | laptop: QEMU plugin that counts MIPS instructions per benchmark frame, per function |
| `tools/lc_callers.py` | laptop: soft-float instructions charged to their callers (lc_icount's `leaf=`/`callers=` options) |
| `tools/lc_fcount.c`, `tools/lc_views.lcs` | laptop: QEMU plugin + script for `make qemu-views`: instructions and modelled D-cache misses in seven settled views, the same frames in every build |

## Controls

When launched from LuxMenu, MENU on the projector remote opens Quick Settings and INPUT opens Sources. BACK resumes the game. Choose Main under Sources to leave. Press PLAY in either drawer to send that drawer’s original MENU or INPUT button to the game. VOL and MUTE control the projector. The game's own bindings below also apply when run standalone.

An IR remote sends one key at a time (no chords), so the D-pad has two modes, switched with
INPUT. The legend for the current mode, menu or panel is a small overlay in the wide layout
(shown for 4 s at the start, after every mode/menu/panel change and remote ⇄ controller switch,
and while INPUT is held) or the side bars in the classic layout (see Display).

| remote key | playing | in a ClassiCube menu / block picker |
|---|---|---|
| ▲ ▼ | WALK mode: walk forward/back · LOOK mode: look up/down | move the selection (repeats when held) |
| ◀ ▶ | turn (slow for the first ¼ s, so a tap aims; then faster) | move the selection |
| INPUT | tap: switch WALK ⇄ LOOK · held ½ s: show the legend | – |
| OK | place block (held: 4 per second) | choose |
| BACK | break block (held: 4 per second) | close |
| PLAY | jump (flying: up) | – |
| VOL− / VOL+ | previous / next hotbar slot | picker: the slot being filled |
| MUTE | block picker (all blocks) | closes the picker; backspace in the on-screen keyboard |
| MENU (short) | ClassiCube's menu (save/load/generate level, options; sent on release) | close |
| MENU held 0.7 s, or MENU then INPUT within 0.7 s | **system panel** | system panel |
| POWER | unused | |

Climbing needs no jump: ClassiCube's "full block stepping" is on by default (you walk up one
block). Pillar-building: LOOK down, PLAY, OK.

**System panel** (LuxMIPS rule for every game): the game is frozen (modal loop, the game's clock
is stopped, the picture under it is not repainted — no double buffering — and the panel is
redrawn only when it changes), sound is silent. VOLUME: ◀ ▶ on that row or VOL−/VOL+ anywhere,
OK/MUTE toggle mute; 30-cell bar, tick at 25 (unity), cells 26–30 red-orange (boost); set through
`../luxvol/luxvol.h`. SCREEN: ◀ ▶ / OK switch WIDE ⇄ CLASSIC. RESOLUTION: ◀ ▶ step through
the framebuffer heights 180/216/243/270/360 (shown as the game picture size). Both apply at once
and are kept in `options.txt` (`luxcube-layout`, `luxcube-res`). RESUME. EXIT GAME (saves the
world). BACK, MENU or INPUT close it.
The remote is grabbed (`EVIOCGRAB`) while the game runs, so VOL/MUTE are game keys.

**USB keyboard / mouse** (any evdev device, also plugged in later): ClassiCube's normal keys
(WASD, Space, B blocks, Esc menu, T chat, F-keys); arrow keys look around (`options-default.txt`),
mouse looks/clicks. Without a keyboard, text fields (level names) get ClassiCube's on-screen
keyboard, driven by the remote.

**SSH terminal** (started from a shell): arrows = D-pad, Enter = OK, Backspace = BACK, `m` =
MENU (hold `m`, or `m` then `i`: panel), `i`/Tab = INPUT, `p`/Space = PLAY, `-`/`+` = VOL, `0` =
MUTE, Esc = ClassiCube's menu, letters go to ClassiCube as keys, Ctrl-C quits. Terminals send no
key-up: keys are released 140 ms after the last repeat (as in luxdoom).

## Build (laptop)

```sh
cd luxmips/src/luxcube
/usr/bin/make fetch            # ClassiCube (pinned commit), default.zip textures, musl.cc mipsel-linux-muslsf toolchain (sha256 checked)
/usr/bin/make                  # -> luxcube: static, stripped, soft-float MIPS32r2 (-march=74kc), ~0.9 MB
/usr/bin/make -C ../../../clean_dev/linux_modern/vfrt all r1-check # resident firmware and loader
/usr/bin/make luxcube-prof     # luxcube with per-stage cycle counters (printed by the benchmark)
/usr/bin/make check-softfloat  # readelf -A (FP ABI: Soft float) + objdump: 0 FPU instructions
/usr/bin/make dist             # -> dist/ and luxcube-dist.tar.gz: everything that goes onto the projector
/usr/bin/make luxcube-host     # same platform layer for x86-64 (stand-in display)
/usr/bin/make qemu-bench       # benchmark under qemu-mipsel (CPU 74Kf: the DSP ASE) with instruction counts
/usr/bin/make qemu-views RES=360   # instructions per frame in seven settled views (same frames in every build)
/usr/bin/make build/luxcube-occcheck build/luxcube-hash   # test builds: occlusion check, buffer hash per frame
```

Soft float: the project toolchain (`toolchain-7x`, glibc) is hard-float and every FPU
instruction would trap into the kernel's emulator on the 74Kc. luxcube is built with musl.cc's
`mipsel-linux-muslsf-cross` (GCC 11.2, musl, `--with-float=soft`), static, non-PIC abicalls.
`readelf -A`: `FP ABI: Soft float`, `CPR1 size: 0`; objdump finds no `lwc1/swc1/mtc1/*.s/*.d`;
(the renderer uses the 74Kc's DSP ASE rev 2, so QEMU runs it as a 74Kf).

## Install and run (projector)

```sh
/usr/bin/make dist        # then copy dist/usr/... to the projector's / (e.g. tar over ssh)
# files: /usr/local/bin/luxcube, /usr/local/bin/classicube, /usr/share/luxmips/apps/classicube.app,
#        /usr/share/games/classicube/{texpacks/default.zip,audio/default.zip,options-default.txt,
#        LICENSE.ClassiCube.txt,sound-credits.md,luxcube-scpu.bin}
classicube                # play; worlds/settings in /root/.local/share/luxcube
LUXCUBE_BENCH=1 classicube --singleplayer   # benchmark: 20 s flight, prints fps + time split to stderr
```

`classicube` links `texpacks`, `audio`, `options-default.txt` into the data directory and starts
`maps/autosave.cw` if it exists (written when leaving via EXIT GAME or ClassiCube's "Quit game"),
otherwise a new 128×64×128 world. ClassiCube's own menu: Generate new level / Save / Load.

## Assets (offline, no network on the projector)

What ClassiCube downloads on first start was fetched on the laptop: its texture pack
`http://static.classicube.net/default.zip` (byte-identical to `misc/cc_textures.zip` in its
repository) → `texpacks/default.zip`; its sound pack `misc/cc_audio.zip` (ClassiCube's own
dig/step sounds from freesound.org recordings, authors in `sound-credits.md`) → `audio/default.zip`.
Both come with the ClassiCube project (`LICENSE.ClassiCube.txt`). Not included: the original
Mojang Minecraft Classic textures/sounds and the music, which the desktop launcher additionally
downloads from Mojang's servers (Mojang's copyright); a `default.zip` made by a desktop ClassiCube
can be dropped into `texpacks/` instead. Music is not built (Ogg Vorbis decoding is float-heavy).
The binary cannot reach the network: `connect()`/`getaddrinfo()` are wrapped to fail at link time
(ClassiCube would otherwise try to fetch the player skin); the skin comes from the texture pack.

## Display, renderer, performance

A 16:9 RGB565 framebuffer mode (384×216 by default) scaled to 1280×720 by the graphics layer
(`HCFBIOSET_SCALE`), cached mmap + `cacheflush()` per frame, rows bottom-up, `/dev/tty1` in
`KD_GRAPHICS`; everything restored on exit/signal (luxdoom's approach). ClassiCube's UI is laid
out at half scale (as on the 3DS). Two layouts (system panel, or `LUXCUBE_LAYOUT=wide|classic`):

- **wide** (default): the game fills the frame (384×216); the legend is a compact dimmed
  overlay in the top corners, shown for a few seconds (see Controls) and always with the panel;
  in LOOK mode a small LOOK badge stays in the corner.
- **classic**: 4:3 game picture (288×216) between two legend bars (2/9 of the height each).

Resolution = framebuffer height, one of 180/216/243/270/360 (panel, or `LUXCUBE_RES=`): wide
320×180 … 640×360, classic 240×180 … 480×360. `LUXCUBE_FB=WxH`, `LUXCUBE_BAR=n` still force any
geometry (shown as CUSTOM in the panel).

Renderer (`lc_gfx.c`): ClassiCube's own software backends do float math per pixel (SoftGPU) or a
64-bit divide per pixel (SoftFP) — far too slow without an FPU. luxcube's converts vertex buffers
to 16.16 fixed point once (IEEE bits → shifts, no float ops), transforms with `mult`/`madd`,
rejects quads early, clips only against the near plane and a guard band, scan-converts each quad
as one convex polygon, uses 1/w as depth and corrects perspective every 16 pixels; spans are
specialised (alpha-tested world, opaque, depth-only, blended water; white/grey/colour shading).
Output matches ClassiCube's float SoftGPU renderer (same scenes, PNGs in `scratchpad/luxcube-test/`).
The x86 build draws the same scenes, but not bit for bit (see Laptop tests).

Speed pass (2026-11-16, measured on the device with `luxcube-prof`, every step pixel-identical to
the version before it):
- memory first: a DRAM line miss costs ~210 ns, plain reads stream at ~147 MB/s, ~520 MB/s with
  `pref 0` 128–256 bytes ahead, and `pref 30` (PrepareForStore) makes line writes 4–6× faster.
  Vertex data is prefetched ~3 quads ahead, the next row's colour/depth lines while a row is
  drawn, the present reads ahead and claims framebuffer lines; clears claim lines;
- the 74Kc's DSP ASE rev 2: the transform keeps two dot products in the `$ac1`/`$ac2`
  accumulators (`mult`/`madd`/`extr.w`), texel shading is two `muleu_s.ph` + `precrq.qb.ph`
  (6 cycles instead of 18), bit-identical to the C code;
- culling by groups: every static vertex buffer carries a box per 16 quads (made at unlock); a
  group whose box is outside the frustum (5 planes from the MVP, a conservative margin) is skipped.
- Tried and dropped: drawing in cache-sized bands (record all polygons, then draw band by band
  from L1): spans got no faster — the row prefetch already hides those misses — and replaying
  the records cost 12 ms a frame. A 16-bit colour buffer: blending would no longer match.

Soft float (2026-12-08). The renderer itself has no float; what is left is ClassiCube's own float
code (chunk culling, chunk meshing, matrices, the hotbar's block icons). `make qemu-bench` charges
every instruction executed in libgcc's soft-float routines and the float helpers to the block
that called them (`tools/lc_callers.py`). Benchmark flight under QEMU, instructions per frame:
2.65 % of the frame was soft float (645 k), 0.84 % of it in `Frustum_TestSphere` alone (~2,400
per call, 84 calls per frame). Two changes, both with the same results as before:
- luxanti's `la_softfp.c` is linked before libgcc and replaces `__addsf3`, `__mulsf3`, compares and
  int conversions (bit-exact IEEE, 2×10⁸ random pairs + edge cases checked against the laptop's
  FPU): `__mulsf3` 97 → 37 instructions per call, `__addsf3` 66 → 40, `__floatsisf` 37 → 14;
- `Frustum_CalcPlanes`/`Frustum_TestSphere` are wrapped (`-Wl,--wrap`, `lc_gfx.c`): the same float
  planes plus a fixed-point copy, a 64-bit integer test with an error bound, and the float
  expression only when a sphere is within a few thousandths of a block of a plane (20 of ~50,000
  calls): ~2,580 → ~240 instructions per call. `make build/luxcube-frcheck` compares every result
  with ClassiCube's own function (0 mismatches in the benchmark flight).

Soft float is now 0.9 % of the flight's instructions (214 k per frame; mostly chunk meshing, which
only runs when chunks are rebuilt), the frame 24.28 M → 23.84 M instructions (−1.8 %, two runs
each); `compare-settled`-style views at 384×216 and 640×360 are byte-identical PNGs.

Renderer pass 2 (2026-12-08). Measured with `make qemu-views` (seven settled views, 20 frames each,
`tools/lc_views.lcs`; instructions of the main thread under QEMU, the same frames in every build)
and the benchmark flight (`make qemu-bench`); every step draws the same pictures:

| instructions per frame | 384×216 views | 640×360 views | flight 384×216 | flight 640×360 |
|---|---|---|---|---|
| before | 20.56 M | 36.99 M | 23.41 M | 43.52 M |
| after | 13.65 M (−33.6 %) | 24.04 M (−35.0 %) | 18.20 M (−22.3 %) | 30.62 M (−29.6 %) |

- **Occlusion culling** (`lc_gfx.c`, section "Occlusion culling"): the depth buffer summarised in
  8×8-pixel tiles (smallest 1/w of each; depth only grows during the 3D pass, so an old minimum is a
  lower bound, and tiles drawn into are only marked and taken again when a test needs them). A
  16-quad group box (projected corners) or a polygon (before its setup) whose largest 1/w, with a
  margin of 1/64 + 1024 for the rasterizer's rounding, is below every tile it can touch would fail
  the depth test at every pixel and is skipped. Views: 15.89 → 13.65 M at 384×216, 27.76 → 24.04 M
  at 640×360 (−14 %); about 1,000 of 2,600 polygons and 60 of 270 groups per frame are skipped.
  `LUXCUBE_OCCLUSION=0` off, `1` groups, `2` polygons, `3` both (default). With the second CPU
  only rows above its split are tested (QEMU, split fixed at row 190: 830 polygons skipped).
  `build/luxcube-occcheck` draws what it skips and compares: 0 changed pixels in the views and in
  the flight (384×216 and 640×360 on one CPU; 384×216 with the SCPU emulated at split row 190).
- **Row walkers with the span in place** (`lc_spans.h` `ROWS_WALK`, `LC_FUSED_ROWS`) for the
  textured, water, depth-only and map-edge spans: no call and no state reload per row (−4 to −5 %);
  a span whose every pixel fails the depth test is found by one depth scan before its two divides
  (`ROWS_SKIP_HIDDEN`, −2 %).
- **DSP ASE products**: 64-bit products as `mult` + `extr.w` (`MUL_SHR`: projection, `persp`,
  partial segments; −1.3 M at 384×216), `mult`/`msub` for polygon setup and face culling,
  `project` inlined, the 4-vertex loops of `draw_quad3d` unrolled (−0.4 M).
- **Water**: blending on halfword pairs (`blend_dsp`: `(s − d) << 7` × alpha as Q15 with
  `mulq_s.ph`; the same bytes as `blend()` for all 16.8 M (alpha, source, destination) cases under
  QEMU) and a specialised span for the map-edge water (`span_blendw`; on the SCPU still
  `span_generic`).
- **Present**: RGB565 packing with `ext`/`ins` (`lc_window.c`): 12.5 → 9.5 instructions per pixel.

Checks: `build/luxcube-hash` prints a hash of the 32-bit colour and depth buffers after every frame;
it is the same as the old renderer's in all 529 frames from the second view on (384×216, 640×360,
and with the SCPU emulated at a fixed split); the view PNGs, the laptop build's pictures and the
SCPU image built from `lc_spans.h` (`luxcube-scpu.bin`, no DSP code) are unchanged. Modelled
D-cache misses (`lc_fcount`, 32 KiB 4-way, prefetches not modelled): 108.6 k → 106.4 k lines per
frame at 384×216; spans 43 k → 31 k, vertex data 23 k → 20 k, new: 14 k for the tile minimums
(prefetched 8 lines at a time). Device fps not measured yet (no projector session). Estimate: at the
device's measured 1.64 ms per million instructions (standing, 384×216) the saving is ~11 ms of a
~37 ms frame, less in practice because memory stalls shrink less than instructions (misses −2 %);
on the device compare `LUXCUBE_OCCLUSION=0` and `3` in the benchmark.

Cave culling was tried on 2026-12-08 (Checchi-style face-connectivity search over chunks, made
conservative) and not kept: after the occlusion culling above it saves only 0.2-1.7 % of the main
thread, and ClassiCube's T-junction cracks let the full renderer show single pixels of deep chunks it
would drop. The patch and its measurements were kept outside the tree.

Split rendering with the second CPU (24KE, 594 MHz, our vfrt kernels): this CPU transforms and
sets up every polygon, draws the rows above a split row and hands the rest of the polygon over as
a record (the row walker's state at the split, plus the render state); the SCPU draws those rows
into its own colour/depth rows, which come back into the picture when the 3D pass ends. Both CPUs
run the same span code (`lc_spans.h`), so the picture is the same. Shared memory is the
framebuffer's unused tail (4 MiB allocated at boot, at most 450 KiB shown), mapped cached on both
sides; the caches are not coherent, so each side writes back before the other reads. Textures
are copied there at first use and kept up to date row by row (animations). The split follows the
load. The game uses the resident renderer automatically at the default 384×216 size. It checks
the ABI at job 0x303 and falls back immediately when a decoder owns the service or the installed
firmware has no renderer. It leaves the firmware in place when switching resolutions, closing,
or receiving a signal. `LUXCUBE_SCPU=0` forces one CPU and `=1` also tries other resolutions.
Measured on the SCPU, the
span loop runs at 0.58× the 74Kc's speed and does not slow the 74Kc down; uncached `/dev/mem`
reads from Linux manage only 22 MB/s (hence the framebuffer tail, not the vfrt app area).

Benchmark (`LUXCUBE_BENCH=1`, CPU 1008 MHz, fps averaged over the 20 s flight; "original" =
the build before the speed pass):

| build, layout | DDR 1066, sound on (2026-11-16) | DDR 1200, sound off (2026-11-17) |
|---|---|---|
| original, 288×216 | 22.3 (a second run: 24.4) | 25.3 |
| speed pass, classic 288×216 | 28.0 | 30.9 (3 runs: 29.8–32.1) |
| same without the DSP code | – | 27.8 |
| wide 320×180 | 26.5 | 27.5 |
| wide 384×216 (default) | 21.6–22.9 | 24.3 |
| wide 432×243 | 18.3 | 20.3 |
| wide 480×270 | 17.0 | 17.9 |
| wide 640×360 | 11.0 | 11.5 |
| classic 240×180 / 324×243 / 360×270 / 480×360 | 35.0 / 24.4 / 22.0 / 15.7 | – |

Profile at 288×216, DDR 1066 (`luxcube-prof`): 22.0 fps → 26.1 with prefetching → 27.5 with the
DSP code → 28.9 with group culling. Split rendering with the second CPU brought nothing (alternating
runs at 288×216, DDR 1200: off 32.1 / 29.8 / 29.7 fps, on 31.5 / 28.2 / 29.7); the balancer
settled at 23 of 216 rows on the SCPU and this CPU still waited 0.7 ms a frame for it. The 24KE
draws spans at 0.58× the 74Kc's speed, its jobs add latency at the end of the 3D pass, and this
CPU's own work (transform, setup, game) does not shrink. Accordingly the classic sizes use one CPU by default. At 384×216 a later muted alternating
20-second benchmark measured 22.82 / 23.95 fps on one CPU and 24.37 / 23.94 on two
(`scratchpad/silent-20261117/live-bench.log`). Those runs measured the split algorithm with
the standalone image; the new resident integration uses the same renderer. DDR 1333 was not
stable on this unit (kernel oopses), so there are no numbers for it.

## Memory

Heap peak (MIPS build, counted with wrapped `malloc`): 8.1 MB in the benchmark (world fully
meshed, no sounds), 10.7 MB in a play session with sounds. Plus 0.9 MB code, ~1 MB static data
actually touched (1.8 MB bss), stacks; expected RSS ~12–14 MB, plus `vf-play`. The world is
128×64×128 (1 MB of blocks). "Generate new level" accepts any size: 256×64×256 (4 MB blocks) is
fine, 512×64×512 (16 MB) will not fit.

## Benchmark (`LUXCUBE_BENCH=1`)

Generates a fixed world (seed 20261116, 128×64×128), flies a 20 s circle around it (flying +
noclip, 52 blocks up, looking at the centre, no fps cap) and prints, then exits:

```
luxcube: BENCH 128 x 64 x 128 world, N frames in 20000 ms: X fps average, slowest frame Y ms
luxcube: BENCH per frame: world update A ms, render B ms, present C ms (frame D ms)
luxcube: BENCH world generation G ms
luxcube: memory after benchmark: heap ... KiB now, ... KiB peak; RSS ... KiB, peak ... KiB
```
update = input, physics, ticks (everything before the 3D pass starts); render = 3D pass incl.
chunk meshing + HUD; present = RGB565 conversion, legend, cache write-back. `luxcube-prof` adds
`PROF` lines: ms per frame in each stage (clears, vertex conversion, transform/clip/project,
polygon setup + rows, spans by kind, 2D, present, cache flush) and counts (quads, quads skipped
by group culling, polygons, spans, pixels). With the second CPU: `SCPU per frame:` rows it drew,
records, time this CPU waited for it, texture bytes copied.

## Laptop tests

`luxcube-host` (x86-64) and `luxcube` under `qemu-mipsel` use a stand-in display (memory, PNG on
request; the MIPS build only with `LUXCUBE_SHOTS=dir` set, otherwise it opens `/dev/fb0`, also the
laptop's) and never open `/dev/input` (EVIOCGRAB would take the laptop's keyboard) unless
`LUXCUBE_INPUT=1`. `LUXCUBE_SCRIPT=file` drives the game; commands: `wait MS`, `frames N`,
`world`, `gen SEED`, `press/release/tap KEY [MS]` (remote keys UP DOWN LEFT RIGHT OK BACK MENU
INPUT PLAY VOLDN VOLUP MUTE — through the same code as evdev events), `kbd NAME [MS]`, `look`,
`pos`, `fly`, `shot NAME`, `probe TAG` (player, target block, menus), `memory`, `quit`. Scripts
and frames: `scratchpad/luxcube-test/` (`play.lcs`: walkthrough of every control; `compare.lcs`:
renderer vs `luxcube-host-softgpu`, ClassiCube's own float renderer). Other variables:
`LUXCUBE_SHOTS=dir`, `LUXCUBE_AUDIO_OUT=file.raw` (mix to a file), `LUXCUBE_SOUND=0`,
`LUXCUBE_TERMINAL=1` (terminal keys in stand-in mode), `LUXCUBE_NOSAVE=1`, `LUXCUBE_SCPU=emu`
(run the second CPU's jobs on this CPU: tests the record path on the laptop), `LUXCUBE_SCPU_SPLIT=row`
(fixed split), `LUXCUBE_LAYOUT`, `LUXCUBE_RES`.

The PS-button system panel processes the DualSense D-pad and left stick while the game clock is paused.
Taps move one row, holding a direction repeats after 400 ms, and Cross on Resume returns to the game.
The input regression replays Linux hat and button reports on host and QEMU/MIPS. Its scripts and traces
are in `scratchpad/silent-20261117/pad-test/`.

Comparing pictures between builds needs a world that does not change with time: ClassiCube
meshes chunks on a time budget, animates water by the clock and (singleplayer physics) grows
grass and moves water at random, so shots depend on how fast a build runs. Reference runs use
`compare-settled.lcs` (80 frames after each camera move), the texture pack without
`animations.png`, `singleplayerphysics=False` in `options.txt` and luxcube's
`options-default.txt`. That way every renderer change above gave 0 differing pixels under
`qemu-mipsel -cpu 74Kf` (the speed pass against the pre-speed-pass binary; split rendering,
emulated, at rows 54, 108, 160 and balanced, against one CPU). The x86 build is not a reference
for these views: it differs from the MIPS build in a few thousand pixels (integer overflow in
the fixed-point code behaves differently on a 64-bit host).

## Known limits

- View distance 32 (ClassiCube options); fps see Display.
- No fog (as in ClassiCube's software renderers): the horizon ends at the view distance.
- No music; no water/lava animation (CC_FPU_MODE_REDUCED: generated from float noise).
- Huge worlds from "Generate new level" can exhaust the ~25 MB available.
- Vertex colour is flat per quad (smooth lighting off by default, as in SoftGPU).
- `vf-play` runs for the whole session (writes silence when idle), like luxdoom; `LUXCUBE_SOUND=0`
  saves its CPU.
- Starting `luxcube` with no arguments opens ClassiCube's launcher (online servers, useless
  offline); the `classicube` script always passes a map or `--singleplayer`.

## Game controller (2026-11-16)

A USB controller (button and axis codes from `../luxpadmap.h`: luxpad's map file when there is
one, else the layout of the driver, hid-generic or hid-playstation) is ClassiCube gamepad 1 with its
own bindings, laid out like Minecraft on a console: left stick / D-pad walk, right stick looks
(quadratic, 220 deg/s at full tilt), cross jumps (and flies up), R2 breaks, L2 places, L1/R1
hotbar, triangle block picker, square picks the block in view, circle flies down (closes menus),
create toggles flying, options pauses, PS opens the system panel, the touchpad (held) shows the
legend (on hid-playstation the click arrives from the controller's separate "Touchpad" device,
which is read for that click only). In menus the stick / D-pad select (own key repeat), cross chooses, circle closes. The
legend shows the controller's glyphs (cross/circle/square/triangle) while the controller was used
last, the remote's after a remote key. Plugged in later: found by the 3 s rescan. Tested on the device.
