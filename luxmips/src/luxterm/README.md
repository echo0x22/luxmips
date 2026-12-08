# LuxTerm — SSH sessions on the wall (2026-11-16, first implementation)

The Terminal app of LuxMIPS (design `docs/linux/ui/LUXMENU_DESIGN.md` §9.6, §5.1, §6.2): every
interactive SSH login to the projector is mirrored large on the wall, in the Konsole colour
scheme Ashen Ember; with several sessions the screen is split; with none, a waiting screen leads
with the shell on the projector itself ("Press OK": OK opens a local root shell, the phone remote
or a USB keyboard types into it, no network needed) and then the laptop's way, with a QR code of
the ssh command. Built as programs of their own next to the home menu (the menu is
being reworked separately and is not touched): the menu only launches `luxterm` from
`/usr/share/luxmips/apps/terminal.app` (Apps › System › Terminal).

| Program | What it does |
|---|---|
| `luxtermd` | Daemon, started at boot by `/etc/lux.d/58-luxterm.sh`. Listens on `/run/luxterm.sock`, keeps one terminal emulator per mirrored session all the time (parsing only while hidden), decides the layout and the pty sizes the wall needs, draws when shown, reads the remote while shown. |
| `luxterm` | The app the menu runs. Asks the daemon to take the screen (`VIEW`) and waits until the person leaves (BACK held 1 s, or INPUT); closing it gives the screen back. `luxterm --for N` (testing), `luxterm --status`. |
| `luxterm-relay` | Per interactive SSH login (from `/usr/share/luxterm/login.sh`, sourced by `/etc/profile`): runs the login shell on a second pty, copies output to the SSH channel and to the daemon, keys into the pty (telling the wall only *when* a key was typed), window sizes both ways. `luxterm-relay --detach` is `nomirror`. |

With Terminal on screen, press MENU on the remote or Options on a DualSense for a local
login. The first press creates a separate projector PTY and shows the login prompt.
Press MENU again to type a line with the same English/Russian keyboard used for Wi-Fi
and Media search. Select Enter or press Play to send the line, including its newline.
Back cancels the draft. If the active program disables terminal echo, the keyboard masks
the field and briefly shows the last character. Leaving Terminal hangs up its local
login. The mirrored SSH, USB and phone input paths keep their existing behavior.

The words on the wall follow the system language (all 26 LuxMenu languages): `lang/<code>.lang`
(domain `luxterm`, English is the master; `python3 ../../tools/luxi18n.py check lang`), installed in
`/usr/share/luxmips/lang/luxterm/` (`install/deploy.py` copies them), read by `wall.c` through
`../luxi18n.h` each time the wall is shown; without a catalog the English compiled into `wall.c`
stands. `mkassets.py` adds every glyph those catalogs and the `kb.*` words of LuxMenu's catalogs
need to the interface atlases (Inter as before, Noto Arabic/Thai/CJK through
`../../tools/luxi18n.py`): `luxterm.dat` grows from 1.7 to 3.1 MB, mapped read-only, so only the
glyphs drawn are read. Regenerate it (`make assets`) after a catalog or a `kb.*` word changes.
Longer words take a smaller font, wrap or are cut with "…" where the design has a fixed width; the
host simulation takes `LUXMIPS_ROOT`/`LUXMIPS_LANG` (luxi18n.h) for other languages.

`make check-keyboard` drives the editor against a real PTY on the host and under
MIPS QEMU, checks cancellation and explicit submission, and compares rendered frames; after
moves and layout switches the docked band must equal the whole keyboard drawn afresh.

## What works (verified on the projector)

Installed and running on the projector (kernel 7.4.0-rc2-vf320-drm1, dropbear 2024.86,
busybox ash). `sim/login_test.py device` drives real `ssh -tt` logins from the laptop:

| Check | Result |
|---|---|
| A fresh interactive login shows the notice | "This session is shown on the wall of luxmips. Type nomirror to stop." then the usual `luxfetch` badge (printed once, inside the mirrored shell) |
| Sizes follow the wall | a 132×43 laptop window gets an 88×23 pty with one session; 50×26 each with two (the first is resized 1 s after the second joins) |
| `ssh host 'echo ok'` | prints exactly `ok`; `printf 'a\0b\n'; exit 7` comes back byte for byte with status 7 |
| `ssh -T host` | not mirrored, no notice, exit status passed |
| `nomirror` | "This session is no longer shown on the wall."; the daemon drops the session; the pty gets the laptop's 132×43 back |
| Kill switch `touch /etc/luxterm.disable` | the next login is plain (no notice, laptop size); removing the file restores mirroring |
| The daemon survives sessions ending | same pid before and after |
| Showing and leaving | `luxterm --for N` over SSH: the wall takes a VT of its own (VT 4 while the console was on VT 3, VT 3 while the menu was on VT 2) and gives the screen back to the VT that had it; the framebuffer captured over SSH matches the host renders (`scratchpad/luxterm-test/device/`) |

On the laptop, `sim/login_test.py host` (the same relay and daemon built for the host) also covers:
no daemon → exit 222 with nothing printed; the wall full (eight) → "The wall is full; this session
is not shown." and a plain shell; a `SIGSTOP`ped daemon during a 600 KB flood (the session
finishes in 0.1 s, the wall is dropped, the session continues); a killed daemon mid-session; a
nested login shell inside a mirrored session (no second relay); the shell's exit status.

Remote keys could not be pressed from here: their logic is exercised in the host simulation
(`07-zoom`, `08-held`, `09-leave-bar`: OK zooms to 88×23, a short BACK unzooms without leaving,
PLAY freezes the pane while output continues underneath, BACK held for 1 s fills the bar and
leaves).

Captured from the projector's framebuffer over SSH while real sessions ran
(`sim/device_shots.py`, `scratchpad/luxterm-test/device/`, contact sheet `00-device-sheet.png`):
`01-waiting-device` (live address, Wi-Fi name, the real host key fingerprint, the clock),
`02-one-device` (`luxfetch` at 88×23), `03-two-device` (busybox `top` and a shell, 50×26 each),
`04-grid-device` (three sessions and the invitation with the projector's address),
`05-many-device` (the typing session promoted to the main pane, four strip panes: `top`'s
header, two shells, `ping`). Alpha is 255 on every pixel.

## Screens

Host renders of the real code (`make sim`, same emulator, layout and painter as the daemon; byte
streams from the design generator's own `top`, shell, `luxfetch`, `ping` output) next to the
mockups: `scratchpad/luxterm-test/00-compare.png`, figures in `compare.txt`.

| Mockup | Render | Pixels differing by more than 24 levels |
|---|---|---|
| `02-terminal-waiting` | `01-waiting.png` | 6.0 % — almost all inside the QR card (another valid mask, see below); 1.9 % elsewhere: the hint line without MENU, sub-pixel glyph placement |
| `03-terminal-one` | `02-one.png` | 0.29 % |
| `04-terminal-two` | `03-two.png` | 0.22 % |
| `05-terminal-grid` | `04-grid.png` | 2.3 % (the invitation's QR pattern) |
| `06-terminal-many` | `05-many.png` | 0.83 % (strip contents: real 50-column sessions, not cropped mock lines) |
| — | `06-flood.png` | a 154 KB dmesg-like flood, painted with the 12 ms budget |

Both QR codes decode with `zbarimg` to an SSH command containing the displayed projector address. Mean luminance equals the
mockups' within 0.4 points on every screen.

## Architecture

### Showing the wall: a VT of its own

The menu launches apps with the screen released (plane off, framebuffer cleared, remote not
grabbed) and waits. `luxtermd` then switches to a free virtual terminal (`VT_OPENQRY`) in
`KD_GRAPHICS` and `VT_PROCESS` mode, exactly as LuxMenu does for itself: whoever had the screen
gets its release signal and stops drawing (the waiting menu, the menu on any screen when
`luxterm` is started over SSH, or the text console on tty1). Leaving switches back and
deallocates the VT; the previous owner redraws itself (LuxMenu: acquire → full redraw; tty1:
fbcon). If the owner does not let go within 3 s, `luxterm` reports it and nothing changes. A
crash handler gives the VT back before dying.

Leaving keeps our VT in `VT_PROCESS` while switching away and acknowledges our own release
(`VT_RELDISP 1`); only then is it put back to `VT_AUTO`/`KD_TEXT` in the background and
deallocated. The kernel silently refuses to switch away from a VT that is `VT_AUTO` and
`KD_GRAPHICS` (found on the device: the first version did that and stayed on its own VT), and
setting `KD_TEXT` first would show the VT's empty text console for a frame. The framebuffer is mapped cached
(`HCFBIOSET_MMAP_CACHE`) and flushed per paint for the rows written; rows are bottom-up.

### Drawing: graphics layer only, opaque

The video plane is not used (the menu owns it and reworks it now). Everything is drawn opaque on
the graphics layer, so nothing is ever read back:

- **Background**, re-created for any rectangle (`bg_row`): on the waiting screen the generator's
  own plane content (lens halos, beam glow, the cone onto the card, the card's spill, the cyan
  wash) pre-rendered at 640×360 and upscaled 2× with a 4×4 ordered dither; on session screens
  Ashen Ember's background plus the plane's two soft lights computed as separable blurred boxes
  (Gaussian ramps from the asset file, horizontal profiles computed once per layout): the spill
  under the lit header (σ 24, faded out just above the cells, so a highlight move repaints only
  header strips) and the invitation card's glow (σ 22).
- **Crisp elements** are drawn by integer primitives that reproduce Pillow at 3× (strokes inside
  ellipse and box outlines, the 1/6 px offset): rings, discs, rounded boxes, horizontal strokes
  with round caps, the light path's three strokes, the focus plate, key legends, the leave bar,
  coverage masks. Text from 8-bit atlases with raqm-measured kerning.
- **Cells** (§9.6.7): one pass per changed row span; per (colour, background) pair a table of
  17 shades, so a glyph pixel is one lookup and a blank cell a fill (the exact blend is used only
  where soft light lies behind a cell); solid block cursor in the lit pane, hollow elsewhere;
  strip panes fade over their last three cells. A full repaint skips the background under the
  cell grids, which the cells cover anyway. Box drawing U+2500–257F, blocks
  U+2580–259F and braille are drawn per cell so they join; other characters missing from the
  atlas get a hollow box.
- **Paint policy**: cells are painted again after a pause of 16 × the last cell paint's CPU time,
  at least 16 ms (one frame) and at most 66 ms: what was typed shows at once, a flood is painted 15
  times a second, cell paints take at most 1/16 of the CPU unless they are floods (12 ms per 66 ms,
  as before). Paints of chrome alone do not restart the pause. Each paint at most 12 ms (a row is started
  only if the slowest row so far still fits), changed rows bottom-most first; a flood that does not fit continues upwards in the next paint, so every row
  is refreshed in turn and the session is never slowed. Rows whose pixels a chrome change
  cleared are painted at once. Layout changes and showing the app repaint everything in one go.
- Integer only: `make fpu-check` disassembles the objects (no FPU instruction).

### Motion (reworked after review, 2026-11-17)

The first version moved a photon sprite along the beam every 2 s; it looked cheap.
Everything that moves now is continuous light at 60 Hz, eased, integer-only:

- **Waiting screen** (`anim.c`): the lens *breathes* (its halo swells and settles, 4.2 s);
  *ripples* leave the lens every 2 s like a signal listening, warm at the lens and turning cyan
  as they spread (soft gaussian rings, σ 4 px, sub-pixel radius, ease-out, fading as (1 − t)²);
  when a ripple reaches the QR card it runs on across the card as a *sheen* (light parts +1.5×,
  modules +¼×, so the code keeps its contrast); light *flows* along the beam toward the lens; a
  soft *glint* sweeps across the command box every 5.5 s; the green dot breathes. Halo and
  ripples are radial, so each frame builds one table "light at distance d" (1,760 entries, only
  the live ranges) and a pixel is: its distance (a table made once), that light, one saturating
  add (`addu_s.qb`, the 74Kc's DSP ASE) onto a cached copy of the static frame. Only the
  annuli of the ripples (old and new radius), the halo disk (every 4th frame), the beam and the
  glint band are visited; the card's pixels are recomputed from its modules.
- **Join, leave, zoom, promotion**: the panes *glide* into the new layout over 280 ms (ease-out
  cubic, 60 Hz): outlines, header line (the lit one with its light path), ring and label move
  from the old geometry to the new; the first session grows out of the QR card, a newcomer out
  of its slot, a pane that goes shrinks away; then the new layout is painted with its cells.
  Each frame wipes the thin strips the last one drew and draws the new ones.
- **Highlight move**: the plate, text and line swap at once, and the light path grows from the
  screen edge to the pane in 130 ms (design §10 item 16).
- No sound: the BEL cue is not played (LuxTerm has no sound at all).

Frames of all three are in `scratchpad/luxterm-test/anim/` (`wait-*`, `join1-*`, `join2-*`),
made by the simulation at 60 Hz steps.

### Emulator

A passive xterm subset (it only watches, so it never answers queries): UTF-8 (wide characters
take two cells, combining marks are dropped); CR LF BS HT BEL SO SI; ESC 7 8 D E M H c, `ESC #8`,
G0/G1 DEC special graphics; CSI @ A–H I J K L M P S T X Z \` a b d e f g h l m r s u; modes IRM,
DECOM, DECAWM, DECTCEM, 47/1047/1048/1049; scroll regions; tab stops; background colour erase;
SGR per §6.2 (bold with a normal colour = intense colour in the Bold cut, faint row, inverse,
underline, hidden), 256 colours and truecolour mapped to the nearest of Ashen Ember's 16 or the
default colours; OSC, DCS, APC, PM, SOS skipped; bracketed paste, mouse and other modes ignored.
No scrollback (the laptop keeps it).

### The relay and SSH safety

SSH is the lifeline to the projector, so the relay is built to fall back:

- `login.sh` runs the relay only for interactive logins with a tty and `SSH_CONNECTION`, not
  inside a relay (`LUXTERM_RELAY`), not with `/etc/luxterm.disable`, only if the socket exists.
  `ssh host cmd` does not read the profile at all and `ssh -T` has no tty.
- Before the shell starts, any failure (no daemon, no answer within 0.7 s, the wall full, no pty,
  fork) exits 222 and the login continues in the calling shell, unchanged.
- The copy to the wall is non-blocking with a 256 KB bound; a wall that lags, closes or crashes
  is dropped silently and the relay continues as a plain pass-through (a stopped or killed
  daemon was tested with a 600 KB flood).
- Keys and output use their own non-blocking file description of the laptop's tty, so the outer
  shell's description is never changed; the laptop's termios are restored on every exit and in a
  crash handler (exit 223), and `login.sh` restores the saved `stty -g` once more and continues
  as a plain shell with one line of explanation.
- When the mirrored shell ends normally, the login ends with its status.

Sizes follow the wall (§9.6.3): while mirrored the pty gets the smaller of the laptop window and
the pane in each direction; layout changes resize the visible sessions once, 1 s after they
settle; strip panes are not resized (a newcomer with five or more gets the main pane's 88×14);
`nomirror` gives the pty the laptop's size back. The resize is applied by the relay and reported
in order with the output, so the emulator changes size at the same point of the stream as the
programs.

### Socket protocol (`proto.h`)

`[type][length, 3 bytes LE][payload]`. Relay → daemon: HELLO (`from= user= cols= rows=`), OUT,
KEY (empty), WINSZ, APPLIED (`cols rows`), BYE. Daemon → relay: ACCEPT (`id cols rows`), FULL,
SIZE. App → daemon: VIEW, STATUS; daemon → app: ENDED, BUSY (text), STATUS (text).

### Highlight and keys (§9.6.4, §9.6.5)

The lit pane is the one whose output last followed a key typed in it within 1 s; after 10 s
without typing, plain newest output; it moves at most once per 0.8 s; arrows pin it (15 s without
a key releases); with five or more the session that has typed for 2 s gets the main pane.
Unfollowed output shows the amber dot for 2 s. Keys: arrows move the highlight (2: left/right;
2×2: the grid; 5+: main ↔ strip, along the strip with paging); OK shows the invitation for 10 s
(one session), zooms the lit pane to 88×23 (2–4), promotes a strip pane (5+); PLAY holds the lit
pane's picture ("held" in its header) and catches up on the second press; short BACK releases
invitation, zoom, hold or pin, else leaves; BACK held 1 s (the leave bar from 200 ms) or INPUT
leaves. VOL/MUTE stay with luxvol (the remote is not grabbed); the region of its bar is
repainted 1.9 s after the last VOL key. DualSense: cross OK, circle BACK, PS INPUT, D-pad.

## Measured on the projector (2026-11-17, 74Kc, kernel 7.4.0-rc2-vf320-drm1)

`sim/measure.py` (under the shared device lock): real `ssh -tt` sessions from the laptop with the
wall shown; CPU from `/proc` over the window, paint time from luxtermd's own counters (CPU time
of the drawing thread, and wall time). `dmesg` here is 9 KB; the flood is 30 × `dmesg` (~270 KB
per session).

| Situation | luxtermd CPU | Paints | Per paint |
|---|---|---|---|
| Waiting screen, 60 Hz light (first version of the light) | 19.1 % | 61.7/s | light frame 2.4 ms CPU |
| Waiting screen, 60 Hz light (prefetch, narrower ripples, dot at 20 Hz) | not measured: the projector refused SSH from 01:10; this build is not installed yet | | |
| First session joins: glide out of the card + full paint | 128 ms CPU in all | 34 | |
| 1 session, idle | 0.0 % | 0/s | |
| 1 session, typing 10 keys/s | 0.9 % (relay 0.4 %) | 9.5/s | 0.56 ms |
| 1 session, 30 × `dmesg` | 9.1 % (relay 3.3 %, dropbear 12.5 %) | 5.8/s | 9.7 ms CPU (63 ms wall: the CPU is shared with dropbear and the shell) |
| 4 sessions, idle | 0.4 % | 0.9/s | 3.3 ms |
| 4 sessions, 30 × `dmesg` each at once | 10.3 % (relays 3.9 %, dropbear 14.6 %) | 3.2/s | 10.6 ms CPU (126 ms wall) |

Memory: luxtermd 2.5–2.7 MB RSS (0.3 MB anonymous; the rest is the binary and the mapped
`luxterm.dat`, shared page cache), +0.8 MB while the waiting screen's light runs (its cached
static frame and distance table, freed when a session appears); a relay 0.7 MB (60–130 KB
anonymous). Full repaints (show, layout change) on the device: 1 session ~40 ms CPU, the 2 × 2
grid with the invitation's glow ~90 ms (into RAM; the framebuffer adds little), the waiting
screen ~70 ms. The 12 ms budget is CPU time: with four sessions flooding, dropbear and the shells
take the CPU and a paint's wall time stretches, the sessions are not slowed (luxtermd runs at
nice 5).

Full frames and the docked keyboard's band are drawn off screen and copied to fb0 by `copy_row`
(disp_dev.c): GCC had expanded the constant-size `memcpy` there into an unaligned lwl/lwr/swl/swr
loop without cache hints (every framebuffer line read from DRAM before being overwritten); now the
source is read ahead and every line is claimed with `pref 30`. Same pixels (qemu harness with the
real disp_dev.c, every frame hashed); per full frame 3.69 MB and per docked key 1.22 MB copied,
instructions 4.4M -> 2.4M and 1.45M -> 0.8M; on the 74Kc's measured copy rates (not yet timed on
the projector) ~30 ms less per full repaint and ~9 ms less per key while the keys are docked.

The docked keys are drawn by key (2026-12-08; typing felt delayed):
drawing the whole band took ~25.5M instructions per focus move (~42 ms on the 74Kc at 1.64 ms per
million), mostly the 50 rounded keys, plus the 1.22 MB band copy. `kb_draw()` (LuxMenu's shared
keyboard.c, unchanged) is now recorded through `keyboard_graphics.h` as a list of calls with the
pixels each may write; the band is kept drawn in a buffer of its own (1.2 MB, only while docked);
the calls that differ from the last list mark damage (what they wrote before and write now), every
call is drawn again clipped to each damaged rectangle into that buffer, and only those rectangles
are copied to the screen. Each primitive's pixels do not depend on the clip, so the band is byte
for byte the whole drawing; anything else writing the band's rows (`touch()` sets
`touch_guard_hit`) or a full frame makes the whole band be copied. `p_rrect()` also computes the
coverage once per row between the corners near the top and bottom edge, and the root only in the
corners (same pixels). qemu-mipsel (-cpu 74Kf) harness with the real disp_dev.c, every frame
hashed, a typing sequence in all 26 languages: identical frames; instructions per focus move
25.5–27.8M -> 0.46–0.60M (~0.8 ms, estimated, not timed on the projector), Shift 27.8M -> ~0.6M,
Latin/Russian and symbol switches (the key rows change) 27.8M -> 5.4–8.4M, damage reaching the band
(luxvol's bar) 28.0M -> 1.4–1.5M, the first docked paint 43.7M -> 28.2M; copied per focus move ~9 KB instead of 1.22 MB. Letters typed never redrew the
keys (the shell's echo is painted in the pane; see the next paragraph for how soon).

The shell's echo (2026-12-08; same complaint): cells used to be painted at most 15 times a second,
so a character typed less than 66 ms after the last paint waited up to 66 ms (any chrome-only paint,
such as a header change, restarted that pause too), and a paint that showed one character cost
~258k instructions, ~240k of them comparing the pane's 2,024 cells with what is on the wall by a
`memcmp` per cell. `view_row_diff()` now compares the fields in place with the row and the cursor
looked up once (same result), and the pause after a cell paint is 16 × its CPU time, clamped to
16–66 ms. qemu-mipsel (-cpu 74Kf) harness kept outside the tree (the real wall and
disp_dev.c, a luxtermd-shaped event loop on a virtual clock, painting charged to the clock at
1.64 ns per instruction): instructions per paint showing one typed character 258k -> 70k (~0.42 ->
~0.12 ms), one changed row (80 cells) 581k -> 397k, all 23 rows scrolled 5.2–6.1M -> 5.1–6.0M.
Echo delay from its arrival to the paint that shows it, laptop typing over SSH (146 keys, runs of
30–70 ms between keys): mean 7.1 -> 0.2 ms, worst 63.4 -> 5.9 ms; with four sessions (one with
`ping` output) worst 63.1 -> 12.1 ms; a USB keyboard on the local shell worst 63.4 -> 0.15 ms.
Floods are painted as before: 15.3 paints/s for one and four sessions at ~256 KB/s each, wall
instructions 96.5M -> 94.2M and 125M -> 116M per second; a progress line redrawn every 5 ms is
painted 63 instead of 15 times a second (5.9M -> 7.5M instructions per second, ~1.2 % of the CPU).
Frames: the same at every mark of quiescence and at the end of each run (one exception, the four-session flood, where the last cell row above the bottom panes keeps a slightly different soft light
in both builds, 699 resp. 476 pixels away from a full repaint: rows painted before a highlight move
keep the old spill, an older effect of timing), every paint of the typing runs identical in content
and pixels (with four sessions 229 of 232; the other 3 are light-path frames in which the old build
had not painted the echo yet), and the kbd kit's 834 frames identical except the output phases, which are now painted
sooner (the frames after them are identical). Estimates from instruction counts, not timed on the
projector.

How the numbers came down: the first device run had full repaints up to 350 ms and floods at
46–57 ms per paint. A 17-step shade table per cell colour pair, skipping the background under
cell grids, keeping the lit header's spill out of the cells (a highlight move had repainted every
cell row near it), the packed 2× upscale of the waiting screen's soft light, the paint budget in
CPU time with a running row estimate, and nice 5.

## Deviations from the design, and why

| Design | Here | Why |
|---|---|---|
| Terminal inside the menu (§9.6.6 "the menu runs one emulator per session") | three programs of its own: `luxtermd`, `luxterm`, `luxterm-relay` | the menu is being reworked by someone else and must not be touched; the daemon does what the sketch gives the menu |
| Soft light on the video plane, cells transparent over it | everything opaque on the graphics layer; the plane stays off | the plane belongs to the menu (and is being reworked); §13's fallback "terminal cells written as opaque Ashen background, same cost". The soft light is reproduced in software (see Drawing) and looks the same in the renders; a full repaint writes 3.7 MB instead of skipping transparent tiles |
| Glyphs placed in thirds of a pixel; proportional digits in static text | whole-pixel glyph origins; tabular digits everywhere | one atlas per font and size; differences are ≤ 0.5 px (0.2–0.8 % of the pixels of the session screens) |
| QR from python-qrcode | Nayuki's encoder on the device, version 2-M as designed | it picks another (equally valid) mask, so the module pattern differs from the mockup; decodes with `zbarimg` |
| Hint line "BACK ━━○ Leave · MENU Picture & sound · VOL Volume" | MENU is left out | the quick panel is the menu's, and the menu does not run it while an app is open; VOL is handled by luxvol (remote not grabbed) |
| "SSH session from … · OK to show" notice in the menu; "Session from … ended" | not done | needs the menu. A session that ends shows "ended" in its header for 1 s, then the layout reflows |
| Screen changes behind a global-alpha dip; the card switched on after a beam wipe | panes glide into the new layout instead (see Motion); the waiting screen appears in one step | the dip needs the plane and the global-alpha register, which belong to the menu; the glide keeps the light language without them |
| The idle photon on the waiting screen (design §10 item 12) | replaced by breathing, ripples, the card's sheen, the beam's flow and the box's glint | feedback on the first version |
| BEL plays the "end of list" cue | ignored (counted) | there is no menu sound service to ask; spawning `vf-play` per bell was not worth the risk next to games using audio |
| Strip panes show "the bottom-left 24 × 6 cells" | the six rows ending at the cursor or the last text; for full-screen programs the top six (cursor hidden, alternate screen, or a screen redrawn in place with the cursor parked on the last row, as busybox `top` does) | a fresh session has its text at the top, `top`'s header is its useful part (as in the mockup) |
| The lit header's spill on the wall reaches into the first text row | it fades out over the 10 px above the cells | the spill there is ≤ 8 levels; keeping it out of the cells means a highlight move repaints two header strips instead of every cell row near them (measured: this was what pushed floods with four sessions far over the 12 ms budget) |
| Antialiased glyphs (8-bit coverage) | 17 coverage steps per pixel | one table lookup per pixel; halved the paint time on the 74Kc with no visible difference at 1280×720 |
| Strip panes are not resized | as designed; a session that joins as fifth or later gets the main pane's 88 × 14 | so a promotion needs no resize |
| Sizes follow the wall "the same trade tmux makes" | as designed, but the laptop's terminal receives the same bytes | tmux renders for each client; here a laptop window wider than the pane sees the pty's width: full-screen programs use the top-left 88 × 23, a shell command line longer than the pane wraps at the pane width on the wall but not on the laptop. `nomirror` gives the laptop its size back |
| First-launch hint again after the first short BACK the app used | shown once (first opening onto a session screen), remembered in `/usr/share/luxterm/hint-seen` | simplicity |
| Glyph coverage | Basic Latin, Latin-1, Cyrillic, punctuation, arrows, geometric shapes, powerline separators; box drawing, blocks, braille procedural; others (CJK, emoji) a hollow box in the right number of cells | the atlases stay at 0.55 MB |
| Host key | the ed25519 key's SHA-256 fingerprint, shown as `SHA256:` + first 6 … last 8 characters | the full 50 characters do not fit the column; the ends are what people compare |

## Files

| File | What |
|---|---|
| `lt.h` | shared declarations: palette (Ashen Ember), primitives, emulator, views, wall API |
| `emu.c` | the emulator |
| `gfx.c` | primitives, text, background re-creation, cell painting (procedural box/blocks/braille) |
| `anim.c`, `anim_tables.h` | the waiting screen's light at 60 Hz; the tables come from `sim/gen_tables.py` |
| `wall.c` | sessions, layouts, highlight rule, keys, chrome (waiting screen, headers, invitation, hint, leave bar), paint scheduler |
| `assets.c` | `luxterm.dat` loader (mapped read-only) |
| `luxtermd.c` | daemon: socket, clients, remote, facts (address, Wi-Fi name from wpa_supplicant, host key fingerprint from `dropbearkey -y`; clock: the menu's `tz=` or a POSIX string in `/etc/TZ`, else glibc reads `/etc/localtime`) |
| `disp_dev.c` | VT of its own, framebuffer, cacheflush, crash handler |
| `relay.c`, `luxterm.c`, `proto.h` | the relay (and `nomirror`), the app, the protocol |
| `qrcodegen.c/.h`, `LICENSE.qrcodegen` | Nayuki's QR Code generator v1.8.0 (MIT), unmodified (`scratchpad/third_party/nayuki-qrcodegen-v1.8.0/`) |
| `mkassets.py` | builds `luxterm.dat` from the design generator: Inter and Adwaita Mono atlases (rendered at 3×, box-reduced, raqm kerning, tabular digits), terminal atlases L 13×26 and M 11×23 Regular/Bold (460 glyphs each: Basic Latin, Latin-1, Cyrillic, punctuation, arrows, geometric shapes, powerline), the soft light, the Wi-Fi icon, ramps |
| `disp_sim.c`, `sim.c` | host framebuffer with PNG output; `luxterm-sim` recreates the mockups |
| `sim/streams.py`, `sim/compare.py` | byte streams from the generator; mockup comparison |
| `sim/login_test.py` | real interactive logins through a pty: `host` (laptop builds) and `device` (`ssh -tt`) |
| `sim/measure.py`, `sim/device_shots.py` | CPU and memory on the projector; framebuffer screenshots of real sessions |
| `install/` | `58-luxterm.sh`, `login.sh` (the hook), `terminal.app`; `deploy.py` installs all of it through `scripts/vf320sh.py` (verified uploads, atomic renames, the profile line once; keeps the previous `/etc/profile` in `scratchpad/luxterm-test/`) |

The same `58-luxterm.sh`, `login.sh`, `terminal.app` and the guarded `/etc/profile` line are in
`luxmips/distro/profile/` so a rebuilt root file system keeps them (all guarded: without the
binaries they do nothing).

## Build, simulate, test

```sh
cd luxmips/src/luxterm
/usr/bin/make               # luxtermd, luxterm, luxterm-relay (static mipsel), luxterm-sim
/usr/bin/make fpu-check
/usr/bin/make assets        # luxterm.dat (~10 s; Pillow with raqm, numpy, scipy, fontTools)
/usr/bin/make sim           # screenshots + comparison into scratchpad/luxterm-test/
                            # (also checks that an idle wall never asks to be woken at once)
/usr/bin/make host-test && python3 sim/login_test.py host
VF320_HOST=luxmips.local python3 sim/login_test.py device
VF320_HOST=luxmips.local python3 sim/measure.py
```

## Install on the projector

| From | To | Mode |
|---|---|---|
| `luxtermd`, `luxterm`, `luxterm-relay` | `/usr/local/bin/` | 755 |
| `luxterm.dat` | `/usr/share/luxterm/luxterm.dat` | 644 |
| `install/login.sh` | `/usr/share/luxterm/login.sh` | 644 |
| `install/58-luxterm.sh` | `/etc/lux.d/58-luxterm.sh` | 755 |
| `install/terminal.app` | `/usr/share/luxmips/apps/terminal.app` | 644 |

and one guarded line in `/etc/profile`, before the `luxfetch` line (so the badge is printed
once, inside the mirrored shell):

```sh
# LuxTerm: mirror interactive SSH logins on the wall (off: touch /etc/luxterm.disable)
[ -r /usr/share/luxterm/login.sh ] && . /usr/share/luxterm/login.sh
```

Off: `touch /etc/luxterm.disable` (new logins are not mirrored; the daemon is not started at
boot). Stop: `kill $(pidof luxtermd)` (a clean stop is not restarted). Log: `/run/luxterm.log`.
The menu reads the app entries when it starts, so Terminal appears in Apps after its next start
(the projector was rebooted on 2026-11-16 after the install: `58-luxterm.sh` started the daemon).
