# luxanti — Luanti (Minetest) on the VF320, natively (2026-11-17)

[Luanti](https://www.luanti.org/) 5.18.0 (C++/Lua voxel engine, LGPL-2.1; tag `5.18.0`, commit
`e8f12bf1`) with [Minetest Game](https://github.com/luanti-org/minetest_game) (commit `9e895af6`),
both downloaded to `scratchpad/third_party/dl-luanti/`, plus a LuxMIPS platform layer in this
directory: an IrrlichtMt device and a **fixed-point software video driver**, remote/controller
input with the system panel, a sound mixer into `vf-play`, and memory/CPU work so that client
and built-in server fit the projector. Singleplayer, static soft-float MIPS binary; the engine is
offline. **More games** come from ContentDB through `luxcdb` (`../luxcdb`) and LuxMenu's
**Games › Luanti** (see "Games from ContentDB" below and `DESIGN-content.md`).

**Status (2026-12-08):** Luanti stays in the release as it is, but it is no longer being optimised:
the speed and memory work below ends here. Expect worlds to be slow on the 74Kc.

| file | what |
|---|---|
| `la_device.cpp` | IrrlichtMt device (replaces `irr/src/Irrlicht.cpp`: no SDL), cursor, pausable clock, clipboard |
| `la_driver.cpp` | video driver: CNullDriver + integer rasterizer (based on luxcube's `lc_gfx.c`), 2D, textures |
| `la_fb.cpp` | framebuffer mode + hardware scaler, legend bars, system panel drawing, PNG screenshots |
| `la_input.cpp` | remote, DualSense, USB keyboard/mouse, SSH terminal, system panel, test scripts |
| `la_sound.cpp` | Luanti `ISoundManager`: 8-voice integer mixer → `vf-play -`, pre-decoded PCM |
| `la_softfp.c` | faster IEEE single-precision soft-float (`__addsf3`, `__mulsf3`, compares, conversions) |
| `la_settings.cpp` | LuxMIPS default settings (applied after Luanti's own; `minetest.conf` still wins) |
| `la_bench.cpp` | `LUXANTI_BENCH`, heap accounting/profile, memory guard, fast exit |
| `la_keys.cpp` | SDL scancode tables (Luanti stores key bindings as scancodes) |
| `la_jpeg.cpp` | JPEG textures (libjpeg-turbo), reduced to 256 px while decoding |
| `patches/*.patch` | the few changes to Luanti itself (below), applied by the Makefile |
| `config/`, `compat/zip.h` | Luanti's generated headers; libzip stub (no content downloads offline) |
| `sources.mk` | the Luanti/IrrlichtMt sources compiled (from the x86 CMake build's compile commands) |
| `deps.sh` | zlib, zstd, SQLite, libpng, libjpeg-turbo, FreeType, LuaJIT 2.1 for MIPS soft-float (static) |
| `luxanti-run`, `luanti.app` | launcher (→ `/usr/local/bin/`; holds the content lock shared for the whole game) and app entry (→ `/usr/share/luxmips/apps/`) |
| `DESIGN-content.md` | the design of content downloads (luxcdb, the store in LuxMenu) and its studies |
| `game-mods/luxanti_tune` | added to Minetest Game: tighter Lua garbage collection |
| `tools/la_icount.c`, `la_profile.py` | QEMU plugin: MIPS instructions per frame, per thread and per function |
| `tools/heapprof.py`, `softfp_test.c`, `gen_builtin_files.py` | heap sites, soft-float check, build helper |
| `tools/test_run_range.sh` | `make run-test`: luxanti-run and the catalogue's `rangeNN` word |

## Build (laptop)

```sh
cd luxmips/src/luxanti
/usr/bin/make fetch     # Luanti 5.18.0, Minetest Game, library sources (checked), musl.cc toolchain via luxcube
/usr/bin/make           # deps (once), patches (once), -> luxanti: static soft-float MIPS32r2, ~12 MB stripped
/usr/bin/make check-softfloat   # FP ABI soft, 0 FPU instructions
/usr/bin/make dist      # dist/ + luxanti-dist.tar.gz: binary, launcher, app entry, share data (19 MB),
                        # luxcdb (built in ../luxcdb), its catalogue and CA bundle (/usr/share/luxcdb)
/usr/bin/make softfp-test N=1000000000   # la_softfp.c vs. the laptop's hardware float
```

`make dist` also decodes Minetest Game's Ogg sounds to raw PCM (ffmpeg), halves the few GUI images
larger than 64×64 (ImageMagick) and adds `luxanti_tune`.

Install: unpack `luxanti-dist.tar.gz` at `/` on the projector (only `/usr/local/bin/luxanti*`,
`/usr/local/bin/luxcdb`, `/usr/share/games/luxanti/`, `/usr/share/luxcdb/`,
`/usr/share/luxmips/apps/luanti.app`). Start: Games › Native › Luanti (one press: the world
`world`), Games › Luanti (every world, New world…, Get games…), or `luxanti-run`. Worlds,
`minetest.conf`, `debug.txt`, downloaded games: `/root/.local/share/luxanti`. The launcher starts
the world `world` (created on first start with Minetest Game (lite)) without Luanti's main menu
(`LUXANTI_WORLD=name` for another). Note: without the main menu, Luanti takes `creative_mode` and
`enable_damage` from `minetest.conf` / its defaults (survival), not from `world.mt`; only worlds
made by luxcdb (`luxcdb_mode` in `world.mt`) get their mode from `world.mt` (patch 0007).

## Controls

When launched from LuxMenu, MENU on the projector remote opens Quick Settings and INPUT opens Sources. BACK resumes the game. Choose Main under Sources to leave. Press PLAY in either drawer to send that drawer’s original MENU or INPUT button to the game. VOL and MUTE control the projector. The game's own bindings below also apply when run standalone.

| remote key | playing | a Luanti menu / inventory is open |
|---|---|---|
| ▲ ▼ | WALK mode: walk · LOOK mode: look up/down | move the pointer |
| ◀ ▶ | turn (slow for ¼ s, then faster) | move the pointer |
| INPUT | switch WALK ⇄ LOOK | – |
| OK | place / use (right button) | click |
| BACK | dig (left button, hold) | close |
| PLAY | jump | right click (split a stack) |
| VOL− / VOL+ | previous / next hotbar slot | scroll |
| MUTE | inventory | close the inventory |
| MENU (short) | Luanti's pause menu | close |
| MENU held 0.7 s, or MENU then INPUT | **system panel** (VOLUME, RESUME, EXIT GAME) | system panel |

Luanti has no keyboard/gamepad navigation in its menus, so the D-pad moves a pointer there (drawn
by the driver). Controller (DualSense; codes from `../luxpadmap.h`: luxpad's map file when there
is one, else the layout of the driver, hid-generic or hid-playstation): Luanti's own gamepad
bindings while playing
(left stick walk, right stick look, ✕ jump, ○ sneak, □ aux1, △ inventory, R2 dig, L2 place, L1/R1
hotbar, OPTIONS pause, D-pad ↑ zoom ↓ drop ← fly → screenshot); in menus the stick/D-pad move the
pointer, ✕ click, □ right click, ○ close, L1/R1 scroll; PS or touchpad: system panel (on
hid-playstation the touchpad click arrives from a separate device that is not read: PS only). USB
keyboard and mouse work as on a PC. SSH terminal: arrows, Enter = OK, Backspace = BACK, `m`
MENU, `i` INPUT, `p` PLAY, `-`/`+`, `0` MUTE, Esc, Ctrl-C quits.

System panel: the game is frozen (modal loop; the build wraps `clock_gettime`, so Luanti's client
*and* server threads see no time pass) and silent. EXIT GAME saves the world and leaves at once:
after the server has saved, the process ends without freeing anything (patch 0003).
Inside the PS panel, use the D-pad or left stick to select a row, move left or
right on VOLUME to adjust it, and press Cross on RESUME to return to play.
The panel reads each evdev report while the game clock is paused. Host and
MIPS regressions cover a complete tap in one poll and repeat on a held stick.

## How it works

**Renderer.** Luanti 5.18 only knows OpenGL drivers and GLSL shaders. The driver reports itself
as the NULL driver, so Luanti hands it plain base materials; patch 0003 maps every shader name to
one of the driver's own material types, so it knows the lighting model the shader would have
applied (nodes: light baked into the vertex colour, alpha = sunlight share, decoded with the
current day/night ratio; objects: × material colour × directional ambient; inventory, stars,
clouds). Everything per vertex and per pixel is integer: matrices and IEEE positions are turned
into 16.16 by shifting bits, transforms are `mult`/`madd`, quads are one polygon, light and fog
are flat per polygon, depth = 1/w, near-plane and guard-band clipping, perspective correction
every 16 pixels, or none for polygons whose depth hardly changes (most). On top of luxcube's
approach:

- back faces of node faces are rejected from the face normal and the camera position before any
  vertex is transformed (≈40 % of all quads);
- static index buffers get cached groups of 16 polygons with bounding boxes (in IrrlichtMt's
  hardware-buffer links): a group outside the frustum is skipped whole;
- map-block meshes are converted on their first draw to a 16-byte fixed-point vertex (Luanti's
  is 40 bytes of floats) and Luanti's float copy is freed;
- the sky's colour gradient is drawn as 4×4 flat cells interpolated in clip space.

**Fewer threads and Lua states.** Patch 0005: no SSCSM environment (a Lua state, a thread and a
round trip per client step for a preview feature), no async Lua worker until a mod queues a job,
no mapgen Lua environment unless a mod registered a mapgen script (none in Minetest Game), and the
2.5 MB packed copy of all registered items for those is not made.

**Soft float.** libgcc's soft-float is the generic C code, built for MIPS I (no `clz`). The
replacements in `la_softfp.c` are bit-exact (round to nearest even, subnormals, inf/NaN; 10⁹ random
pairs and all edge-case pairs checked against the laptop's FPU): `__mulsf3` 2.5× fewer
instructions; the worker threads' total −24 %.

**Memory.** See the measurements below; the changes: no CJK fallback font (DroidSansFallback has
28k glyphs → 1 MB of glyph slots per font instance), zstd with a window sized to the block (patch
0001: 6 MB of compression contexts → KB), the Lua environments above, compact meshes, no merged
mesh copies (`mesh_buffer_min_vertices = 0`), blocks only next to the player
(`max_block_send_distance = 1`, short unload timeouts, small emerge queues), SQLite cache 64 KiB,
texture pixels shared with Luanti's images instead of copied, halved GUI images, Lua GC pause
110 %. A **memory guard** thread saves and quits when the system is about to run out (MemAvailable
< 2.5 MB with little swap, or < 1.5 MB) and ends the process 20 s later if needed; the launcher
sets `oom_score_adj = 500`.

**Sound.** Luanti's sounds are Ogg Vorbis (float-heavy to decode): `make dist` decodes them to
raw mono S16 22050 Hz (`share/pcm`, 5.7 MB); `la_sound.cpp` maps a file on first use and mixes up
to 8 voices (positional: 1/distance gain and panning) quietly into `vf-play -`.

## Patches to Luanti (`patches/`)

| patch | why |
|---|---|
| `0001-zstd-small-window` | `ZSTD_CCtx_setPledgedSrcSize`: megabyte compression/decompression buffers per thread → tiny |
| `0002-luxmips-default-settings` | calls `luxanti_default_settings()` (la_settings.cpp) after Luanti's defaults |
| `0003-software-renderer-hooks` | shader name → material type; day/night ratio per frame; clouds off by default (`luxanti_clouds`); sound manager; save-and-exit without freeing |
| `0004-small-screen-formspecs` | fixed-size formspecs (the pause menu) locked to min(800×600, screen), else they are centred off a 288×216 screen |
| `0005-fewer-lua-environments` | SSCSM, async worker, mapgen Lua environment only when used |
| `0006-mesh-memory` | compact new map block meshes when they arrive, not only on their first draw; wield extrusion meshes only up to 64×64 |
| `0007-builtin-gc-world-mode-http-stub` | builtin Lua only (≈ 20 lines): `luxanti_tune`'s GC values (pause 110, step multiplier 300) in every Lua environment before any mod loads (downloaded games and mapgen environments too); a world with `luxcdb_mode` in `world.mt` gets its `creative_mode`/`enable_damage` (what the main menu would do); `core.request_http_api()` exists and returns nil (as for an untrusted mod: Asuna, Dreambuilder, Skyblock: Zero, Mogue load). The Makefile regenerates the builtin SHA-256 table from the patched files. |

## Games from ContentDB (luxcdb)

LuxMenu › Games › **Luanti** lists every world (OK plays it), **New world…** (game, mode, map
generator, name with the on-screen keyboard, Create & play) and **Get games…**: a store of the
games on ContentDB, sorted by how well they fit this projector (a catalogue of 64 games measured in
Study C: *Fits* ≤ +3.5 MB over Minetest Game (lite), *Tight* ≤ +8 MB or CPU-heavy, *Too big* —
installs only with OK held 2 s —, *Broken* on 5.18, *Untested*). Works with the IR remote, the
DualSense (✕ OK, ○ back, △ = PLAY: find / refresh, OPTIONS: the card's buttons), the phone remote
and a USB keyboard/mouse. The helper `luxcdb` (`../luxcdb`, its README) downloads over HTTPS from
`content.luanti.org` and `cdn.content.luanti.org` only (Mozilla roots, ChaCha20-Poly1305), checks
size and sha256 from the release record, unpacks with its own hardened zip reader and swaps the
game into `user/games/` atomically; it runs only while LuxMenu is in front and never during play.
Measured (MIPS build under qemu, real ContentDB): malloc peak 0.51 MB for the games list, 0.91 MB
for the whole Tutorial install (6 MB, 341 files); luxanti itself needs nothing more (+0 MB).
A review on 2026-11-23 found and fixed six problems. Images are reduced with 64-bit size checks and
limits (16384 px a side, 64 Mpx an image, 256 Mpx an install), and Pause or Cancel stops the
reduction. The install manifest is streamed to disk; with a 3.1 MB manifest the heap peak is
0.36 MB (qemu). Recovery no longer trashes a game copied by hand. A forged HTTP date can no longer move
the clock more than two years past the build. A 206 answer from the wrong offset restarts the
download. When luxcdb has not scanned yet, LuxMenu runs `luxcdb scan` itself (`../luxcdb/README.md`,
`DESIGN-content.md` 8.6, 8.7, 11.1).

## Games that need more than the defaults

Found with Extra Ordinance (Sumianvoice, release 32646) on 2026-12-07; a test world showed a
black screen under red error lines.

- **JPEG textures.** The build had no JPEG decoder ("Cannot create image from data of file
  polyhaven_*.jpg": the game's ground is thirteen 1024 px photographs). `la_jpeg.cpp` decodes
  JPEG with libjpeg-turbo and reduces it while decoding to at most 256 px a side (DCT scaling),
  writing 32-bit pixels straight into the image: 256 KiB a texture instead of 4 MiB. luxcdb's
  `cap256` only reduces PNG.
- **View range.** The default range is 20 nodes (Luanti's minimum, for speed). Extra Ordinance
  looks down at its player from 28 nodes away and sets a black fog colour: everything it draws
  lies beyond the end of the fog. A game like that gets the word `rangeNN` in the luxcdb
  catalogue's fixes column (`../luxcdb/catalog/overrides.tsv`, then `make catalog` there);
  `luxanti-run` reads the world's `luxcdb_game_key`, finds the word and exports
  `LUXANTI_RANGE=NN`, which `la_settings.cpp` uses as the default `viewing_range` (21..100;
  `minetest.conf` still wins). Checked by `make run-test`, also with BusyBox ash and awk.
- **What stays.** The game builds its whole 320 x 20 x 320 arena before a round starts, with 3D
  Perlin maps over every chunk. Under qemu-mipsel on the laptop (one host core per thread) the
  world appears 60-90 s after joining: about 31 G instructions in the Emerge thread, 52 % of
  them in the soft-float library (`__addsf3` 33.6 %, `__mulsf3` 12.5 %; `Noise::valueMap3D`,
  `Mapgen::lightSpread`). On the projector (one CPU for all threads; off-screen run with
  `LUXANTI_SHOTS`): loading 36 s (95 s before, with the failing pictures), 27 frames/s, heap 44
  MiB, and still no world 11.7 min after joining; the first active blocks were logged at 11.5 min.
  Server lag peaks 7-10 s meanwhile. Its `exord_mapgen_x/z` settings do not help (the game
  overwrites the size). Not playable there as it is; the engine-side lead is integer noise
  (`Noise::gradientMap3D`/`valueMap3D`) and giving the Emerge thread the CPU while no map
  block is drawn.

To look at a downloaded game without the projector: unpack its ContentDB zip into a run
directory's `games/`, link `builtin`, `textures` and `fonts` from the Luanti tree, write a
`world.mt` with its `gameid`, and run `build/mips/luxanti.unstripped --world W --go` under
`qemu-mipsel -cpu 24KEc` with `LUXANTI_BENCH=N LUXANTI_SHOTS=dir LUXANTI_SHOT_EVERY=frames`
(as `make qemu-bench` does for Minetest Game). The same three variables on the projector run a
game off-screen while the menu keeps the screen.

## Measurements

All on the fixed benchmark world (seed 20261116, creative, the camera turning 24°/s, frame cap
30 fps). `make qemu-bench` repeats the instruction counts. Patch 0007 (2026-11-23, full Minetest
Game without `luxanti_tune`): main thread 13.45 → 13.62 M instructions per frame, other threads
0.47 → 0.42 M, malloc heap at the start of the benchmark 14.0 / 16.2 → 14.1 / 16.5 MB (now / peak),
29.96 → 29.99 fps: within run-to-run noise; no builtin SHA-256 warning.

**Laptop, x86-64, upstream Luanti 5.18 with the NULL driver, upstream settings:** RSS 86 MB with
Minetest Game (130 MB with devtest); server Lua heap 3.4–3.7 MB; main thread ~0.4 ms per frame.
That is what had to fit into the ~20 MB the projector has free.

**MIPS instructions per frame** (qemu-mipsel, 24KEc = no FPU, `tools/la_icount.c`):

| build | main thread | other threads |
|---|---|---|
| upstream settings, NULL driver (nothing drawn) | 7.3 M (59 % soft-float) | 30.9 M |
| first software renderer | 44.9 M | ~30 M |
| + culling, groups, compact meshes, quads, send distance 2 | 22.3 M | 11 M |
| + send/generate distance 1, own soft-float | 13.9 M | 0.56 M |
| + affine spans (now) | **13.3 M** (update 1.47, render 11.06, present 0.78) | ~0.5 M |

The scene per frame: ~3200 polygons submitted, 1300 rejected by the normal test, 680 in groups
outside the view, ~1230 drawn (1030 of them affine), 7.5k vertices transformed, 135k pixels.

**Heap** (malloc, MIPS build under QEMU, after a 20–30 s run / peak; Lua's own heap is extra):

| step | heap now / peak |
|---|---|
| first MIPS build, upstream settings | 36.7 MB |
| no CJK fallback font, zstd pledged size | 25.6 MB |
| fewer Lua environments (patch 0005) | 24.9 MB |
| compact map meshes | 22.0 MB |
| send distance 1, SQLite cache 64 KiB | 16.2 / 19.3 MB |
| halved GUI images, shared texture pixels, small glyph pages | 15.9 / 17.3 MB |
| drop large zstd contexts, no SQLite lookaside, extrusion meshes ≤ 64, compact meshes on arrival | **13.0 / 14.3 MB** |
| the same with Minetest Game (lite) | **10.3 / 11.7 MB** (Lua heap 1.8 MB instead of 3.7) |

The remaining big items (lite): texture pixels 1.9 MB (820 images), map blocks 0.75 MB (client and
server copies), compact meshes 0.6 MB, glyph tables 0.55 MB, SQLite 0.46 MB, the node definitions
twice (server and client) 0.8 MB, item definitions 0.4 MB, colour + depth buffer 0.5 MB.

**On the projector** (74Kc at 1188 MHz). Valid so far: the first build with the NULL driver
(no picture) ran at 14.3 fps while the world was generating, RSS 13–14 MB plus 23 MB in swap. The
runs on 2026-11-16/17 night are not usable: DDR trials at 1333 MHz gave kernel oopses, and in the
00:49 run the server thread hung in an f2fs checkpoint (SQLite fsync), so no map arrived (heap
13.6 MB, 20.8 MB writable anonymous mappings with nothing loaded — the build before the
memory work of this README's last two table rows). **A measurement of the current build is still
to do**: `scratchpad/luanti-work/tools/sync.py dist` (changed files only), then
`session.py --bench 40 --env LUXANTI_SOUND=0` with `--game minetest` and `--game minetest_lite`,
under the device lock.

## Known limits

- **View distance: one map block (16 nodes) around the player** (`max_block_send_distance = 1`,
  `viewing_range = 20`, fog from half of it). Further would need several MB more on both sides.
- Picture: flat light and fog per polygon (no smooth lighting), no clouds, no shadows, no
  particles or minimap, opaque leaves, liquids not translucent, no mip-mapping; 288×216, scaled by
  the hardware.
- Singleplayer only; the engine stays offline (no server list, no main menu). Games come from
  ContentDB through luxcdb (games so far; mods and texture packs are the design's phase P2).
  Downloaded games are silent until their sounds are converted (phase P3).
- The default world `world` plays in survival mode: without the main menu `world.mt`'s
  `creative_mode` is not applied (it never was); worlds made by luxcdb carry their mode.
- No main menu: the launcher goes straight into the world (Luanti's menu needs more memory, and
  formspecs that fixed-size are clipped to the small screen anyway).
- Sound: effects only (Minetest Game has no music), mono, no Doppler; game sound off while the
  system is muted is up to `luxvol`.
- The full Minetest Game runs but leaves the least headroom; new worlds use **Minetest Game
  (lite)** (no stairs/slabs, farming, walls, panes, carts, boats, TNT, craft guide, binoculars,
  map, butterflies, fireflies, weather, ambient sounds, bones, dungeon loot, keys).
  `LUXANTI_GAME=minetest luxanti-run` (for a new world) or `gameid` in `world.mt` switches.
- `debug.txt` grows (Luanti's log); the world is saved every 60 s and on exit, without fsync
  (SQLite `synchronous = 0`): a power cut can lose the last minute.

## Next steps

1. 16-bit textures (ARGB1555/4444): −1 MB of texture pixels; RGB565 colour buffer written
   directly: −120 KB and no conversion in `la_present`.
2. Glyph tables only for the glyphs used (CGUITTFont keeps a slot for each of the font's ~2700).
3. One shared node/item definition manager for the built-in server and the client (−1.2 MB).
4. Rasterizer: span setup in MIPS DSP ASE (the 74Kc has it), sorting polygons by texture.
5. View distance 2 once the memory is there (≈ +2.5 MB with both caches, measured).
