# LuxMenu — the home menu of LuxMIPS (2026-11-16; performance and morph pass the same night)

The design is `docs/linux/ui/LUXMENU_DESIGN.md` (round 2, direction A "Prism"); its generator
`luxmips/tools/design/luxmenu_mock.py` is the source of truth for geometry, colours, type and the
soft light. This directory is the real program for the projector plus a host simulation that runs
the same code on a simulated framebuffer and video plane.

Runs on the projector (installed 2026-11-16) and in the host simulation. Everything moves at the
display's 60 Hz, paced by the display engine's own frame toggle.

- **Home** (Prism): five rays, the lit ray swings to the next destination (ease-out, 180 ms), a
  dynamic exit glint (`glint` + `glintcore` masks, tinted by the active spectrum colour) glides
  along the right lens rim following the active ray at 60 Hz, swells during the idle light pulse,
  and rides the lens during the Home ↔ Ambient morph (replacing the earlier static right-hand spot
  in the background still); the old label fades out and the new one in (220 ms, one sprite per box
  at a time), and once the ray has swung the fan's glow and colour pool dissolve on the plane
  (240 ms); status line (Wi-Fi name, address), clock and date (once the clock has been set), key
  legend. When a recently played game exists, `PLAY` on Home quick-resumes it directly.
- **Boot to Home (`S_INTRO`).** The early `57-luxmenu.sh --early` hook sets `/run/luxmenu.intro`, while `rcS` simultaneously dispatches `/etc/lux.d/20-net.sh` (Wi-Fi `8733bu` + `wpa_supplicant` + `udhcpc`) and `/etc/lux.d/15-vfrt.sh` (SCPU `vfrt`) in the background.
  By default (`intro_full = 1`), LuxMenu runs at real-time `SCHED_FIFO` priority 1 and plays its **60 Hz 2.7 s Prism OS boot animation from black** (matching `OmniBoot v7`'s `boot_fadeout.264` black hand-off plane): the white light beam grows from the left edge to the center lens (`0..550 ms`), the lens ignites (`450..900 ms`), the 5-band rainbow spectrum wipes left-to-right across the video plane (`800..1700 ms`, `soft_wipe`), `"lux mips"` (`introword`) and `"VF320"` (`introsub`) fade in (`1650..2550 ms`) alongside `intro-boot.wav`, and at `2700 ms` the center lens `(640, 262, r=74)` **flies and morphs** into Home's lens `(376, 352, r=74)` over `400 ms` using `soft_fold()` (real-time optical prism warp on the video plane + `morph_lens()` on the OSD, zero double-halo ghosting).
  If the user installs a custom OS boot animation at `/usr/share/luxmips/boot-custom.lxa` or `/mnt/vfboot/boot.lxa` (with optional `.wav`), `57-luxmenu.sh --early` plays it via `luxanim` and sets `LUXMENU_FAST_INTRO=1`, causing LuxMenu to perform a 600 ms direct dissolve into Home.
  Any key skips directly to the Home morph. Once Home is up, LuxMenu restores normal `SCHED_OTHER` scheduling and writes `/run/luxmenu.intro-done`.
  Run `make check-boot-intro check-boot-intro-mips` for the inherited frame, missing frame, interrupted handoff, chime and init timing checks.
- **At rest** (2026-11-17: the old "photon" dot hopping along the beam looked lazy): every
  15 s a swell of light runs along the beam into the lens, the lens fills and its halo glows, the
  light runs on along the lit ray and pools in its node (1.9 s, 60 Hz). (A breathing lens core
  between pulses was tried and dropped: it kept the CPU busy at rest.) Cast and HDMI: every 6 s light runs through the dashes from the device
  to the waiting lens as a swell and gathers there. Ambient after 5 min idle; its clock glides to
  the next of 12 places once a minute (1.2 s). The volume mark and notices fade in and out.
- **Pointer** (2026-11-17): the phone's touchpad and air mouse ("LuxRemote touchpad") or a
  USB mouse move a soft warm arrow (~28 px, dark edge, glow) that appears on motion and fades after
  4 s or when keys are used. Hovering focuses what is under it (Home destinations, Apps elements,
  Settings categories and rows, Media sources and files); left click = OK, right = BACK, wheel =
  up/down. Motion wakes Ambient. Not over the console or the Terminal app (other VTs/programs own
  the screen there). The air mouse's Laser mode draws a separate red dot instead (see "Control and
  front state").
- **Gamepads** (2026-11-17): a DualSense (hid-generic or hid-playstation) or any evdev pad
  drives the menu: D-pad and left stick (dead zone, repeat like the remote) = arrows, cross/SOUTH =
  OK, circle/EAST = BACK, PS/MODE = Home, Options/START = MENU, L1/R1 = up/down; the right stick
  moves the pointer. luxpad's `/var/lib/luxmips/pad-VVVV-PPPP.map` still wins (also `l1`, `r1`,
  `lx`, `ly`, `rx`, `ry`). Apps without `Pad=yes` (Games default to yes) get the pad as a remote
  through a uinput device "LuxPad remote" (the IR remote's key codes; in the Console OK = Enter,
  BACK = Esc); holding PS 1 s closes such an app. In games launched through LuxMenu, PS opens
  Quick Settings and circle returns to play. The game receives ordinary pad input once.
- **About's swarm** (Settings › About, OK five times in a row; after Dhvanil Patel's Swarm Rebuild,
  our own drawing): the page dissolves, seven cursors named after parts of the machine (74Kc,
  H.264, DSP, IR, Wi-Fi, 24KE, USB) come out of the lens, circle it, fan out and rebuild the page:
  a box dragged with a crosshair and a live W × H badge over a grey placeholder (the lens), a
  text box typed with an I-beam and a caret, the heading growing (the wordmark), a pen drawing the
  spectrum with anchors, a red guide the labels snap to, rows duplicated with red spacing marks, a
  selection with handles; then they flock and fly off (10 s, any key ends it). Its quiet clicks
  are one track (`egg.wav`, built by mkassets.py) played through vf-play, so luxvol decides.
- **Screen changes morph** (most screen changes, Ambient above all): the lens
  flies and resizes from one screen's place to the other's, old items leave and new ones arrive in
  a cascade around it, light paths grow from the screen edge (see Architecture). Home ↔ Cast, HDMI,
  Media, Apps, Settings, Ambient, and between those screens.
- **Background motion** moves amber and violet light across the menu. In full Settings the
  pools travel along the edges so the rows stay legible. During navigation the background follows the display clock; at rest it is updated 14 times a second (see "CPU at rest": the lights are slow and quantized, and every update at every refresh cost half of the CPU). Settings → Menu has independent switches for **Background motion**
  and **Screen transitions**.
- **Apps**: clean single-screen 3-rail layout (`Games`, `Phone & sound`, `System`) from
  `/usr/share/luxmips/apps/*.app` (installed apps only; proposals are not shown), light along the
  rail that runs to the focused element, halo on the plane, detail band; launching: the element
  blooms, then the app gets the screen and the remote, and gives them back. `Leave=hold-back` /
  `Leave=hold-menu` say how to leave an app. Entries whose `Needs=` file or program is missing show
  as dashed rings with the reason. All games are consolidated into a single **Games** (`@games`)
  entry on the top rail (keeping `APPS[]` intact for `app_by_id()` / remote control), and the raw
  `tty1` Console entry (`@console`) is hidden automatically whenever the universal **Terminal**
  (`luxterm`, supporting up to 4 SSH panes + QR + instant local root shell on `OK` or first USB
  keyboard keystroke + on-screen RU/EN keyboard) is installed.
- **Games Launcher (`S_GAMES`, `games.c`)**: unified two-column game hub with 9 categories
  (**All Games**, **Recent**, **Native**, **PlayStation**, **NES**, **SNES**, **GBA**, **Game Boy**,
  **Sega MD**) and a right-hand details & launch card. Scans native `Category=Games` `.app` files
  (`DOOM II`, `Luanti`, `ClassiCube`), PlayStation 1 titles (`/usr/local/bin/luxpsx`), and retro ROMs
  in `/root/roms/{psx,nes,snes,gba,gb,md}`, `/mnt/stick/roms/...`, `/mnt/stick/ROMs/...` and
  `/media/*/roms/...` launched through `/usr/local/bin/luxretro` and the 5 official MIPS32 74Kc
  soft-float libretro cores in `/usr/lib/luxretro/cores/` (`fceumm`, `snes9x2005`, `gpsp`,
  `gambatte`, `picodrive`; see `../luxretro/README.md`). Tracks recently played games in
  `/var/lib/luxmips/games-recent`, detects `resume.state` / `save.srm` / `card.srm` save data,
  offers inline `MENU` launch options (`Start mode: Resume / New game`, `Audio: On / Muted`,
  `Aspect: Auto / 4:3 / 16:9 Fill`), and supports RU/EN title search via `PLAY` (`EDIT_GAME_FIND`).
  The **Luanti** category (`luanti.c`, `luanti_ui.c`) lists worlds and the ContentDB store from
  luxcdb's TSV files (`../luxanti/DESIGN-content.md` 11). When those files are missing or older
  than the `games/` and `worlds/` folders, it runs `luxcdb scan` first. Without luxcdb it lists the
  built-in games and the world folders. `make check-luanti` (host) and `make check-luanti-mips`
  (also under qemu) run the scripted scenes into `scratchpad/luxmenu-luanti/`. The simulator logs
  each toast as `luxmenu-sim: say "…"`, and each `label` with the number of scene passes so far.
- **Settings (unified 7-category layout):** **Network** (Wi-Fi live status header, 5-row scrolling list, contextual actions, Phone QR), **Display** (brightness, contrast, saturation, white balance, vertical keystone, lamp power, and 7-colour panel test pattern), **Sound** (volume via `luxvol.h` with live audible check pop, mute, sound mode, bass, treble, menu clicks, speaker output), **Inputs** (HDMI input, HDMI sharpness, HDMI direct output, Network Cast, Cast buffer, installed Miracast/DLNA receivers), **Interface** (live **Language** picker with native endonyms, Ambient idle timer, screen transitions, background motion), **System** (two sections: **Start next time** via `vf-boot` + **Power** restart/power-off with 2 s OK hold), and **About** (live system telemetry + 5× `OK` Cursor Swarm). Every Settings page shares identical 56 px row rhythm, uniform grey hairline dividers, and `y + 20` lightpath alignment.
- **Tactile UI feedback & modern Volume HUD (`mksounds.py`, `sounds/`, `ui.c`, `disp_dev.c`):** Five synthesized 48 kHz stereo S16_LE acoustic clips under `/usr/share/luxmips/sounds/` (`nav.wav` 18 ms woodblock tick, `ok.wav` 44 ms warm chime, `back.wav` 38 ms reverse pop, `bump.wav` 48 ms dull bound/locked thud, and `vol.wav` 62 ms warm glass audition pop) give distinct quiet remote feedback for moving, confirming, backing out, hitting a bound or unavailable item, and live volume adjustment (rate-limited to 95 ms on key repeat; audible on volume steps even when Menu clicks are off). `VOL+`/`VOL−`/`MUTE` raise a frosted dark-glass Android 17 × macOS stadium capsule (`48..492 × 582..648`) with 60 Hz eased progress tween, adaptive amber-to-coral high-volume tint (`>25`), micro-tick track, vertical pill handle, speaker icon badge, and crisp tabular numeric/mute readout.
- **External open-source i18n (`i18n.h`, `i18n.c`, `mklang.py`, `lang/`):** Core menu strings live in plain UTF-8 `key = value` files under `/usr/share/luxmips/lang/<code>.lang` (26 languages included: all 23 factory VF320 firmware languages + Ukrainian, Traditional Chinese, and Turkish) with O(1) lookup, `en.lang` fallback, and atomic persistence in `/var/lib/luxmips/lang`. Non-base scripts (CJK, Arabic, Thai, Greek, Vietnamese, Polish, Romanian, Turkish) compile via `make langs` (`python3 mklang.py`) into compact LZ4 LMD2 `.lxf` overlay packs loaded on demand (only `_names.lxf` — covering `r24`, `s22b`, and `i18sb` for the Language Picker and bottom `help()` bar — plus the active language's `.lxf` reside in RAM). Arabic is shaped and visually reordered in pure integer C (`gfx.c`), Thai combining marks render natively via `ImageFont.Layout.BASIC`, and adaptive title/hint/row layout guards prevent text overflow across all 26 locales. The Games hub (`ui/games_hub.c`, `games.c`), the Luanti store (`luanti_ui.c`, `luanti.c`), Wi-Fi notices (`wifi.c`), dates (`date.*` patterns with `{w} {d} {m} {M} {y}`, `sys.c` `date_text()`) and the on-screen keyboard's words (`kb.*`, looked up through `kb_text()`: LuxMenu answers with `I()`, luxterm with `luxi18n.h` on LuxMenu's catalog) are in the catalog too. `.app` entries carry `Name[<code>]=`/`Comment[<code>]=` for every language (exact code, else its base language, else English); `mklang.py` also takes the glyphs of every `.app` text in the tree, so run it again after `.app` texts change. The CJK packs are the large ones (2026-12-05: zh-TW 2.1 MB file / 5.3 MB unpacked in RAM, zh-CN 2.0/5.2, ja 1.4/3.9, ko 0.8/3.2; `i18n.c` accepts packs up to 4 MiB). To add a language, copy `lang/en.lang` to `lang/<bcp47>.lang`, set `@code`/`@name`/`@rtl`/`@order`, run `python3 mklang.py`, and drop the generated `.lang` (and optional `.lxf`) into `/usr/share/luxmips/lang/` — no C edits needed.
- **Settings › Wi-Fi** shows a unified status header (connection dot, SSID, 4-bar signal meter,
  IP address and live scan/operation state) above a 5-row scrolling network list sorted by
  connected → saved → signal strength, using the standard 60 Hz sliding focus highlight. Opening the
  Wi-Fi category triggers a background scan automatically without blocking navigation; `PLAY`
  rescans at any time. Selecting a new WPA2/WPA3-SAE network opens the password keyboard directly;
  selecting a connected, saved or open network opens a contextual action sheet (**Connect**,
  **Disconnect**, **Change password** with safe rollback on wrong key, **Forget network**, and
  **Network details & Phone QR**). After association, the menu saves the profile and asks the
  running DHCP client to renew. To exercise all 12 paths locally (host + MIPS), build `luxmenu-sim`
  and `luxmenu-sim-mips` and run `python3 sim/test_wifi.py` and `python3 sim/test_wifi.py --qemu`.
- **Network details & Phone QR** pairs the phone remote: the QR is `http://luxmips.local/#t=TOKEN`
  with the token from the single line of `/run/luxremote.url` (22 characters of `[A-Za-z0-9_-]`;
  the port-80 landing page hands it on to the remote on port 8320). The file is looked at with one
  `stat()` a second while the screen is shown and read again when it was replaced. The token is
  never drawn as text or logged: the line under the code stays the plain address. No file (the
  remote is off) or no valid token: the plain address in the code, as before. While the file
  exists, holding OK for 2 s (the hold ring of the System rows) runs `luxremote --rotate` in the
  background: every phone is unpaired and the code is new; a short OK rescans and BACK returns as
  before. `make check-pairing` tests this in the simulator with a stub `luxremote`.
- The same on-screen keyboard serves Wi-Fi passwords and Media filename search.
  Navigate with the D-pad and OK or point and click. The bottom row switches case,
  punctuation and English/Russian layouts, moves the insertion cursor, inserts a space,
  deletes the previous character and submits the field. Play also submits and Back cancels.
  Passwords show only the character just inserted, for two seconds.
- **Cast** shows the receiver state, a pairing QR and the phone address. ScreenStream Local MJPEG
  and RTSP Server/H.264 use the same phone form. Apps › Phone & sound contains the DLNA video
  renderer and Miracast over the existing network. Open AirPlay here or through Apps to reach the
  same Cast waiting screen. It displays one four-digit code for mirroring, music and classic video.
  Restarting LuxMenu closes the receiver that owned this screen and releases its network ports.
  The code stays visible while the receiver is open. A short Back leaves the waiting view, denies a pending MP4,
  or stops an active stream. An open waiting view stays discoverable until you leave it.
- Selecting **HDMI** on Home or under Settings › Inputs opens the connected source directly.
  If the cable is absent, the menu waits for a source. After the viewer exits, OK retries
  the connection. The tested video mode is 1280 × 720 at 60 Hz. Hold Back to leave the viewer.
  **Settings › Inputs › HDMI direct output** skips the projector's row flip for HDMI sources
  that already reflect their output vertically. The default is Off. Turn it off again for
  a source with ordinary orientation. The menu saves the choice for the next HDMI session.
  **HDMI sharpness** has 11 grades, 0–10. Left and Right change the grade for the next
  HDMI session. OK restores the neutral factory grade 5.
  `make check-hdmi` runs the HDMI routes in both display modes; `make check-settings` runs the
  Settings routes with their saved values on the host and as a 74Kf under `qemu-mipsel-static`.
- **Media**: Videos / Music / Photos / Folders on `/mnt/stick` (the stick is mounted whole and holds
  a Debian tree: its system folders are skipped) and `/media/*`; paged lists, middle ellipsis that
  keeps the extension, preview pane with facts; also `/root/media`. OK on an MP4/M4V/MOV plays it
  with `/usr/local/bin/luxplay` (hardware H.264 + AAC on the video plane), run like an app.
  In the category list, Play opens Find. Enter part of a filename and select Find to jump to
  the first match in that category. English and Russian searches are case-insensitive.
  In Photos, OK opens a baseline JPEG, PNG or BMP. Left/right change pictures, OK or Play
  toggles a three-second slideshow, and Back returns to the selected file. A damaged image
  leaves the browser on that entry. The golden-port decoder caps input files at 8 MiB,
  downsamples JPEG and limits PNG/BMP to 2,073,600 pixels. The same decoder serves the menu
  and the golden-port test UI. The build uses the SDK's LVGL decoder sources by default.
  A checkout of the public LVGL tag `v8.3.1` works via `make LVGL=/path/to/lvgl`.
  For a synthetic USB test, build `luxmenu-sim` and `luxmenu-sim-mips`, then run
  `python3 sim/test_photos.py /tmp/luxmenu-photo-test` from this directory.
- The remote Source key opens the right-hand Main / HDMI / Wireless selector.
  Settings opens the full settings screen from Home and a right-hand panel inside an app or menu.
  The panel provides lamp and image brightness, contrast, saturation, HDMI sharpness, white balance,
  sound mode, bass, treble and a link to the full settings. In a game, the foreground
  process pauses while the settings are open. Back from the category list restores its
  framebuffer and resumes the same process. Holding Back for one second returns directly to the
  game from any Settings category. The volume indicator stays up until its timeout. HDMI keeps
  capturing while the menus are open.
  `make check-app-settings check-app-settings-mips` exercises these routes on the host and in
  MIPS emulation with a real child process and simulated graphics.
  VOL+/VOL−/MUTE adjust the separate volume indicator.
- Remote (rc-vf320), USB keyboards (arrows, Enter, Esc/Backspace, Home) and gamepads (DualSense via
  hid-generic: D-pad with software repeat, cross OK, circle back, options menu, PS home; codes from
  luxpad's map file when it exists). All devices are grabbed while the menu is in front.

## Files

| File | What |
|---|---|
| `lm.h` | shared declarations, palette, fixed point (`F()` = 1/16 px, folded at compile time) |
| `gfx.c` | crisp layer: record/diff/draw, dirty rectangles, primitives (AA capsules, gradient line, rings, arcs, rounded boxes, masks, sprites, plates), text with kerning, tabular figures, ink alignment, middle ellipsis (`t_fit()`: source and destination must be different buffers, or the result is empty) |
| `soft.c` | soft layer: stills + additive patches, time-based dissolves on the changed spans, the ember drift (DSP ASE), the plane writer with per-row needed spans; graphics-only: diff bands, integer 2x scaler + BT.601 conversion with ordered dither |
| `assets.c` | `luxmenu.dat` loader, LZ4 block decoder, MED-predicted stills decoded row by row into a cache of all twelve (prefetched in idle time) |
| `disp_dev.c` | device: `/dev/fb0` (cached mmap + cacheflush), own VT in `KD_GRAPHICS` + `VT_PROCESS`, video plane via `/dev/mem` and `../luxcast/vplane.h`, crash handler |
| `disp_common.c` | dirty rectangles to the framebuffer bottom-up, premultiplied → straight alpha, transparent-tile skip, plane tiling |
| `disp_sim.c` | host: RAM framebuffer + RAM plane with the same layouts, the engine's blend for screenshots (PNG; PPM in the MIPS build) |
| `input_dev.c` / `input_sim.c` | evdev (grab, inotify hot-plug, pad map) / scripted keys with rc-core-like repeats |
| `sys.c` | live facts: clock, wpa_supplicant control socket, getifaddrs, `/proc`, `/etc/os-release`, `vf-boot status` |
| `apps.c` | `.app` entries, rails, launching (with the hold-BACK watchdog for apps that do not read the remote), media scan |
| `ui.c`, `ui/*.c` | every screen, ported line by line from the generator, and the navigation. `ui.c` holds the shared state and the public `ui_*` calls and includes the parts in `ui/` in a fixed order (one translation unit, so static helpers stay inlinable): `shared` (captions, lenses, tweens, header, hints, sounds, volume HUD, overlays), `home`, `intro`, `cast` (+ HDMI), `apps`, `settings` (pages), `about` (+ easter egg), `wifi` (+ pairing), `settings_scene`, `media`, `games_hub`, `ambient` (+ test pattern, source drawer, quick panel), `timer`, `sysmon`, `lens`, `firstrun`, `youtube`, `scenes`, `pointer`, `laser`, `frame` (`ui_frame()`), `nav` (going to screens, console hand-over, power, OK holds), `keys` (`ui_key()` as layers, then per screen; Settings pages), `tick` (`ui_tick()`, `tick()` in named steps). Split 2026-12-05: the stripped `luxmenud` stayed byte-identical; open `ui.c` in an editor for diagnostics (`ui/.clangd` silences the parts) |
| `main.c` | device loop (60 Hz pacing), `/etc/luxmenu.conf`, `--bench` (per-phase frame times), `--play-test`; the simulation's script runner, stats and stale-pixel checks (framebuffer and plane) |
| `mkassets.py` | builds `luxmenu.dat` from the design generator |
| `install/` | `luxmenu` launcher, `57-luxmenu.sh` init drop-in, `luxmenu.conf` example |
| `apps/` | `console.app` (Console), `timer.app`, `sysmon.app` (the menu's own screens); `apps-removed/luxpad.app`: the Controller entry, taken out of the menu (2026-11-17; `luxpad` and its map file stay, games and the menu read the map) |
| `sim/` | `run.sh` (everything), `mkroot.sh` (simulated projector file system), `screens.txt` (the key script), `compare.py`, `sheet.py` |

## Architecture

**Soft below, crisp above** (design section 2), with a compositor that has two modes:

- **plane** (default; verified on the device 2026-11-16: per-pixel alpha blends over the plane,
  straight, not premultiplied): the soft picture is a 640x360 YCbCr 4:2:0 frame on the display
  engine's video plane, scaled to 1280x720 by the hardware; the crisp layer is the 1280x720 ARGB
  graphics layer, transparent where empty. Erasing is writing zeros.
- **graphics-only** (`mode=graphics` or `-g`; also automatic when `/dev/mem` fails): the plane stays
  off; erasing a dirty rectangle re-creates the soft picture there in software (bilinear 2x luma, 4x
  chroma, BT.601, Bayer dither), so the glow changes in one step (design section 13).

**Drawing is a display list diff.** Each screen is one function that draws everything from the
state. Every frame it runs twice: in *record* mode each primitive only stores its bounding box and a
hash of its parameters (light paths: one record per segment); the sorted list is compared with the
previous frame's, and items that appeared, vanished or changed become dirty rectangles. These are
kept disjoint: neighbours merge when their union wastes little, otherwise an overlap is cut out of
the new rectangle (a moving bend's tall box no longer widens a whole band; the largest morph
frames got ~40 % smaller). In *draw* mode the dirty rectangles are erased and every primitive touching one is drawn
clipped to it, into a RAM canvas (premultiplied ARGB). Only the dirty rectangles are copied to the
framebuffer (rows bottom-up: the panel is upside down), converted to straight alpha on the plane
path; 16x16 tiles that are transparent before and after are skipped. Nothing keeps track of what was
drawn where, so nothing can be forgotten: the host check (`--verify`) compares the framebuffer, and the plane, with
a full redraw after every screenshot and has found no stale pixel.

**Integer only.** No float anywhere in LuxMenu's code (the 74Kc has no FPU); `make fpu-check`
disassembles the objects and fails on any FPU instruction or soft-float helper (it caught one in
`--bench` during development). Lines are anti-aliased capsules with 16.16 unit vectors and 64-bit
products, rings use integer square roots on the annulus only, arcs an integer atan.

**Frame pacing.** The 74Kc runs at 1008 MHz and the SoC is bound by memory
traffic: a frame's cost is mostly bytes moved, not instructions. What keeps frames inside a refresh:

- *Pacing & vsync-locked presentation.* The fb driver's `FBIO_WAITFORVSYNC` only times out (its
  vblank comes from the disabled AVP core), so `disp_dev.c` sets `PR_SET_TIMERSLACK=1` and paces
  against the display engine's live scanline counter (`VOUT+0x008[27:16]`, `vtotal=760`) and frame
  toggle (`VOUT+0x004` bit 19 at `line=1`; DE latches `vp_flip` at `line=17`, active scanout starts
  at `line=21`, period `15,661 µs` / `63.85 Hz`). While animating in plane mode, `fb0` updates are
  deferred to `line=1` (`disp_defer_present` / `disp_flush_present`) so the ARGB layer and video
  plane latch on the same refresh without 1-frame phase lag or mid-screen tearing. All motion uses
  monotonic microsecond timestamps (`frame_us()` locked to the vsync edge) and 12-bit (`0..4096`)
  phase precision; PQ/keystone register writes flush in vblank at `line=1`, `sound.c` defers F2FS
  `fsync()` by 500 ms during adjustments, and `sys.c` polls `wpa_supplicant` on a background thread.
  `frame_us()` is 32 bits and wraps every 71.6 minutes, so a signed elapsed time is valid for only
  35.8: anything that can rest on screen (a focus tween, Home's ray) latches "arrived" instead of
  timing it again.
- *Only what changed.* The crisp record/diff pass is skipped on frames where only the soft layer
  moves. A 16x16 tile map says which canvas tiles may hold pixels: erase and present never read or
  clear empty tiles; premultiplied→straight conversion uses a 1 KiB `recip[256]` table (replacing
  a 64 KiB LUT that thrashed the 74Kc's 32 KiB L1 D-cache) in row-major order, and whole framebuffer
  cache lines are claimed with `pref 30` on tile-aligned destinations. The VF320 has 32-byte cache
  lines. A heap framebuffer can start 8 bytes into a line. Issuing this hint for such a destination
  may discard the preceding tile's last two pixels. The native MIPS simulator showed stripes
  at precisely x mod 16 = 14 and 15 on a flat blue image. The projector's mapped framebuffer
  passed a full uniform-region check across JPEG, PNG and BMP. The unaligned path now uses
  ordinary stores. With the corrected build, all seven photo and navigation frames on the
  native MIPS simulator matched their full redraws. `make check-present` exercises all
  16 pixel alignments and every channel/alpha pair.
- *Transitions.* Home ↔ Ambient folds the background at `160×90` with 4-bit bilinear sampling and
  12.4 fixed-point knots (bottom-aligned rows `3, 7, ..., h-1` to match hardware vertical init
  phase 0), while Home ↔ Settings dissolves at `320×180` with anti-aliased vertical-pair
  `half_sample()` and live 64 Hz ember-style blending (`drift_half_apply`), promoting to `640×360`
  on the first idle frame (`settle_full`) so landing frames never spike. `disp_plane_on()` uses
  pure atomic `vplane.h:vp_show()` (`0x100=0, 0x104=0, 0x108=0, 0x10c=0x1800003f`) with no manual
  phase overrides. Single-screen Home and Apps halo dissolves stay at native `640×360` (SWAR
  `fade_words` spans, interleaved rows, zero `vp_show()` resolution switching). Full Settings keeps
  `320×180` ember drift (~2.1 ms) so background motion and focus/slider animations run together at
  ~60+ Hz. Reversing a transition keeps its phase and focus. With transitions disabled the prepared
  canvas and matching background are submitted together.
- *Backgrounds.* The menu warms each regular still once after startup or returning from an app.
  The boot intro has its own assets. A normal restart does not decode them into the menu cache.

**Video plane.** Three pages hold tiled Y and CbCr. The writer excludes the submitted page and
the page from which the controller is fetching each component. The display latches the next
address and scaler settings together. With full-size plates the writer tracks changed macroblocks
for each page. Home and Ambient use a smaller sample grid for the defocused light in motion.
The display scaler reconstructs that plate while the separate ARGB layer draws the text,
lens, nodes and sharp ray at 1280×720. Both endpoints use the full 640×360 source plate.
Short dissolves use packed 320×180 samples. Interrupting one recovers its current mix before
the next target replaces it.

**Ember drift.** Three gaussian lights follow slowly changing paths, sampled to an eighth of a
source pixel. Settings moves these lights towards the edges. The light field is cached while
a page transition is running. At rest the field is updated `DRIFT_REST_MS` (62 ms) after the
previous update has been written, about 14 times a second, by a plain timed sleep: a page that
is flipped to needs no display edge (`soft_drift_due()` never asks for one). `drift_ms=` in
`luxmenu.conf` changes the period. See "CPU at rest" for why this is not seen and what it saves,
and for the second CPU, which can write these pages instead of the 74Kc.

**Morph transitions** (ui.c, gfx.c). The lens is the one element every screen has. During a
screen change (`TR_OUT` 140 ms + `TR_IN` 260 ms) it flies from the old screen's position, radius
and brightness to the new one's, with its beam, ease in and out; the old screen's items fade out
in the order of their distance from where the lens started, on most pages the soft picture switches when the
crisp layer is empty, the new screen's items fade in spreading out from where the lens lands (an
item leaves in one or two in-between frames and arrives in two or three: the shorter the fade, the
fewer items are in flight in one frame); light paths grow from the screen edge, the header's accent
line out of the lens.
The cascade is applied inside every primitive (an alpha factor from the item's distance and the
time), so no screen needed changes and only the band of items whose alpha moves is redrawn each
frame. Light that travels (the pulses at rest) is `g_swell`: a line whose alpha is a soft hump
moving along it, recorded in 16 pieces of which only those the hump reaches are redrawn.

Home → Ambient follows a separate 680 ms optical prism morph. Back from Home or the idle timer starts
it. Home's five coloured rays project cleanly past the right edge (`786 → 1560 px`), compress angularly
through a focused prism waist while tilting upward (`0.000 → −0.135`), lock 1-to-1 with Ambient's five
spectrum bands (`soft_fold()` per-column linear warp, column-major L1-resident `160×90` quarter grids on
hardware), and bloom into the resting Ambient rainbow while the lens glides to the lower-left corner.
The active ray's sharp core dissolves ahead of its widening halo and the five menu nodes clear swiftly
with the Home labels. The time and date sweep rightward and below the descending lens before rising into
the open sky above the beam, using the two existing font sizes. A wake key reverses smoothly from the
current pose. During the return, opening another page carries through to the requested destination.
Ambient keeps the projector on with its clock visible. Power actions remain in Settings → Power.

Run `make luxmenu-sim luxmenu-sim-mips`, then
`python3 sim/test_ambient.py /tmp/luxmenu-ambient --mips` to compare the native and MIPS
renderers with motion enabled and disabled, including the idle timer and a mid-transition wake.
The [original transition](../../../scratchpad/menu-ambient-20261120/before.png) and
[updated transition](../../../scratchpad/menu-ambient-20261120/after.png) show equivalent
remote input and capture times. On the installed VF320 build the sampler resolved six
intermediate positions in each direction. In full Settings, 11,575 of 14,400 sampled
background pixels changed between captures. [Device frames and measurements](../../../scratchpad/menu-ambient-20261120/deploy/publish-c2f28f4b195e/analysis.txt)
· [Installed build and backup](../../../scratchpad/menu-ambient-20261120/deploy/publish-c2f28f4b195e/receipt.log)
Inside screens, the Settings and Media focus light (row line, bend, plate) slides between rows
and categories, the Apps rail's light runs along to the newly focused element, and launching an
app blooms its element first. Not used (unverified on the device, so not risked): the graphics
layer's global alpha (`0x308`; its DMA header may switch per-pixel alpha off) and animating the
plane's window registers.

**Text at rest costs nothing.** A text's advance, ink and box are cached per font, flags and
string (256 entries); the record pass and texts outside the dirty rectangles never lay glyphs out.

**Virtual terminals.** The menu opens the first free VT (usually tty2) in `KD_GRAPHICS` and
`VT_PROCESS` mode and switches to it. The root console stays on tty1 behind it, untouched. Apps that
set modes on `/dev/tty1` themselves (luxdoom) only touch the background VT, so nothing of
the console flashes when they end. Console app = switch to tty1 (plane off first: the console's
background is transparent); back = INPUT on the remote (or PS on a pad), or `luxmenu` typed in the
shell (`chvt` to the menu's VT). Without a VT of its own the menu falls back to drawing over tty1 in
`KD_GRAPHICS` (`LUXMENU_NO_VT=1` forces that).

**Launching an app**: the element blooms (200 ms), notice "Starting …", the canvas, scratch mask
and decoded stills are freed (~8.5 MiB back to the system while the app runs), plane off,
framebuffer cleared, grabs released; `/bin/sh -c Exec` in its own session (stdout/stderr to
`/run/luxmenu-app.log`), wait; then the 1280x720x32 mode is restored if the app changed it,
everything is taken back and redrawn. If the app ends with an error within 5 s, its last log line
is shown as a notice (e.g. a game whose data file went missing). Apps without
`Remote=yes` are ended when BACK is held for 1 s (SIGTERM to the process group, SIGKILL after
2 s). While a game runs, the physical remote opens Quick Settings with MENU and Sources with
INPUT. BACK closes the drawer and resumes the game. To exit, select Main in Sources. To send
the game's original MENU or INPUT action, press PLAY in the corresponding drawer.
Since 2026-12-05 the drawers and the volume mark over an app are drawn on the display engine's second
graphics layer at 1280x720 (`disp_dev.c`, `osd_*`): sharp in any app mode, and a running app cannot
draw over them. `LUXMENU_NO_OSD_LAYER=1` in the menu's environment selects the old way (patches in the
app's own framebuffer).
`Leave=hold-back` shows "Hold BACK for a second to leave it". **Media playback** is launched the same way: OK on an
MP4/M4V/MOV runs `luxplay FILE` (Remote=yes: luxplay reads the remote itself without grabbing it,
OK/PLAY pause, LEFT/RIGHT ±10 s and BACK stops playback). If the player stops responding,
hold BACK for one second. LuxMenu gives it another two seconds to exit before ending its process group. `luxmenud --play-test` plays the first playable video and returns (tested
on the projector with `/root/media/avsync720.mp4`: 27.5 s, back in the menu, foreground).

Full Settings keeps polling the status line while an app runs. Its sound collector waits only
for the recorded intro, click and Easter egg processes. The foreground supervisor owns the
app's exit status and reclaims the display if the child is already gone. The regression covers
a child exiting during the HDMI Settings tick on both the host and MIPS emulation.

Opening Settings → System reads the USB boot options in the background. Back and Home remain
available during this read. A helper has ten seconds to finish, including when it keeps writing,
closes both output descriptors or leaves a child holding the output pipe open. Revisiting System
retries a failed read. An explicit change to the next boot choice still waits for the helper to
report its result. When Home and launch requests arrive while an app is shutting down, the last
request selects the next screen.

**Control and front state** (for the phone remote; 2026-11-17: apps could hang in the background
and the phone could not leave them). luxmenud is the one app supervisor:

- `/run/luxmenu.front` is replaced atomically (`.tmp` + rename) on every change, `key=value` lines:
  `state=menu|app|console|other` (`other` = another program's VT is in front); with `state=app`
  also `name=` (the entry's Name), `id=` (the .app basename without `.app`), `pid=` (the app's
  process group leader) and `since=` (unix time).
- `/run/luxmenu.ctl` is a FIFO (0600, root; re-created when missing), one command per line:
  `launch <id>` (as if chosen in Apps; if an app runs, it is ended first), `close` (end the front
  app: SIGTERM to its process group, SIGKILL after 2 s, then Home), `home` (the same, or just Home;
  from the Console app too). Unknown lines are ignored. Example: `echo close > /run/luxmenu.ctl`.
- **The phone's laser dot and Center** (luxremote's air mouse, 2026-11-23), in the same FIFO:
  `laser X Y` (X and Y 0..10000 of the picture: a red dot, the core 5 px, a light rim and a red
  glint, drawn last on every screen and the photo viewer, fading in over 80 ms), `laser off` (fades
  out over 200 ms; with no line for 600 ms it is gone anyway), `pointer center` (the pointer to
  (640, 360), shown, and what is under it hovered, as after a move). The dot is not the pointer:
  no hover, focus or click; it keeps Ambient from starting but does not wake it; it is ignored while
  an app or the console has the screen. These lines come up to 60 a second, so main.c hands them to
  `ui_laser_ctl()` before anything else: `ui_ctl()` clears `on_console` on every line, and the
  supervisor of a running app ignores them. In the simulation: `ctl LINE` in the script;
  `make check-laser` (sim/test_laser.py) checks the dot's place on Home and over the photo viewer,
  its time-out, Center and the stale-pixel verify in both compositor modes.
- During a managed game, press INPUT on the IR remote, choose Main and press OK to leave the game.

## Memory

Physical memory for the plane (`/dev/mem`, `O_SYNC`, from `disp.h`), inside the free window
0x04B00000-0x04C7FFFF:

| Offset | Size | Content |
|---|---|---|
| 0x000000 | 1 792 B | scaler coefficient table (`vplane_coef.h`, register 0x1e4) |
| 0x001000 | 245 760 B | frame 0, tiled Y (640x360, 40 macroblocks x 12 tile rows) |
| 0x03D000 | 122 880 B | frame 0, tiled CbCr |
| 0x05B000 | 245 760 B | frame 1, tiled Y |
| 0x097000 | 122 880 B | frame 1, tiled CbCr |

Frame 2 follows at offset 0x0B5000 with chroma at 0x0F1000. All three pages are inside
the 1.5 MiB plane reservation. Because the bootloader leaves the unused DE VC HD→SD
writeback (`0x18809000`, target `0x04BB8000`) active, `disp_open()` and `disp_reclaim()`
disable VC via its hold/disable/release sequence before using page 2, falling back to two
pages below `0x04BB5000` if VC cannot be stopped. The ARGB framebuffer has a separate reservation.

The system swaps (zram, then the stick); an idle menu was seen with 7.6 MiB in swap, so the first
key after a long idle waits for those pages. `lock=1` keeps it in RAM while it is in front
(`mlockall`, VmLck 13.8 MiB with the binary; unlocked for an app and behind another VT). It is off
by default because RAM is tight and programs started over SSH while the menu is shown would not
get those 14 MiB.

RAM (measured on the device, VmRSS): about 10 MiB while the menu is in front (assets 2.3 MiB,
decoded stills 4.1 MiB, canvas 3.5 MiB, scratch 0.9 MiB, soft frames 1.0 MiB, partly shared with
the stills' copy-on-demand), about 3.5 MiB while an app runs (canvas, scratch and stills freed).
`luxmenud` is 1.1 MB (static, stripped); `luxmenu.dat` 0.9 MB.

## Assets pipeline

`mkassets.py` imports the design generator and renders with its own code (`M.font`, `M.icon`,
`M.keycap`, `M.wordmark`, `M.Plane`, `M.home`, …):

- 14 glyph atlases (Inter 18 caps, 22/24/28/36 Regular and SemiBold, 52 SemiBold, clock digits at
  92/220 and 196/180, Adwaita Mono 22/24): Basic Latin, Latin-1, Cyrillic and typographic marks;
  each glyph drawn at 3x and box-reduced exactly like the generator, with advance, ink edges
  (threshold 40 at 3x, as `ink_box()`), kerning pairs measured with raqm, and tabular forms (`tnum`)
  of digits, `: . , -` and space; the tabular colon is rendered between figures because Inter raises
  it there (contextual alternate).
- 121 icon masks at the scales and stroke widths the screens use, key legends and wordmarks as
  premultiplied ARGB sprites, two dashed rings.
- 12 plane stills (Home with each destination lit, Cast, HDMI, Media, Apps, Settings, About,
  Ambient) as 640x360 4:2:0: Y kept at 10 bit and dithered on the device with a fixed
  position hash (stills that agree somewhere give identical bytes there, so a focus change only
  touches what really changes), MED-predicted residuals, LZ4. One additive patch (the Apps halo).

Regenerate after a design change: `make assets` (≈25 s; Pillow with raqm, numpy, scipy, python-lz4,
the fonts of design section 5). Geometry that the C code draws itself (lines, rings, plates, layout)
was ported from the generator by hand and must be changed in `ui.c` too.

## Build, simulate, check

```sh
cd luxmips/src/luxmenu
/usr/bin/make luxmenud          # static mipsel binary
/usr/bin/make fpu-check         # no FPU instructions in the objects
/usr/bin/make check-soft-pages  # soft.c with reduced plane pages and the second CPU's drift kernel
/usr/bin/make sim               # host build + sim/run.sh: both modes, Russian, stats, sheets
/usr/bin/make luxmenu-sim-mips  # the simulation built for MIPS; run under qemu-mipsel -cpu 74Kf
```

`sim/run.sh` writes to `scratchpad/luxmenu-sim/`: `plane/` and `graphics/` (32 screenshots each),
`ru/`, `00-compare-mockups.png` (mockup | simulation), `00-contact-sheet.png`, and per-key
statistics `*/stats-*.txt`: framebuffer bytes, plane bytes, frames, pixels visited by drawing and
erasing, and a time estimate at the design's planning rates (4 Mpx/s blended, 10 Mpx/s erased,
45 MB/s uncached writes; pessimistic). The MIPS build of the simulation, run under qemu as a 74Kf,
produces bit-identical screenshots.

Measured on the projector (`luxmenu bench`: each key, then 700 ms of frames paced by the display;
1008 MHz, plane mode, drift on, stills prefetched; 2026-11-16):

| Step | Frames | Longest frame | Framebuffer | Plane |
|---|---|---|---|---|
| Home: focus up/down (ray swing, label fade, glow dissolve) | 14-15 | 9.9-15.7 ms | 1.3-1.9 MB | 1.4 MB |
| Home → Apps (morph) | 21 | 18.1 ms | 3.5 MB | 0.7 MB |
| Apps: next element (light runs along, halo dissolves) | 7 | 18.5 ms | 0.28 MB | 0.97 MB |
| Apps: next rail | 1 | 23 ms | 0.32 MB | 0.93 MB |
| Apps → Home (morph) | 26 | 13.8 ms | 4.2 MB | 0.7 MB |
| Home → Settings (morph) | 23 | 16.7 ms | 3.8 MB | 0.7 MB |
| Settings: into the rows | 1 | 18.1 ms | 0.46 MB | — |
| Settings: row down (focus light slides) | 7-8 | 14.0-24.9 ms | 1.8-1.9 MB | — |
| Settings: category (focus light slides) | 8 | 7.5-18.9 ms | 1.0-1.3 MB | — |
| Volume mark | 1 | 7.1-7.5 ms | 0.03-0.07 MB | — |
| Settings → Home (morph) | 24 | 18.8 ms | 4.3 MB | 0.7 MB |
| Home → Media / Media → Home (morph) | 24 / 27 | 14.8 / 14.5 ms | 4.2 MB | 0.7 MB |
| Home → Ambient / Ambient → Home (morph) | 25 / 24 | 13.7 / 14.1 ms | 3.1-3.2 MB | 0.7 MB |
| Full redraw (start, return from an app) | 1 | 42 ms | 3.7 MB | 0.37 MB |

Plane bytes include the drift updates in the 700 ms. A morph is 400 ms, so 24 frames is 60 Hz.
The table is DDR3 at 1066 MHz. Rerun at 1333 MHz (2026-11-17 01:03): morphs 25-32 frames with the
longest frame 12.5-16 ms (Home → Apps once 37 ms), Settings slides 12.6-15.5 ms, full redraw 37 ms.
At rest, that build (the first one with the pulses) cost 11 % CPU on Home (284 frames in 8.5 s)
and 30 % on Cast; it drew every ring over its whole square and breathed every 40 ms. Since then
rings visit only their annulus and the breath moves every 100 ms in 3-level steps: measured in
the simulation only (Home at rest 168 instead of 225 frames per 8.5 s), not yet on the device.
Before this pass (measured on the device): screen changes in single 50-110 ms frames, a
full redraw 71 ms, the drift 20.8 % CPU.

## CPU at rest (2026-11-23)

Until this day the menu used half of the only Linux CPU while nothing moved but the background.
`luxmenud -v` now prints, every 600 passes of the main loop or 10 s, where the thread's CPU time
went (frames, `tick()`, vsync waits, the rest: input, FIFO, VT), next to the per-phase frame
times. Measured on the projector with that line and with `se.sum_exec_runtime` from
`/proc/PID/sched` over 21 s per screen (keys from a temporary uinput keyboard; nothing else
running, the menu's VT in front):

| At rest on | before | now | with `drift_ms=94` | no background updates |
|---|---|---|---|---|
| Home | 54.7 % | **15.2 %** | 12.3 % | 4.9 % |
| Apps | 51.0 % | **10.9 %** | 7.5 % | 0.1 % |
| Settings | 28.0 % | **6.1 %** | 4.2 % | 0.1 % |
| Ambient | 50.9 % | **10.9 %** | 7.5 % | 0.0 % |

Where the "before" went, per 9.4 s (600 refreshes) on Apps or Ambient: 4.33 s in the drift's page
write (7.2 ms for a 640x360 page: three lights computed, added with the DSP ASE, 345 KiB stored
uncached; 3.65 ms for Settings' 320x180 page), 0.31 s in the vsync waits (0.5 ms of CPU each: a
`ppoll`, four `usleep(80)` and a short spin on the scanline register, five context switches),
0.12 s reading the input devices, the control FIFO and the VT state (0.2 ms a pass), 0.02 s in
`tick()`. Home adds its pulse: 1.1 s of CPU every 15 s (7 % on average), drawn at every refresh
for 1.9 s. The breath costs 0.3 %.

What changed:

- **The drift is paced by time at rest** (`soft.c`, `DRIFT_REST_MS` 62): one page 62 ms after
  the last one was written, 14.4 a second, instead of one at every refresh. The light field is
  quantized to an eighth of a level and its falloff tables to 8 bits, so the updates at 64 Hz
  already moved single pixels in steps of up to 3/8 level and changed the code value of 1.4 % of
  the pixels each (5.3 % in the busiest update, over ten minutes of the menu's lights). At 62 ms
  the largest step is the same 3/8 level and 3.8 % of the pixels change (7.8 %); every change is
  one code value, as before. From 125 ms on the steps grow (1/2 level; 7/8 at the 333 ms of the
  first version of the drift). In the scripted screenshots the largest difference to pacing at
  every refresh is 3 of 255 in one colour channel. Navigation runs at the display's rate as
  before: on Home and Apps the light is held through transitions and tweens, as it was; in
  Settings, where it keeps moving under a focus tween, it now moves at the same 14 updates a
  second, which leaves those frames 3.65 ms shorter.
- **No vsync wait for a background update**: the main loop sleeps in `poll()` until the next one
  is due. 14 wake-ups a second at rest instead of 64, and no polling of the scanline register.
- What is left is the drift's page 14 times a second (10.8 % on Apps and Ambient, 6 % in
  Settings) and, on Home, the pulse and the breath (4.9 %): the last column, measured with the
  period set to ten minutes.

**The second CPU.** What is left of the drift, 7.2 ms of the 74Kc 14 times a second, can run
on the SCPU (594 MHz, MIPS32 R1, idle while the menu is in front):
`vfrt_menu_drift` in `clean_dev/linux_modern/vfrt/kernels_menu.c` writes the whole page from a
copy of the picture without the lights (the menu renews it when the picture changes: 7.0 ms,
the shared memory is uncached on Linux) and the tables of the instant (4.5 KiB per update), in
nine 40-row jobs; the menu flips to the page at its next update. `soft.c` (`scpu_start`,
`scpu_settle`) hands over only the plain full-size page at rest; fades, the held light of
transitions and Settings' 320x180 plate stay on the 74Kc. A page being written by the SCPU is
out of the rotation, so a fourth plane page (`0x04C0F000`, `PLANE_PAGES` 4) joins the three
while the SCPU has the lease: the 74Kc always finds a free page when a key arrives.
`disp_dev.c` (`disp_scpu_*`) holds libvfrt's client lease only while the menu is in front and
gives it back before an app starts, on the way to the console and at exit. Its waits are
bounded (2 ms for the heartbeat and at most 20 ms for the kernel's HELLO when it takes the
lease, at most 60 ms for a page in flight when it gives it back), and a page that takes more
than 250 ms is given up (30 s without the SCPU, the page stays reserved until its job ends).
Without the kernel (the image installed today has none: `vfrt_menu_hello` answers ~0), with the
lease taken by a player or a game, or with fewer than three plane pages the menu writes the
pages itself, exactly as above; `LUXMENU_NO_SCPU=1` forces that.
Measured so far: the installed image's blend kernel (twice the memory traffic, byte loops)
needs 29.8 ms for a full frame (2.68 ms for a 32-row band), so about 20 ms a page is expected:
under a third of the SCPU at 14 pages a second, and about 0.3 ms of the 74Kc per update for the
tables, the jobs and the flip.
Expected at rest with it: Apps and Ambient about 1 %, Home about 6 % (the last column plus
that). The fourth page's memory passed `lux-memprobe --stress` on the projector (0 word errors).
The kernel itself has not run on the projector yet: it needs the new SCPU image (`vfrt.bin` with ops 0x202/0x203), and loading that needs a
reboot. `make check-soft-pages` runs the menu's client code against the real kernel on the
host: every page it writes equals soft.c's own arithmetic, also when the SCPU is slow, absent,
taken away or silent.

**The console after an app** (`disp_dev.c`, `console_unstick`). An app that sets tty1 to
`KD_GRAPHICS` and dies leaves it so; with `VT_AUTO` the kernel then refuses every VT switch away
from tty1, and the next `luxmenu restart` or Console visit ended with `luxmenud` asleep in
`VT_WAITACTIVE` and tty1 in front (seen after a game's SIGSEGV). The menu puts such a console
back into text mode when it starts (the console in front, or it could not start) and after
each app it ran has been reaped (`disp_console_reset`, from `app_launch`); never while an app
runs, never a console in `VT_PROCESS` mode, never its own VT. `make check-app-exit` checks the
order (app gone, then the console, then the screen).

## Install on the projector

| From (this directory) | To | Mode |
|---|---|---|
| `luxmenud` | `/usr/local/bin/luxmenud` | 755 |
| `install/luxmenu` | `/usr/local/bin/luxmenu` | 755 |
| `luxmenu.dat` | `/usr/share/luxmips/luxmenu.dat` | 644 |
| `install/57-luxmenu.sh` | `/etc/lux.d/57-luxmenu.sh` | 755 |
| `apps/console.app`, `apps/sysmon.app`, `apps/timer.app` | `/usr/share/luxmips/apps/` | 644 |
| `lang/*.lang`, `lang/*.lxf` | `/usr/share/luxmips/lang/` | 644 |
| `install/luxmenu.conf` (optional) | `/etc/luxmenu.conf` | 644 |

Settings in `/etc/luxmenu.conf`: `mode=plane|graphics`, `lang=en|ru`, `idle=MIN`, `tz=POSIX TZ`,
`drift=0|1`, `drift_ms=N` (the background's period at rest, 62; below 17 = every refresh),
`morph=0|1`, `lock=0|1`.

Optional: `/etc/luxmips/loader` (one line, e.g. `stickfota · 2026-11-16`) for the Loader row;
`VFBOOT:/vmlinux.uImage.prev.version` (one line) names the previous kernel (the uImage header only
says `vmlinux-debian-switchroot` and the image is gzip-compressed); local time: `tz=` in
`luxmenu.conf` wins, otherwise `/etc/TZ`, otherwise `/etc/localtime` (the board keeps UTC; the
projector writes both from its IP at boot, and the menu picks up changes within 10 s). Off at
boot: `touch /etc/luxmenu.disable` or `luxmenu=0` on the kernel command line. `luxmenu stop` gives
the screen to tty1.

## Not done in this round

- Terminal (SSH mirroring), Cast and HDMI receivers, thumbnails,
  LED current, keystone, projection and aspect, standby, menu sounds, kernel updates from the
  stick, the power sheet overlay (POWER opens Settings › Power instead), notices for SSH logins.
- Ambient does not dim after 30 min. The morph needs the plane path (graphics-only mode cuts).
- Glyphs, keycaps and icons are placed on whole pixels; the generator places them in thirds. The
  mockup comparison differs in 1-3 % of the pixels on menu screens, mostly these ≤0.5 px edges and
  the live data (`00-compare-mockups.txt`).
- One process at a time owns the plane: `luxcastd` running at the same time would fight over it.


### Picture controls

In Settings › Picture or the MENU quick panel, Left and Right preview image brightness in steps
of five and select a Neutral, Warm or Cool white balance. OK resets the selected control. At
brightness 50 and Neutral, LuxMenu restores the exact RGB gains inherited from the loader.
Both controls apply to the mixed output, including the graphics and video planes. LED power is
independent. The three white-balance choices are relative channel gains over the active profile.

On the D3100 the menu checks the PQ clock, the LVDS route and the gain-stage enable before
changing the three packed gains at PQ offset 0x34. The running calibration is kept in
`/run/luxmenu-picture-base`. After half a second without a change, LuxMenu saves the two
preferences to `/var/lib/luxmips/picture` with an atomic rename. A failed save restores the
previous settings. Colour saturation adjusts the active post-mix RGB matrix, keeping its loader calibration at 50 and all reserved fields. The per-boot matrix baseline is `/run/luxmenu-matrix-base`. The preference is `/var/lib/luxmips/saturation`. The host simulator previews digital colour changes on the composited image.
Contrast adjusts the final mixed output in steps of five. Grade 50 restores the calibrated
OmniBoot gamma curve; the midpoint of the curve stays fixed as the slope changes. The menu
stores this grade in `/var/lib/luxmips/contrast`. HDMI sharpness has a separate video-plane
control with grades 0 through 10 and neutral 5. The menu saves the grade and notifies the
active HDMI receiver so adjustment also works during playback. The receiver restores the
previous plane value when it relinquishes the screen.
Run `make check-picture` to exercise preview, restore, persistence and unavailable routes on the host.
[Display register map](../../../docs/linux/reverse/DE_PQ.md)


In Settings › Picture › Keystone, Left and Right narrow opposite edges in 8-pixel increments,
up to 45 steps in each direction. OK restores the original rectangle. The setting applies after
graphics and video are mixed. LuxMenu saves the signed step in `/var/lib/luxmips/keystone`
after 500 ms and restores it on the next start. `make check-geometry` tests the hardware encoding,
the exact reset value, interrupted previews and preferences. The simulator models the trapezoid
with nearest-neighbour sampling. Projected edge ordering still needs an optical check.
[Keystone register map](../../../docs/linux/reverse/KEYSTONE_SCALER.md)

**Lamp brightness** in Settings › Picture adjusts PWM0. Left/Right change the
duty cycle in 5% increments from 5% to 100%. OK restores factory brightness.
**Image brightness** adjusts the RGB signal independently. The lamp setting
applies to games and video as well as the menu. `make check-lamp` exercises the
register encoding, persistence and rollback. [PWM hardware map](../../../docs/linux/reverse/PWM_FAN_LED_THERMAL.md)
