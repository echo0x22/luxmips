# LuxMenu — home menu design for LuxMIPS on the VF320

Status: design proposal, round 2, 2026-11-16. Nothing here runs on the projector yet, except
DOOM II, which is a real app and is shown in Apps as one.
The generator is `luxmips/tools/design/luxmenu_mock.py`; it writes the mockups, layer exports, QA
images and the motion preview to `scratchpad/luxmenu-mockups/` (start with `00-contact-sheet.png`).
Round 1 (renders, generator, this document as it was) is kept in the private workspace only.


## Round 2 changes

Round 1 was reviewed: direction A is chosen; add a Terminal over SSH and Apps; the
terminal uses the Ashen Ember Konsole colours; mirror SSH sessions on the wall and split the
screen when there are several; a QR code with the command; fix the bugs and push the craft.
Later notes, folded in: the custom laptop command on the Cast screen ("luxmirror") is
superfluous, Cast is for phones and a laptop comes in by HDMI; the Terminal belongs in Apps;
leaving any app must always be obvious (hold BACK for 1 s); DOOM II now runs natively and stays
as an app.

| Request | What changed |
|---|---|
| Direction A | Prism (A) is the only direction. Meridian (B) is dropped from the deliverables; its render stays in `round1/mockups/02-home-B-meridian.png`. |
| A terminal over SSH, and Apps; Terminal may live in Apps | Home has five destinations again: Cast, HDMI, Media, **Apps**, Settings, so the fan is exactly the splash's five colours (9.3). Terminal is an app, first on the System rail, with its own screens in five states (9.6). A new SSH login also offers to open it directly ("OK to show"). |
| Terminal colours of a desktop Konsole scheme | Every terminal cell is drawn with the Konsole scheme **Ashen Ember** (values as in `Ashen-Ember.colorscheme`), including its Faint colours. Mapping onto the Linux console palette in 6.3. |
| Mirror the SSH terminal; several sessions split the screen; a QR code with the command | Waiting screen with a real, decoder-verified QR code of `ssh root@<projector-ip>`; one session full screen (88 × 23); two side by side (50 × 26 each); three or four in 2 × 2 (50 × 11); five to eight: the active session large plus a strip (9.6). |
| No laptop command on Cast | Cast is phone screen mirroring: no command, no ports; the name to pick, the Wi-Fi, how on iPhone and Android (9.4). HDMI has its own screen as the laptop path (9.5). |
| DOOM II is real | Apps shows it as an installed app from its entry file `/usr/share/luxmips/apps/doom2.app` (9.7); the entry format is the app manifest of this design. |
| Leaving an app must always be obvious | One system rule: **hold BACK for 1 s leaves**, a bar fills while held; a short BACK keeps the app's own meaning (9.1.1). Shown as a legend, a first-launch hint, and the bar itself (`03`, `09` mockups). |
| Remote, now verified | 13 keys; no HOME key: INPUT (⇥) is mapped to KEY_HOME and is the Home key in every legend; holding a key autorepeats (9.1). |
| More apps | Apps proposes 14 projector-sized apps beside the 5 installed ones (9.7); Home shows live session counts; Ambient became the idle state and an app. |
| Round-1 bugs | 21 round-1 defects, each with its fix, below. The generator now checks text against the safe area and against other text automatically. |
| "Even cooler" | New light details on Home, Cast, HDMI, Terminal and Apps, each drawn within section 2 and costed in section 10 (table below). |

### Round-1 bugs found and fixed

Found by reviewing every round-1 mockup at 1280x720 and by measuring the layer exports. The
second column names the round-1 file in `round1/mockups/`.

| # | Screen | Bug | Fix |
|---|---|---|---|
| 1 | 01 Home | The lit ray was aimed at the left point of the node ring, not its centre, so it met the ring off-axis, almost tangentially. | The ray is aimed at the node centre and stops 12 px short of it (ring radius 9 + 3 px gap). |
| 2 | 01 Home | The ray started 7 px outside the lens ring while the beam on the other side touches the ring: two rules on one lens. | Both meet the lens at its rim (the ray starts 3 px out, the width of the ring stroke). |
| 3 | 01 Home | Resting node dot at x 778, lit node ring centred at 787: moving focus shifted the node 9 px sideways. | Dot and ring are concentric at x 786; focus turns the dot into a ring, it does not move it. |
| 4 | 01 Home | The lit label sat 4 px right of the resting labels (name x 876 vs 872, status 878, icon 840 vs 838): the left edge of the column jumped on every move. | One icon centre (838) and one **ink** edge (872) for resting name, lit name and status line. Ink is measured on a raster (`ink_box()`); Pillow's `getbbox` reports the advance, not the ink, for the last glyph. Verified on the export: every label starts at x 872. |
| 5 | 01 Home | The resting soft bands faded out 20–40 px before their node dots, so the light never reached what it pointed at. | Bands run to the node; each node has a small bloom on the plane. |
| 6 | all | Up/Down key legend: both triangles were centred on their tips, so ▲ sat 4 px higher than ▼. | Triangles are centred on their bounding boxes. |
| 7 | motion | The label cross-fade drew the resting and the lit sprite on top of each other ("HDMI" over "HDMI", doubled text in three keyframes). | One sprite per label box at a time: old state at 35 %, new state at 60 %, new state at 100 % (three 15 fps steps, same cost). Checked in `qa/motion-keyframes.png`. |
| 8 | 03 Cast | "luxmips" (baseline 400) and the address (baseline 402) on one row had different baselines. | Gone with the redesign; runs that share a line now share a baseline and align on ink. |
| 9 | 03 Cast | Custom laptop command and port numbers, listed out of order ("picture 7322 · sound 7321"). | Removed: Cast is phone mirroring. |
| 10 | 05 Picture, 09 Quick panel | Keystone read −4 but the thumb sat at −9.6 (fraction 0.38 of −40…+40). | The thumb position is computed from one value (`KEYSTONE`), fraction 0.45. |
| 11 | 05, 09 | Near zero the centre tick and a 1–2 px amber sliver crowded the thumb ring. | Zero is two short ticks above and below the track, outside the ring; no fill sliver under 4 px. |
| 12 | 07 About | A short beam into the About lens started in mid-air at x 428, 22 px after the light path ended and 268 px higher: two disconnected beams. | About's lens is a mark, not a path: no beam. |
| 13 | 07 About | The spectrum "fan" floated detached at x 900–1216, connected to nothing. | Replaced by five crisp 20 px spectral strokes under the build line, a small echo of the splash. |
| 14 | 07 About | With real values the Wi-Fi value runs past the right margin (to x 1226) and the loader value collides with "Packages". | Rows re-paired: Loader and Wi-Fi full width; value columns are computed from the widest key, not fixed. |
| 15 | 07 About | Hint line said "BACK Home" and "HOME Home": the same thing twice (and the remote has no HOME key). | One legend: BACK Home. |
| 16 | 06 System | With real kernel strings the value column comes within 8 px of "LuxMIPS, previous kernel". | Label "Previous kernel", values "7.4.0-rc2 · drm1" / "7.4.0-rc2 · audio1-uart1"; the full string is in the help line. |
| 17 | 05–07 Settings | The System icon was a download arrow (reads as "updates") and the Picture icon read as a radio. | System is a chip; Picture is a frame with a half-lit disc (brightness and contrast). |
| 18 | 04 Media | The page track ran 28 px below the last row's line (to y 596 instead of 568). | The track ends on the last row line; the thumb is 7/23 of it. |
| 19 | 08 Ambient | The date's right edge sat 17 px right of the clock's ink: the clock was aligned on its advance, the date on its origin minus 6. | Both right-aligned on measured ink; both end at x 1201. |
| 20 | 09 Quick panel | The scrim's linear 110 px ramp showed Mach bands (visible vertical edges near x 760 and 870); Up/Down had no legend. | Smoothstep ramp over 150 px; a D-pad legend "Adjust". |
| 21 | all | Stale placeholders: kernel "audio1-uart1" as current, loader "chime4096-r2", Wi-Fi "LuxNet", 192.168.1.37, "12 (prism)" packages, "23 M of 60 M", a HOME key legend. | Current values: kernel 7.4.0-rc2-vf320-drm1, CPU 1188 MHz, loader stickfota (2026-11-16), host luxmips, current DHCP address and Wi-Fi network, 3 packages (the three `build-rootfs.sh` registers), MemTotal 60420 kB (59 M), zram swap 96 M; INPUT is the Home key. |

### New light, and how each piece is drawn

| Where | Detail | Layer and mechanism | Cost |
|---|---|---|---|
| Home | The lit ray runs from warm white at the lens to the destination's colour at the node. | Graphics: the line rasteriser lerps colour along its length. | Same as a plain line. |
| Home | The focused node becomes a tiny lens: ring plus core dot. | Graphics: 20x20 px, part of the node redraw. | Nil. |
| Home | A faint pool of the ray's colour behind the focused label. | Plane: a pre-rendered "pool" patch per destination, blended like the fan patch. | +2 × 34 KB byte blend per frame for 6 frames (section 10 item 3). |
| Home | Chromatic fringe on the lens: red just outside the ring, blue just inside; a glint where the fan leaves the glass. | Plane: part of the Home still. | Nil. |
| Home | The idle photon passes through the lens, travels along the lit ray and the node answers with a small expanding ring. | Graphics: the 48x8 photon sprite, 5 pre-rotated variants; a 48x48 px ring box. | < 2 300 px per frame for 1.2 s every 6 s. |
| Home | The date shares the baseline of the last destination; clock, date and hints share one ink edge at x 64. | Layout. | Nil. |
| Cast, HDMI | The dashed trace starts at the device that will send the picture: a phone on Cast, a laptop on HDMI. | Graphics: one icon. | Nil. |
| Terminal | The waiting screen projects its own command: beam, a small lens, a cone of light onto the QR card, the card's spill on the wall. | Plane: cone and spill in the still. Graphics: the card. | Card 213 000 px once (~21 ms). |
| Terminal | The highlighted pane's header is lit like a focused row: light path from the nearest screen edge, plate behind the header, the line's spill on the wall below. | Graphics: same sprites as Settings. Plane: one spill patch per pane position. | 45 000 px once per highlight move, plus a 17 KB patch blend. |
| Terminal | Hollow cursor in panes that are not highlighted (the desktop convention for an unfocused window); a fade at the right edge of strip panes says "cropped". | Graphics: alpha at draw time. | Nil. |
| Apps | Elements are glass: the rail's light enters each at its rim; the focused element becomes a lens (double ring) with a halo. | Graphics: segments and rings. Plane: a 70x70 plane-px halo patch. | ~25 000 px per move. |
| Leaving | The leave bar fills with light, not with a coloured block: the beam's three strokes run toward a ring that lights at 100 %. | Graphics: one line growing in a 300x40 px box. | ≤ 3 000 px per frame. |
| About | Five crisp spectral strokes under the build line. | Graphics. | Nil. |

### Checks added to the generator

- **Text QA** on every still: each text run's ink box must lie inside the safe area and must
  not touch another run (gap < 7 px on the same line is reported). It caught five overflows in
  round-2 drafts (About Wi-Fi value, the quick-panel legend twice, two Cast status lines) before
  they shipped; the final set reports clean.
- **QR decode** of the rendered screens with two independent decoders (`zbarimg` and OpenCV
  5.0), including simulated phone frames: results in 9.6.2 and `mockups/qa/qr-decode.txt`.

## 1. Concept

**The menu is an optical bench, and focus is light.** The boot splash shows a beam entering a
lens and leaving as a spectrum. LuxMenu keeps that picture on screen and makes it work: one
beam enters from the edge of every screen and travels, through each level you have chosen, to
the thing that has focus. On Home it passes the lens and leaves as the ray of the chosen
destination. In Settings it runs under the chosen category, bends across the gutter and lights
the line under the focused row. In Apps it runs along a rail of optical elements to the one in
focus. In the Terminal it lights the header of the session you should be watching. When you
hold BACK to leave, the same light fills the bar. You can always find the focus, and the path to
it, by following the light.

Mood: a dark room with one lamp on. Warm white type, amber for anything active, the spectrum
used sparingly as signal colours. Nothing is built from panels or tiles; everything is a line, a
ring, a glow or a word. That is a taste decision and a hardware decision at once: projected
blacks cannot show dark-on-dark surfaces, and this CPU cannot repaint them. Two things are
deliberately content, not chrome: the terminal (in its Ashen Ember scheme) and the QR card (the
one light surface, see 6.4).

## 2. The rule that makes it buildable: soft below, crisp above

| Layer | Holds | Format | Who redraws it |
|---|---|---|---|
| **Video plane** (below) | everything soft: lens halo, beam glow, spectrum fan, section colour wash, ambient light, the terminal background, any running picture | 640x360 YCbCr 4:2:0, stretched to 1280x720 by the hardware scaler | pre-rendered; the CPU copies at most a small patch |
| **Graphics layer** (above) | everything crisp: text, hairlines, rings, icons, the light path, terminal cells, the QR code, three small gradient sprites | 1280x720 ARGB8888, per-pixel alpha, transparent where empty | small dirty rectangles only |

Consequences used throughout this document:

- Soft content loses nothing at half resolution, so the plane costs 0.35 MiB per picture and a
  whole-screen dissolve is a 0.35 MiB byte blend, not a 3.5 MiB one.
- The graphics layer is mostly transparent (1.5–15 % of its pixels on menu screens, 11–20 % on
  terminal screens, measured on the mockups). "Erasing" is writing zeros; no background copy
  is kept. A terminal cell with the default background is transparent: the plane shows the
  scheme's background colour through it.
- The QR code must be on the graphics layer: on the plane it would be stored at half
  resolution and blurred by the scaler.
- Fades of the whole interface are one write to the graphics global-alpha register per frame.
- The mockup generator follows the same split. For every screen it writes the plane as the
  device would store it (`mockups/layers/*-plane-640x360.png`, 8-bit video range, 4:2:0,
  dithered) and the graphics layer (`*-graphics-argb.png`), then blends them.
- Apps such as DOOM II own the display while they run (luxdoom switches the framebuffer to a
  432x200 mode and lets the graphics layer's scaler stretch it); the menu stops drawing and
  restores its own mode when the app ends (14, item 11).

Planning rates for the cost columns (pessimistic, to be measured on the device): opaque
writes 10 Mpx/s (the uncached framebuffer figure of ~45 MB/s from
`luxmips/src/luxcast/README.md`), alpha blends 4 Mpx/s. Budget per animation frame:
**40 000 blended pixels at 30 fps** (10 ms of a 33 ms frame). One-shot redraws up to
300 000 px are allowed when they are hidden behind a fade.

## 3. Direction

**Prism** (formerly A) is the design. The splash, alive: beam, lens, and five rays that fan out
to the destinations, one spectral colour each. Reasons it won, unchanged from round 1: it could
not belong to another product; its focus idea (the light path) scales down to lists, rails and
terminal panes; it spends the free hardware where it shows; it stays dark.

Meridian (formerly B) is not carried further. Its large thin clock lives on in Ambient.

## 4. Layout system

Canvas 1280x720, origin top left, 8 px base unit.

| Item | Value |
|---|---|
| Safe margins | 64 px left and right, 40 px top, 34 px bottom. Nothing you must read or operate sits outside them; terminal text included. |
| Deliberate bleed | Only the beam touches the screen edge. If keystone correction crops a few pixels, it still reads as "light coming in". |
| Header band | y 40–112. Wordmark or section lens at x 64–100, title baseline y 86, status right-aligned to x 1216, baseline y 84. |
| Body | y 150–640. |
| Hint line | key legends, baseline y 678, key boxes y 656–686, starting at x 64. |
| Home | Lens centre (368, 352), radius 66. Five destinations at y 156 + 98·n (156 … 548). Node centres at x 786, icon centres at x 838, label ink edge at x 872. Clock and date ink edge at x 64; the date shares the baseline of the last label (y 561), the clock sits 42 px above it. |
| Cast, HDMI | Lens (368, 344), source icon at x 92, text column x 560–1216: caps line y 176, title y 244, sub-line y 284, content y 312–520, status y 574, cross-reference y 612. |
| Running picture | Info line baseline y 678 from x 64; leave bar right-aligned to x 1216 on the same baseline; a bottom scrim (alpha 0 → 72 % over y 560–720) behind both. |
| Terminal, waiting | Lens (150, 359) r 28, QR card x 296–758, y 128–590, caption y 624; text column x 822–1216. |
| Terminal, panes | A pane is a box inside the safe area: header baseline +24, lit line or hairline at +38, cell grid from +48. Gutter 32 px between columns, 22 px between rows. One: (64, 40, 1216, 686). Two: 560 px wide each. Four: 560 × 312. Five or more: main (64, 40, 1216, 474), strip y 500–686, four panes of 270 px with 24 px gutters. |
| Apps | Detail band: caps y 166, name y 226, description y 264, leave reminder y 296. Rails at y 374, 476, 578 from x 96 to 1216; group name on the rail, baseline 14 px above it; six slots at x 340 + 146·n; names centred, baseline +58. |
| Settings | category column x 96–388 (icon centre x 108, text x 140, baselines y 204 + 64·n). Gutter x 388–468, reserved for the bend of the light path, never holds text. Page column x 496–1216. Row pitch 78 px (controls) or 62 px (choices). Help block: caps label baseline y 594, one line of text baseline y 624. |
| Media | sources x 96–276, gutter 276–328, files x 352–800 (pitch 58, 7 rows), page track x 820, preview pane x 868–1216 with a 348x196 picture at y 172. |
| Quick panel | scrim from x 740 (smoothstep to full at x 890), content x 892–1216, row pitch 104. |
| First-launch hint | a 44 px high rounded box right-aligned to x 1216, bottom at y 686. |

Lists never scroll smoothly. They page: moving past the last visible row replaces all rows in
one redraw (section 10).

## 5. Typography

| Family | Licence | On this laptop | Used for |
|---|---|---|---|
| **Inter** (variable, optical size + weight) | SIL OFL 1.1 | `/usr/share/fonts/inter/InterVariable.ttf` | everything in the interface; already the splash and bootloader face |
| **Adwaita Mono** (Iosevka-based), Regular and Bold | SIL OFL 1.1 | `/usr/share/fonts/Adwaita/AdwaitaMono-{Regular,Bold}.ttf` | terminal cells; things you type or compare: addresses, versions, the command, the host key |

Interface scale (pixels at 1280x720). Two cuts only: Regular = weight 420, SemiBold = 620.

| Role | Size | Cut | Example |
|---|---|---|---|
| Hero | 52 | SemiBold | focused destination on Home, "Waiting for SSH", the focused app |
| Title | 36 | SemiBold / Regular | screen title; resting destinations on Home; the name to pick on Cast |
| Row | 28 | Regular, SemiBold when focused | settings rows, categories, values, status clock |
| List | 24 | Regular, SemiBold when focused | file names, choice options, sub-lines, the focused app's name on a rail |
| Small | 22 | Regular | hints, help text, status, metadata, app names. **The minimum for lowercase.** |
| Micro caps | 18 | SemiBold, +0.11 em tracking, capitals only | group labels, key legends. **The minimum for capitals.** |
| Clock | 92 and 196 | weight 220 / 180, digits and colon only | Home, Ambient |
| Mono | 22, 24 | Regular | values, the command, the host key |

Why 22 px is the floor: Inter's x-height is 0.55 em, so 22 px gives 12 px. On a 2 m wide
picture one pixel is 1.56 mm; 12 px is 19 mm, which is 21 arc minutes at 3 m. On a small 1.2 m
picture it is still 13 arc minutes. Comfortable reading starts near 10–12.

### 5.1 Terminal type

Adwaita Mono's advance is exactly 0.6 em and its x-height 0.52 em, so the cell width fixes the
size. Two cell sizes, two atlases each (Regular, Bold):

| Cell | Font size | x-height | Used in | Grid |
|---|---|---|---|---|
| **L** 13 × 26 px | 21.67 px | 11.3 px | one session; the main pane with five or more | 88 × 23; 88 × 14 |
| **M** 11 × 23 px | 18.33 px | 9.5 px | two sessions; 2 × 2; the strip | 50 × 26; 50 × 11; 24 × 6 (cropped) |

Readability from 3 m. One pixel is 1.17 mm on a 1.5 m wide picture and 0.94 mm on a 1.2 m one;
one arc minute at 3 m is 0.87 mm.

| Cell | x-height on 1.5 m picture | on 1.2 m picture |
|---|---|---|
| L | 13.2 mm = 15 arc min | 10.6 mm = 12 arc min |
| M | 11.1 mm = 13 arc min | 8.9 mm = 10 arc min |

**Terminal minimum: Adwaita Mono 18.33 px, x-height 9.5 px (cell 11 × 23).** It stays at or
above 10 arc minutes from 3 m on any picture 1.2 m wide or wider. There is no smaller terminal
size; a fifth session does not shrink the others, it goes to the strip. The interface floor
(Inter 22 px) is unchanged.

Rules: tabular figures (`tnum`) for every number that changes; file names are cut with an
ellipsis in the middle so the extension survives; never more than two sizes in one row; runs
that must line up are aligned on measured ink, not on glyph origins.

On the device no font engine is needed. Glyphs are rasterised on the laptop into 8-bit
coverage atlases at exactly these sizes. Coverage: Basic Latin, Latin-1 and Cyrillic for the
Row, List, Small and both terminal sizes (file names, Wi-Fi names and terminal output are user
data); ASCII for the rest. Box drawing (U+2500–257F) and block elements (U+2580–259F) are drawn
per cell as lines and rectangles, so they join across cells at any size.

## 6. Colour

| Token | Hex | Use | Contrast on black | With a 1.5 % veil |
|---|---|---|---|---|
| Ink | `#FFF0DA` | primary text, focused text | 18.3 : 1 | 14.4 : 1 |
| Beam | `#FFF4E4` | the light path, the leave bar's fill | 18.8 : 1 | 14.8 : 1 |
| Lux | `#FFD696` | lens ring, selected category, the focused rail's group name (the splash amber) | 14.9 : 1 | 11.8 : 1 |
| Amber | `#F5A63C` | active controls: slider fill, chosen radio, activity dot | 10.1 : 1 | 8.1 : 1 |
| Dim | `#BEAC94` | secondary text, resting rows | 9.3 : 1 | 7.4 : 1 |
| Mute | `#948572` | tertiary: labels next to a brighter value, proposals | 5.7 : 1 | 4.7 : 1 |
| Line | `#463D33` | resting hairlines | 1.9 : 1 | 1.7 : 1 |
| Wall | `#050403` | plane black | | |

### 6.1 Spectrum: one wavelength per destination

Five, identical to the splash, in spectral order, so Home's fan is the splash's fan:

| Cast | HDMI | Media | Apps | Settings |
|---|---|---|---|---|
| `#FF6054` | `#FFBE5C` | `#78E4A0` | `#60AAFF` | `#AC7CFF` |

Apps may carry their own accent for their section line. The Terminal's is cyan `#68D6CE`: it
sits between the splash's green and blue and matches Ashen Ember's cyan family, so the app's
wavelength and its content agree. `luxfetch` prints its own six-colour bar; that is terminal
content and is not a destination colour.

### 6.2 Ashen Ember (terminal cells)

The Konsole scheme used for every terminal rendering. Our renderer has more than 16
slots, so it shows the scheme exactly: default background and foreground, a separate intense
foreground, 8 normal, 8 intense and 8 faint colours.

| | Background | Foreground | Foreground intense | Foreground faint |
|---|---|---|---|---|
| | 12,14,16 | 245,243,239 | 250,248,244 | 232,229,224 |

| Index | 0 black | 1 red | 2 green | 3 yellow | 4 blue | 5 magenta | 6 cyan | 7 white |
|---|---|---|---|---|---|---|---|---|
| normal | 74,80,86 | 200,51,41 | 78,178,56 | 220,183,72 | 91,128,186 | 180,117,201 | 78,171,179 | 190,184,176 |
| intense (8–15) | 112,118,124 | 236,75,60 | 123,193,93 | 233,186,99 | 118,161,201 | 196,145,216 | 112,194,185 | 223,216,207 |
| faint | 92,98,104 | 199,72,50 | 107,163,77 | 203,159,79 | 93,132,169 | 166,120,184 | 88,163,156 | 172,167,160 |

SGR handling: 30–37/40–47 normal; 90–97/100–107 intense; bold with a normal colour shows the
intense colour in the Bold cut (as `luxfetch`'s `1;33` expects); bold with the default colour
shows foreground intense; 2 (faint) uses the faint row; 7 swaps foreground and background
(busybox `top`'s column header); 256-colour and truecolour requests map to the nearest of the
16. The background is drawn by the plane, so a default-background cell costs nothing.

### 6.3 Ashen Ember on the Linux console (tty1)

The Linux VT has 16 palette slots and no separate default colours: the default foreground is
slot 7, the background slot 0, bold adds 8. So the console gets the closest 16-slot version:

| Slot | 0 | 1–6 | 7 | 8 | 9–14 | 15 |
|---|---|---|---|---|---|---|
| Ashen Ember entry | Background 12,14,16 | normal 1–6 | Foreground 245,243,239 | intense black 112,118,124 | intense 1–6 | Foreground intense 250,248,244 |

What is lost: the scheme's normal black (74,80,86) becomes the background, its normal white
(190,184,176) becomes the foreground and its intense white (223,216,207) becomes foreground
intense; faint is not available. Text that asks for black on the default background is then
invisible, which the Konsole scheme avoids; nothing in LuxMIPS prints that.
`56-console.sh`'s banner (`0;40;37`, cyan headings `1;36`) lands exactly on slots 0, 7 and 14.

Kernel command line (applies from the first line of boot):

```
vt.default_red=12,200,78,220,91,180,78,245,112,236,123,233,118,196,112,250
vt.default_grn=14,51,178,183,128,117,171,243,118,75,193,186,161,145,194,248
vt.default_blu=16,41,56,72,186,201,179,239,124,60,93,99,201,216,185,244
```

Or at run time per console with the Linux OSC P sequence, one `ESC ] P n rrggbb` per slot
(n in hex): `printf '\033]P00c0e10'` … `printf '\033]PFfaf8f4'`, then `printf '\033[2J'`.

### 6.4 Notes for projection

- No pure white. On menu screens the brightest thing is a 2 px line. Measured: mean
  luminance 4.8–6.9 % on menu screens; pixels above 60 % luminance under 2.6 %.
- **The one light surface is the QR card**: `#C4BAAA` (~72 % luminance) with modules in
  `#0A0908`. A scanner needs dark modules on a light field; an inverted code (light on dark)
  would suit the design but is not read by every phone camera. To keep it from being a white
  panel it is presented as the projector's own light: a cone from a small lens falls on it and
  it spills softly onto the wall. The waiting screen measures 18 % mean luminance because of
  it. After 60 s without a key the card dims to ~55 % (still above 10 : 1 contrast).
- Terminal screens sit at 9–15 % mean luminance; that is the content (busybox `top`'s inverse
  header is a bright bar in any terminal).
- Line (`#463D33`) is decoration only. It may vanish on a washed-out wall and nothing breaks.
- Spectrum colours never carry small text alone, except the one status line under the
  focused destination on Home, which is mixed 45 % toward Ink.
- Blue and violet are the weakest on an LED projector; they are used for glows and 3 px ticks,
  never for words.
- Dark gradients on the plane are stored with ±1 code value of dither.

## 7. Focus and selection

One rule, four signals, so that focus survives a bad wall, colour blindness and a greyscale
test (`mockups/qa/grey-overview.png`):

1. **The light path ends there.** A 2.2 px Beam line with two faint wider strokes around it
   (6 px at 13 % and 11 px at 5.5 % alpha — constant alpha, no blur) from the nearest screen
   edge to the focused item, with a 4 px dot at each bend. It never crosses text or the inside
   of a ring: it enters lenses and rail elements at their rim.
2. **The line under the focused row is lit**; resting rows have a Line-coloured hairline.
3. **The text changes cut and colour**: SemiBold Ink instead of Regular Dim.
4. **A plate of light** rises 40–60 px above the lit line (a vertical alpha ramp of Lux, peak
   11–14 %). It is a small ARGB sprite stretched sideways.

The same rule in the new places:

| Where | Path | Lit line | Text | Plate |
|---|---|---|---|---|
| Home | beam, lens, ray | the ray, with the node as a small lens | hero cut | the ray's glow and the colour pool on the plane |
| Apps | along the focused rail, through elements, to the focused element | the rail segments up to it | group name in Lux; app name SemiBold | the element's halo on the plane |
| Terminal panes | from the nearest screen edge (left column from the left, right column from the right) | the header line of the highlighted pane | `root` SemiBold, address Ink | behind the header |

| State | Looks like |
|---|---|
| Focused | all four signals above |
| Selected, focus elsewhere (the open category, the active source) | Lux-coloured SemiBold text; the light path passes under it |
| Chosen value (radio, option) | Amber dot or filled ring; brightness of the text does not change |
| Disabled or locked | Mute text and a lock glyph; the path can land on it, OK explains why it is locked |
| Terminal pane with new output that is not followed | an amber dot in its header for 2 s |
| Not installed (Apps) | a dashed ring and Mute text (in the mockup: a proposal) |

Two holds, two meanings, never confused: **OK held 2 s confirms** a dangerous action (start the
vendor firmware, install a kernel, power off; an arc grows around the row's ring); **BACK held
1 s leaves** (9.1.1). Releasing early cancels both.

## 8. Iconography

2 px strokes (2.2–2.4 px when focused) on a 24 px box, round ends, no fills except dots; built
only from circles, arcs and straight rays, like figures in an optics textbook. Icons always sit
beside a word, never instead of one. Set drawn in the generator (`icon()`): cast, hdmi, media,
apps, ambient, settings, wifi, picture, sound, system, about, power, videos, music, photos,
folders, lock, usb, chevrons (four directions), and for Apps: terminal, monitor, pattern, lamp,
timer, slides, speed, prism (the package manager), drop, remote/phone, games, flame (DOOM II),
radio, sketch, logs, stick, backup, laptop, key. Key legends are outlined boxes with the key's
name in micro caps; the D-pad is drawn as two or four small triangles, each centred on its own
bounding box. "Hold BACK" is drawn as the BACK legend followed by the leave bar in miniature
(a short track, partly lit, and its end ring).

## 9. Screens, states and keys

### 9.1 The remote, and keys that mean the same thing everywhere

The remote (verified on the device) has 13 keys: POWER, MENU (≡), INPUT (⇥), the D-pad and OK,
PLAY/PAUSE, BACK (↩), VOL−, VOL+, MUTE. There is no HOME key and there are no number keys.
INPUT is mapped to KEY_HOME, so **INPUT is the Home key**; legends name it INPUT, as printed.
Holding a key autorepeats; holds are detected as "still down" through the repeats.

| Key | Action |
|---|---|
| INPUT | Home screen. From a running picture or an app: stop and go Home. |
| BACK, short | one level up along the light path; from the first level of a section, Home. Inside an app: the app's own meaning (9.1.1). |
| BACK, held 1 s | leave the app or the running picture; in menus, straight to Home (9.1.1). |
| MENU | quick panel "Picture & sound" over whatever is on screen (9.11). Pressed again: close. Apps that use MENU themselves (DOOM II's menu) get it; the quick panel is then one hold of MENU away. |
| VOL−, VOL+, MUTE | change volume and show the volume mark (9.12) for 1.5 s. Never moves focus. Apps may take them (DOOM II strafes and changes weapon). |
| POWER | power sheet (9.12). In Ambient: wake. |
| no key for 5 min on a menu screen | Ambient (9.10). Never during Cast, HDMI, playback, an app or a mirrored terminal. |

#### 9.1.1 Leaving: hold BACK

The rule, the same everywhere: **hold BACK for 1 second to leave**. A short BACK keeps the
meaning the current screen gives it.

| Where | Short BACK | BACK held 1 s |
|---|---|---|
| Menu screens (Home, Apps, Settings, Media lists, Cast and HDMI waiting) | one level up (Home: Ambient) | Home |
| An app with its own use for BACK (DOOM II: use; Terminal: unzoom, unpin, release "hold") | the app's meaning | leave, back to where it was opened (Apps, with focus on it; or Home) |
| An app without one (Terminal with nothing to undo, Monitor, Test pattern) | leave as well | leave |
| A running picture (Cast, HDMI, playback) | show the info line for 3 s with the leave legend; nothing stops | stop the picture: Cast and HDMI to their waiting screen, playback to the file list |

How it looks:

- **Leave bar** (`09-cast-picture.png`): the BACK legend, a 140 px track, the fill (the beam's
  three strokes) and an end ring that lights at 100 %, then where it leads ("Stop mirroring",
  "Apps", "Home"). Right-aligned on the hint line. It appears 200 ms after BACK goes down, so a
  short press never flashes it, and fills to 1 s; releasing early removes it at once and the
  short meaning applies. Over a picture it gets a 1 px dark outline and the bottom scrim.
- **Legend**: "BACK ━━○ Leave" in hint lines of app screens (`02-terminal-waiting.png`).
- **First-launch hint** (`03-terminal-one.png`): "BACK ━━○ Hold to leave Terminal" in a small
  dark rounded box, bottom right, 4 s, the first time each app opens (remembered per app), and
  again after the first short BACK that the app used for itself. The Apps detail band repeats
  the rule under every app's description.
- Apps that draw their own legend may draw their own bar in their own style, with the same
  timing: DOOM II shows "HOLD BACK TO EXIT" and a bar in its side bars, in Doom's font.

Timing on the device: rc-core reports BACK down, autorepeats while it is held, and up after the
NEC release timeout (~110 ms). A press counts as short if it is up before 1 s; the short meaning
is delivered on release, so it reaches the app ~110 ms later than a plain key would. Apps that
read the remote themselves declare `Leave=hold-back` in their entry and implement the rule
(DOOM II does); for all others the launcher implements it (14, item 11).

### 9.2 Navigation map

```
                 BACK / Left                                          any key
   Ambient  <-------------------  HOME  -----------------------------> (Ambient wakes to Home)
   (idle state; also an app)        |                 INPUT: Home from anywhere
        +-------------+-------------+-------------+-------------+
        |             |             |             |             |
      Cast          HDMI          Media          Apps        Settings
   waiting ->     no signal ->  sources ->     rails -> app   categories ->
   phone          laptop        files ->       (OK)           pages ->
   picture        picture       player           |            rows
                                                 +-> Terminal: waiting (QR)
                                                 |      -> 1 -> 2 -> 2x2 -> 5+ (by session count)
                                                 +-> DOOM II, Monitor, Test pattern, Ambient ...
   Hold BACK 1 s: leave the app or picture (menus: Home)   MENU: quick panel   VOL: volume mark
   An SSH login or a phone stream elsewhere: one-line notice, "OK to show" (opens it directly)
```

### 9.3 Home (`01-home.png`)

Contents: wordmark; Wi-Fi name and address; five destinations with one status line for the
focused one; clock and date; hint line. Order: the three ways a picture arrives (Cast, HDMI,
Media), then everything else you run (Apps), then configuration (Settings). The fan reads top to
bottom as the splash's red, amber, green, blue, violet.

**Where Terminal lives.** In Apps: it is a tool for some evenings, not a
way to put a picture on the wall every evening. It is first on the System rail, Apps remembers
it as the last app, Home's Apps line shows its live sessions ("5 apps · Terminal: 1 session"),
and an SSH login while the menu is open offers it directly.

**Where Ambient lives.** Ambient is not a place you go to do something; it is what the
projector does when nothing is chosen: (1) the idle state after 5 minutes on a menu screen,
(2) one key away from Home (BACK or Left, shown in the legend "BACK Ambient"), (3) an app for
starting it on purpose.

Five rays at 98 px leave a hero label (52 px name plus a 24 px status line) 30–35 px of air to
its neighbours; six would bring that down to 19–25 px (round 2 drafts tried it).

Status lines are live:

| Destination | Examples |
|---|---|
| Cast | "Mirror a phone over Wi-Fi" / "Anna's iPhone is mirroring" / "Not available yet" (no receiver built) |
| HDMI | "Laptop by cable · no signal" / "1920×1080 60 Hz from the laptop" |
| Media | "USB stick · 84 files" / "No USB stick" |
| Apps | "5 apps installed" / "5 apps · Terminal: 1 session" / "DOOM II · saved yesterday" |
| Settings | "Wi-Fi, picture, sound, system" / "Update ready on the USB stick" |

| Key | Action |
|---|---|
| Up / Down | previous / next destination; stops at the ends (the ray nudges 6 px and returns) |
| OK or Right | open it |
| Left, BACK | Ambient now |
| PLAY | resume the last file, if there is one |

### 9.4 Cast: a phone over Wi-Fi (`08-cast-phone.png`, `09-cast-picture.png`)

The plan: phones mirror with their own, standard screen mirroring; there is nothing to
install and nothing to type. The screen answers the three questions a person holding a phone
has: what do I open, what do I pick, does my phone qualify.

- The name to pick, set like a row of the phone's own device list: cast icon, **luxmips**,
  "this projector".
- How, per platform, two lines each: iPhone and iPad: Control Centre › Screen Mirroring.
  Android: Quick settings › Smart View or Screen cast (the names vary by maker; Pixel phones
  have only Google Cast, which LuxMIPS cannot receive).
- Status: "AirPlay and Miracast ready · an iPhone needs Example-WiFi". AirPlay needs the phone on
  the same network; Miracast connects directly over Wi-Fi Direct.
- A laptop? Use HDMI.
- On the left, the trace starts at a phone and runs to the dim lens; one photon crosses every
  2 s.

| State | Screen |
|---|---|
| Waiting | as mocked. Photon every 2 s; the green dot breathes. |
| Connecting | the beam shoots in from the phone, the lens lights; caption "Anna's iPhone" (the name the phone announces). |
| Receiving | fan blooms for 0.3 s, then the graphics layer fades to 0 and the picture owns the screen. |
| Picture running | nothing on screen. Short BACK or OK: the info line "Cast · Anna's iPhone · AirPlay · 1280×720 · 30 fps" for 3 s with the leave legend. **Hold BACK**: the leave bar fills, "Stop mirroring" (mocked at 0.6 s). MENU = quick panel. |
| Stream ended | graphics fade back in on the waiting state. |
| No Wi-Fi | title "No network", one row "Open Wi-Fi settings" with focus. |
| A receiver is missing | its column and its name in the status line are hidden. With neither: title "Not available yet", Home's Cast line says so. |

Keys while waiting: BACK and INPUT leave (receivers keep listening; a stream that arrives while
a menu is open shows "Anna's iPhone wants to show · OK to watch"). Nothing else is focusable.
Protected content (HDCP on Miracast, FairPlay video in AirPlay) cannot be shown; the screen says
so in one line instead of showing black.

### 9.5 HDMI: the laptop path (`10-hdmi-laptop.png`)

Same skeleton as Cast, accent amber, the trace starts at a laptop. Three numbered steps on
hairlines: cable into the HDMI socket; duplicate the display (Win+P · Super+P); best picture
1280×720 · 60 Hz (the panel's own size; 1080p is scaled down). Status: "Waiting for a signal ·
sound comes with the picture"; "A phone? Use Cast."

| State | Screen |
|---|---|
| No signal | as mocked. |
| Signal found | beam in from the laptop, caption "1920×1080 · 60 Hz", then the graphics fade out. |
| Unsupported mode | title "This mode is not supported", the mode in mono, hint "Try 1080p or 720p". |
| Copy-protected source | "This source is copy-protected; it cannot be shown" (HDCP is not implemented). |
| Picture running | short BACK or OK: the mode line for 3 s; hold BACK: stop, back to this screen; MENU quick panel. |

### 9.6 Terminal: SSH sessions on the wall

An app (Apps › System › Terminal). The projector becomes a large second screen of an SSH
session. Input stays on the laptop; the wall shows exactly what the laptop's terminal shows, in
Ashen Ember. The app's header accent is cyan.

#### 9.6.1 Waiting (`02-terminal-waiting.png`)

Shown when the app opens with no session. Left: the beam enters a small lens, which projects
the QR card. Caption: "Scan with a phone to copy the command". Right: "TERMINAL · LISTENING",
"Waiting for SSH", "Log in from a laptop on the same Wi-Fi. The session appears here, large.", the
command in a box (`$ ssh root@<projector-ip>`), the projector's name, the host key fingerprint
(so the first "authenticity of host" question can be answered by looking at the wall), and
"Port 22 · up to four on screen". Legends: BACK (hold) Leave, MENU, VOL.

#### 9.6.2 The QR code

| Decision | Value | Why |
|---|---|---|
| Content | plain text `ssh root@<projector-ip>` | Phone cameras offer "copy"; the person pastes it into a terminal app or sends it to the laptop. An `ssh://root@…` URI would open SSH apps directly but camera apps present it worse; it is a one-line option. |
| Symbol | version 2, 25 × 25 modules, error correction M, byte mode | `ssh root@` plus the longest IPv4 address is 24 bytes; 2-M holds 26, so every address gives the same size. M survives projector blur and keystone. |
| Module | **14 px**, whole pixels on the graphics layer | 13 mm on a 1.2 m picture, 16 mm on 1.5 m; code width 33–41 cm. The usual "distance ≤ 10 × code width" rule gives 3.3–4.1 m. |
| Quiet zone | **4 modules (56 px)**, part of the light card | the standard's minimum; the card is 462 × 462 px. |
| Colours | dark `#0A0908` on `#C4BAAA` | > 10 : 1, normal polarity (see 6.4). |
| Generated | on the device when the address changes (a small MIT-licensed encoder such as Nayuki's QR-Code-generator in C; ~1 000 lines) | drawn once: 213 000 px opaque, ~21 ms, behind the screen fade. |

The 2 × 2 layout's free slot repeats the code at **9 px** modules (card 297 px) next to the
command: "Room for one more".

**Verified by decoding the renders** (`mockups/qa/qr-decode.txt`). Decoders: `zbarimg` and
OpenCV 5.0 `QRCodeDetector`. Each case is saved as JPEG q72 and decoded from the file. Phone
cases model a scanner that analyses a 1280 px wide preview frame over a 65° field: the picture
is scaled by 1280 / (1.274 × distance) × (picture width / 1280), then keystone, defocus, a light
veil (room light on the wall) and sensor noise are applied.

| Code | Case | Camera px per module | zbarimg | OpenCV |
|---|---|---|---|---|
| Waiting (14 px) | full render | 14.0 | OK | OK |
| | 640x360 | 7.0 | OK | OK |
| | phone at 2 m, 1.2 m picture | 6.6 | OK | OK |
| | phone at 3 m, 1.5 m picture | 5.5 | OK | OK |
| | phone at 4 m, 1.5 m picture | 4.1 | OK | OK |
| | phone at 4 m, 1.2 m picture | 3.3 | OK | OK |
| 2 × 2 invitation (9 px) | full render / 640x360 | 9.0 / 4.5 | OK | OK |
| | phone at 2 m / 3 m | 4.2 / 3.5 | OK | OK |
| | phone at 4 m, 1.5 m / 1.2 m picture | 2.6 / 2.1 | OK | fails |

The waiting screen's code, the one that has to work across the room, decodes in every case with
both decoders. The invitation is for people near the wall. These are simulations; a test with
two or three real phones on the wall is still owed (14, item 13).

#### 9.6.3 Layouts and sizes

| Sessions | Layout | Grid per pane | Mockup |
|---|---|---|---|
| 1 | full safe area | **88 × 23** (cell L 13 × 26) | `03-terminal-one.png`: `luxfetch`, `uptime`, `ls`, a prompt; the first-launch hint |
| 2 | side by side, 560 px each, 32 px gutter | **50 × 26** (cell M 11 × 23) | `04-terminal-two.png`: busybox `top` left, a shell right (highlighted) |
| 3–4 | 2 × 2, 560 × 312 each | **50 × 11** (M) | `05-terminal-grid.png`: three sessions; the fourth slot invites |
| 5–8 | main pane 1152 × 434 + strip of four 270 px panes | main **88 × 14** (L); strip 24 × 6 (M, cropped) | `06-terminal-many.png` |
| 9+ | the login works, but is not mirrored; the relay prints "The wall is full; this session is not shown." | | |

Sizes follow the wall, not the laptop. While a session is mirrored its pty is set to the
smaller of the laptop window and the pane grid in each direction; a smaller laptop window
leaves part of the pane empty (drawn from the top left). When the layout changes (someone joins
or leaves) the visible panes' ptys are resized once (SIGWINCH, debounced 1 s) and programs
redraw. Strip panes are not resized: they show the bottom-left 24 × 6 cells of their grid with
a fade at the right edge. This is the same trade tmux makes with several clients; the login
notice says so (9.6.6).

Each pane header: a small ring (lit: Lux ring with a core), `root`, `from`, the client address
in mono, and on the right the grid size and the session length in minutes ("12 min", updated
once a minute). Strip panes show only the ring, the address and the activity dot.

#### 9.6.4 Which pane is highlighted

The highlighted pane gets the light: the path from the nearest screen edge along its header
line, the plate behind its header, the spill on the wall, a solid block cursor. Others get a
hairline, Dim text and a hollow cursor.

Rule: **the pane that received output last is highlighted, counting only output that follows a
key typed in that session within 1 s.** The relay passes the menu the time of each keystroke,
never the keys. So the person who is typing is the one the room watches, and programs that
redraw on their own (`top`, `ping`, a log) cannot steal the light; they get the 2 s amber dot
instead. If nobody has typed for 10 s, plain newest output wins. The highlight moves at most
once per 0.8 s. Arrow keys pin it (15 s without a key releases the pin). With five or more,
the session that typed last is promoted to the main pane after it has been typing for 2 s.

#### 9.6.5 Keys inside the app

| Key | Waiting | 1 session | 2–4 sessions | 5–8 sessions |
|---|---|---|---|---|
| Up / Down / Left / Right | — | — | move the highlight to the neighbouring pane; pins it | Up/Down: main ↔ strip; Left/Right: along the strip, paging after the fourth |
| OK | — | show the invitation (small QR and command) at the bottom right for 10 s, for a second person | zoom the highlighted pane to the full screen (88 × 23); OK again: back to the split | promote the highlighted strip pane to the main pane |
| PLAY | — | hold the wall: it keeps the current picture of the highlighted pane while the session goes on ("held" in its header); PLAY again catches up | same | same |
| BACK, short | leave | release "held" or the pin; else leave | unzoom, release "held" or the pin; else leave | release; else leave |
| BACK, held 1 s | leave | leave | leave | leave |

Leaving never ends a session: the sessions continue on the laptops and the wall shows them
again when the app is opened. MENU, VOL, INPUT and POWER as everywhere. The terminal bell (BEL)
plays the "end of list" cue (section 11) at most once per second.

#### 9.6.6 How mirroring works, and privacy

- `dropbear` already starts each SSH login through `/etc/profile`. A hook there (a new file
  in `/etc/lux.d/`) runs, for interactive sessions only (a tty and `SSH_CONNECTION` set), the
  login shell under a small relay, `luxterm-relay`: it opens a second pty pair, runs the shell
  on it, copies pty output to the SSH channel and to the menu over a Unix socket
  (`/run/luxterm.sock`), copies the laptop's keys into the pty, and forwards window sizes.
- The menu runs one emulator per session all the time (parsing only, no drawing while the
  Terminal app is closed), so opening the app shows each session's current screen at once.
- At login the laptop sees one line: "This session is shown on the wall of luxmips. Type
  `nomirror` to stop." `nomirror` detaches the session from the wall; `ssh -T` sessions (scp,
  rsync, scripts) are never mirrored. Passwords typed at prompts are not echoed by programs, so
  they do not reach the wall either.
- A login while something else is on screen never takes the screen: one line "SSH session from
  <client-ip> · OK to show" (OK opens the Terminal app directly). During Cast, HDMI, playback
  or another app the notice waits until it ends. Session end: "Session from <client-ip>
  ended", the layout reflows after 1 s.

#### 9.6.7 Feasibility: what drawing a terminal costs

A cell is drawn by clearing its rectangle (zeros: the plane's Ashen background shows through)
and writing its glyph from the coverage atlas as colour plus alpha. Because the cell is cleared
first, nothing is blended: every pixel is a straight write at the opaque rate (10 Mpx/s).
Cells with an explicit background are filled opaque and the glyph is mixed into that colour in
the same pass. Dirty rectangles are per row: the span from the first to the last changed cell,
found by comparing the emulator's grid with a shadow grid of what is on the wall.

| Event | Pixels | Time at 10 Mpx/s |
|---|---|---|
| A typed key echoed (glyph + cursor), L | 2 × 338 = 676 | 0.07 ms |
| One full row, L (88 cells) / M (50 cells) | 29 744 / 12 650 | 3.0 / 1.3 ms |
| Whole pane, L 88 × 23 / M 50 × 26 / M 50 × 11 | 684 000 / 329 000 / 139 000 | 68 / 33 / 14 ms |
| Scrolling by one line | the whole pane (no hardware scroll is assumed) | as above |
| Highlight moves | two header strips 560 × 40, blended | ~11 ms once, plus a 17 KB plane patch |
| Layout change | all panes, hidden behind the global-alpha dip of a screen change | ≤ 68 ms once |

Painting policy: at most 15 paints a second; each paint spends at most 12 ms (120 000 px):
rows changed since the last paint, bottom-most first (where the eye is). Typing and normal
command output fit in one paint. A flood (`cat` of a big file, `dmesg`) is parsed at full speed
but shown as successive frames, ~2.5 full L-screens a second; painting then takes at most 18 %
of the CPU and the session itself is never slowed by the wall. **At most N = 8 sessions** are
drawn: four full panes, or one main pane plus a strip of four. The cost of a full screen is the
same however it is split, because the panes share the same 1152 × 646 px.

Memory: grid plus shadow grid 88 × 23 × 2 × 8 B = 32 KB per session (no scrollback: the laptop
keeps it), 0.25 MiB for eight; the four terminal atlases 0.39 MiB. Not measured yet: the
emulator's parse rate on the 74Kc and dropbear's encryption rate, which bounds a flood anyway.

### 9.7 Apps (`07-apps.png`)

An optical bench: each group is a **rail**, each app an **element** mounted on it (a ring with
its glyph). Focus is the light along the focused rail to the focused element, which becomes a
lens: a double ring with a halo. Above the rails, the focused app in full: group and position
("GAMES · 1 OF 2"), its name at Hero size, its one-line description, and the leave rule ("Hold
BACK for a second to leave it, as in every app."); on the right "Installed" (green dot) or
"Proposal" (dashed ring). Rings are solid for installed apps and dashed for the rest (on the
device: available in the Prism repository but not installed; in the mockup: proposals, with a
legend). Mocked with focus on DOOM II.

| Key | Action |
|---|---|
| Left / Right | previous / next element on the rail; past the sixth slot the rail pages (the "+2 ›" marker) |
| Up / Down | previous / next rail; focus lands on the nearest slot, each rail remembers its own position; Down past the third rail pages to the next three groups ("Phone & sound · 1 more group ⌄") |
| OK | open the app; on a dashed ring: install it (asks once, OK held 2 s) |
| BACK | Home |

Scaling: six slots per rail, three rails per page, pages in both directions. Eighteen apps are
visible at once; the capacity is unbounded. A rail page is one redraw of a 1216 × 140 px strip
(~17 ms); a group page is the whole rail area behind a short dip.

**The app entry** is the file DOOM II already ships, `/usr/share/luxmips/apps/doom2.app`:

```
Name=DOOM II
Comment=Hell on Earth, id Software 1994
Exec=/usr/local/bin/doom2
Category=Games
Remote=yes
Leave=hold-back
Needs=/usr/share/games/doom/DOOM2.WAD
```

Name is the label, Comment the description line (≤ 70 characters), Category the rail, Exec
what OK starts. `Remote=yes`: the app reads the remote itself. `Leave=hold-back`: the app
implements hold-BACK-to-leave itself (otherwise the launcher does, 9.1.1). `Needs`: if the file
is missing, the element is shown dashed with "Needs DOOM2.WAD" instead of the description.
Proposed additions: `Icon=` (one of the built-in icon names or a 32 × 32 coverage bitmap; DOOM
II gets "flame") and `Accent=` (the app's section colour, Terminal's cyan).

| App | Rail | State | What it is, and why it suits this projector and this CPU |
|---|---|---|---|
| Test pattern | Picture | installed | grid, greys and colour bars for focus, keystone and brightness; a still on the plane |
| Ambient | Picture | installed | the idle state, on purpose (9.10) |
| Terminal | System | installed | 9.6 |
| Monitor | System | installed | CPU, memory, swap and Wi-Fi in large digits (the 92 px clock atlas), /proc read every 2 s |
| DOOM II | Games | **installed, real** | `luxdoom` (doomgeneric): Doom's 320x200 picture in a 432x200 framebuffer mode, stretched by the graphics layer's scaler, so it keeps its 4:3 look with black side bars; the bars carry the remote legend in Doom's font. ~17 % CPU plus ~8 % for sound, measured. |
| Lamp | Picture | proposal | the projector as a room light: one calm colour filled on the plane, dimmable; zero graphics cost |
| Timer | Picture | proposal | a countdown large enough for a talk (the 196 px digit atlas); a gentle last minute |
| Slides | Picture | proposal | photos and PDF pages from the USB stick, one key per slide; PDFs rasterised by the phone's browser when sent through File drop (no PDF engine on the 74Kc) |
| Packages | System | proposal | a front end for `prism`, the LuxMIPS package manager: install, remove, update |
| Speed test | System | proposal | Wi-Fi throughput between a phone's browser and the projector: will a cast fit? |
| Wi-Fi scan | System | proposal | networks, channels and signal around the projector (`wpa_cli scan_results`) |
| Logs | System | proposal | `logread`, newest first, in the L terminal size |
| Stick check | System | proposal | check and repair the USB stick's file system |
| Backup | System | proposal | settings and Wi-Fi to the USB stick and back |
| Retro games | Games | proposal | 8-bit consoles the way DOOM II does it: a small framebuffer mode at the console's own resolution, stretched by the hardware scaler for free; sound through `vf-play` |
| Web remote | Phone & sound | proposal | the phone as the remote with a keyboard: a page served by busybox `httpd`, keys into `uinput`, opened with a QR card like 9.6.2 |
| File drop | Phone & sound | proposal | send photos and films from a phone's browser straight to the USB stick |
| Radio | Phone & sound | proposal | internet radio with a quiet now-playing screen; MP3 decoding in software (load on the 74Kc not measured) |
| Sketch | Phone & sound | proposal | draw with a finger on the phone; strokes arrive over a WebSocket and are drawn as lines on the graphics layer |

### 9.8 Media (`11-media-browser.png`)

Three columns: sources (Videos, Music, Photos, Folders), files, one preview pane. The light
path runs under the source, bends in the gutter and lights the file row.

| Key | In sources | In files |
|---|---|---|
| Up / Down | change source; the file list is replaced after 150 ms of rest | move by one; past the end, next page of 7 |
| Right or OK | into the files | OK plays; Right does nothing |
| Left or BACK | Home | back to sources |
| PLAY | play everything in this source | play from here to the end of the list |

Preview pane, filled 400 ms after focus rests: photos show their embedded EXIF thumbnail or a
1/8-scale JPEG decode; videos show a sidecar `name.jpg` if present, otherwise the extension set
large in thin type; music shows title, artist and length. Below it, plain facts and one verdict
the device can honestly give from the container header: "Plays at full rate", "Will stutter
(1080p)", "Cannot play (HEVC)". There is never a grid of pictures.

Playback: one line at the bottom, the beam as the progress bar from the left edge to the
current position, time on the right; shown for 3 s after any key. Left/Right seek 10 s, OK or
PLAY pause. **Short BACK shows the line with the leave legend; holding BACK stops** and returns
to the file list with focus on the file (the leave bar reads "Stop"). A film is never stopped
by one stray press.

States: no stick — lens, dashed trace, "No USB stick", hint "Plug one in; it appears here by
itself". Reading — "Reading the stick…" with the photon. Empty source — "No videos here" and the
path stops at the source.

### 9.9 Settings (`12-settings-picture.png`, `13-settings-system.png`, `14-settings-about.png`)

Categories: Wi-Fi, Picture, Sound, System, About, Power. The page of the focused category is
already visible while focus is still on the category; Right or OK moves the path into it.

| Key | On a category | On a row |
|---|---|---|
| Up / Down | change category | change row |
| Right or OK | enter the page | sliders and options: Right = more / next. OK: act, or open a list |
| Left | nothing | sliders and options: less / previous. On other rows: back to categories |
| BACK | Home | back to categories |

Pages:

- **Wi-Fi** — current network with signal and address, then the networks found (paged), "Other
  network…". Passwords are typed on a D-pad grid: four rows of characters, the path lights the
  row, Left/Right walks it, OK types, PLAY switches case and symbols, a short BACK deletes (here
  the hold still leaves). The Web remote app, if built, offers the phone's keyboard instead.
- **Picture** — Brightness (0–100), Keystone (−40…+40, centred, zero marked above and below
  the track), Projection (Front / Rear / Ceiling), Aspect (Auto / 16:9 / 4:3), Test pattern.
  Changes apply while you move; there is no Apply.
- **Sound** — Volume, Menu sounds (Off / Quiet), Cast volume, Output test.
- **System** — "Start next time": LuxMIPS; Previous kernel; Vendor firmware, mapping to the
  loader's `auto`, `previous` and `hcrtos` policies (`scripts/vf320_boot_select.sh`).
  "Updates": Kernel and Bootloader rows show what is installed and, if a package is on the
  stick, what is offered. A new kernel is always started with the `trial` policy. The
  Bootloader row (stickfota · 2026-11-16) is locked; unlocking shows a full-screen warning that
  a hardware programmer must be at hand, and needs a 5 s hold.
- **About** — the mark, release and build (from `/etc/os-release`: Rolling (Lumen), build
  20261010.3), five spectral strokes, then Model, Kernel, Loader, CPU, Uptime, Memory, Swap,
  Address, Packages, Wi-Fi — the same facts as `luxfetch`. Read-only; the path stops at the
  category.
- **Power** — Standby, Restart, Power off, each a 2 s OK hold.

The help block under the rows always describes the focused row in one line. System is mocked
with focus on "Vendor firmware" while "LuxMIPS" is chosen: the amber ring is the choice, the
light is the focus.

### 9.10 Ambient (`15-ambient.png`)

A small lens low on the left, a wide soft five-band spectrum crossing the lower half, a large
thin clock and the date, right edges on one ink line. No hints, no status. Entered after 5
minutes without a key, from Home with Left/BACK, or from Apps. Any key wakes it to Home and is
consumed.

Static-image protection: once a minute the clock and date step to the next of 12 positions on a
slow loop (40 px horizontally, 24 px vertically), the bands lean a little differently, and
after 30 minutes the graphics global alpha drops to 60 %. After 2 hours: Standby (configurable).

### 9.11 Quick panel (`16-quick-panel.png`)

MENU from anywhere, drawn over the running picture: Volume, Brightness, Keystone, Aspect, "All
settings". The beam enters from the right edge, the nearest one. Up/Down row, Left/Right adjust,
BACK or MENU close; closes by itself after 8 s without a key. Over a mirrored terminal it covers
the right 390 px; the terminal keeps updating underneath.

### 9.12 Volume mark, power sheet, notices (no mockups)

- **Volume mark**: bottom right inside the safe area: speaker icon, a 240 px line with a ring
  thumb, the number in Row size. 340x56 px, Ink strokes with a 1 px dark outline. Appears at
  once, disappears at once after 1.5 s. It shares its place with the leave bar; the leave bar
  wins.
- **Power sheet**: POWER dims the graphics layer to 35 % with the global alpha and draws
  Standby (focused), Restart, Power off in the centre. A second POWER or a 2 s OK hold confirms;
  BACK cancels.
- **Notices**: one line above the hint line, Small size, with a spectral dot of the section it
  belongs to: "Anna's iPhone wants to show · OK to watch", "SSH session from <client-ip> · OK
  to show", "USB stick found", "Wi-Fi lost". Shown 4 s, at most one at a time.

## 10. Motion

Animations run at 30 fps (two refreshes per step) unless stated; register fades run at 60.
Easing is ease-out cubic from a table of five values (0.49, 0.78, 0.94, 0.99, 1.0). Nothing
moves unless a key was pressed, except the photon, the activity dot and Ambient. The preview
`mockups/motion-preview.mp4` (8.4 s; `.gif` at 640 px) shows items 1–5, 12, 13 and 18: focus
moving from Cast down to Apps on Home, the photon reaching the node, OK, Apps opening on
Terminal (the remembered app), OK again, and the Terminal app's waiting screen switching its
code on (`qa/motion-keyframes.png`: 16 frames).

| # | Animation | Timing | What is redrawn | Cost and why it is affordable |
|---|---|---|---|---|
| 1 | Home: ray swings to the next destination | 170 ms, 5 frames | graphics: clear and redraw one anti-aliased line inside the wedge between two neighbouring rays | ≤ 36 000 px of zeros plus ~1 500 px of line per frame |
| 2 | Home: labels trade places | 200 ms, 3 steps at 15 fps | graphics: two label boxes. **One sprite per box at a time**: old at 35 %, new at 60 %, new at 100 % | ≤ 72 000 px per step, ~18 ms inside a 66 ms step |
| 3 | Home: the old ray's glow and colour pool fade, the new ones light | 200 ms, 6 frames | plane: byte blend of the fan region (176 × 288 plane px, 76 KB) and of the two label pools (2 × 34 KB) | ~145 KB per frame, 3–4 ms; no graphics pixels |
| 4 | OK pressed: the lens (Home) or the element (Apps) answers | 90 ms, 3 frames | graphics: one expanding ring, ≤ 160x160 px box | ≤ 26 000 px per frame |
| 5 | Screen change | out 130 ms, hold ≤ 70 ms, in 170 ms | graphics global alpha 255→0→255; during the hold the old screen's rectangles are zeroed and the new screen drawn; the plane dissolves from the old still to the new one | register writes are free; plane dissolve 369 KB per frame, 11 frames; hidden redraw ≤ 250 000 px |
| 6 | Settings / Media: focus moves one row | 130 ms, 4 frames | rows swap once; the bend in the gutter swings | rows 92 000 px once; gutter ≤ 32 000 px per frame |
| 7 | Category changes | as 6, page column replaced after 150 ms of rest | page column 720x450 px once | 324 000 px, ~40 ms, one visible pop |
| 8 | Slider moves | immediate, key repeat 12/s | track box 340x34 px and the value box | 13 000 px per step |
| 9 | Hold-to-confirm arc (OK 2 s) | 2 s | 32x32 px box | 1 000 px per frame |
| 10 | List pages | immediate | file column 470x420 px once | 197 000 px, ~25 ms |
| 11 | Preview picture appears | after 400 ms rest | 348x196 px opaque blit plus four text lines | 68 000 px once |
| 12 | Photon (Home idle every 6 s; Cast, HDMI and Terminal waiting every 2 s) | Home: 0.6 s along the beam, 0.3 s along the lit ray, 0.25 s node answer; waiting screens: 0.9 s across | graphics: the 48x8 photon sprite (5 pre-rotated for the rays), then a 48x48 px ring box at the node | < 2 300 px per frame |
| 13 | Terminal waiting: entering | beam wipe 0.3 s after the fade-in, then the card switches on in one step | graphics: one line grows; card 462x462 px | card 213 000 px once (~21 ms), a deliberate single step: the projector "switches it on" |
| 14 | Cast / HDMI: picture arrives | beam wipe 0.5 s, lens 0.3 s, fan bloom 0.3 s, fade-out 0.3 s | line growth, lens core, a plane patch, then global alpha to 0 | as 1–5 |
| 15 | Terminal: output | ≤ 15 paints/s, ≤ 12 ms each | changed row spans (9.6.7) | ≤ 18 % CPU during floods |
| 16 | Terminal: highlight moves | 130 ms, 4 frames | frame 1: both header strips swap (plate, line, text cut); frames 1–4: the light path grows from the screen edge to the new pane; plane: spill patches blend | 45 000 px once, ≤ 12 000 px per frame, 17 KB plane blend |
| 17 | Terminal: session joins or leaves | as 5 | all panes repainted behind the dip | ≤ 684 000 px once, hidden |
| 18 | Apps: focus moves one element | 130 ms, 4 frames | old and new element boxes (80x80 px), their names, the lit rail segment grows; plane halo patch moves | ~25 000 px once, ≤ 4 000 px per frame |
| 19 | Apps: detail band | after 150 ms of rest | 1120x150 px | 168 000 px once, ~17 ms |
| 20 | Apps: rail pages | immediate | 1216x140 px | 170 000 px once, ~17 ms |
| 21 | **Leave bar** (hold BACK) | appears at 200 ms, fills to 1 000 ms at 30 fps, then item 5 | graphics: the bar box 300x40 px once, then the fill grows | ≤ 3 000 px per frame; over a picture, the bottom scrim sprite 1280x160 px once (205 000 px, ~50 ms, the frame after it appears) |
| 22 | First-launch hint | appears at once, 4 s, disappears at once | 380x44 px box | 17 000 px twice |
| 23 | Ambient | one step per minute | clock box 560x200 px | 112 000 px once a minute |
| 24 | Quick panel opens | 2 steps | scrim 540x720 px once, then the rows | ~390 000 px once (~40 ms), then 110 000 px |
| 25 | Volume mark | immediate | 340x56 px | 19 000 px per change |
| 26 | Lens breathing on Home (optional) | 4 s loop, 12 fps | plane: 24 pre-rendered 128x128 patches | 24 KB per frame |

Things deliberately not done: sliding panels, scaling text, blur, parallax, smooth scrolling
(of lists or terminals), full-screen wipes on the graphics layer, a blinking terminal cursor.

## 11. Sound

Optional, default "Quiet", never while a picture is running, never on plain focus moves.
Single bell partials from the boot chime's family (D4 293.66 Hz, A4 440 Hz, D5 587.33 Hz), 48 kHz
mono, peak −30 dBFS, through the existing `vf-play`.

| Cue | Sound | Length |
|---|---|---|
| OK / enter | D5, fast decay | 90 ms |
| BACK, and leaving after a hold | A4 | 70 ms |
| End of list, locked row, terminal bell | D4, two soft pulses | 140 ms |
| Stream arrives, SSH session joins | A4 then D5 | 320 ms |
| Hold confirmed (OK 2 s) | D4 + D5 together | 200 ms |

About 85 KB of PCM.

## 12. Assets and memory

Everything is rendered on the laptop by one script (to be derived from the mockup generator)
and shipped as data, except the QR code (made on the device when the address changes) and the
terminal cells.

| Asset | Size and format | Bytes in RAM |
|---|---|---|
| Plane stills: home, cast, hdmi, media, settings, apps, terminal-waiting, ambient (the terminal sessions use a flat fill) | 640x360, tiled Y + CbCr 4:2:0 (369 KB each), stored compressed | current and next: 0.74 MiB |
| Home fan patches: 5 lit states | 176 × 288 plane px (y 66–638 on screen), 76 KB each | 0.36 MiB |
| Home label pools: 5 | 250 × 90 plane px, 34 KB each | 0.17 MiB |
| Terminal spill patches: 8 pane positions | 280 × 30 plane px, 13 KB each | 0.10 MiB |
| Apps halo patch | 70 × 70 plane px | 0.01 MiB |
| Lens breathing loop (optional) | 24 × 128x128 plane patch | 0.58 MiB |
| Ambient loop (optional) | 640x360 MJPEG, 12 fps, 20 s | ~2.5 MB on storage; ~1 MiB decoder |
| Interface glyph atlases, 8-bit coverage | Inter 22 R, 24 R/SB, 28 R/SB (Latin + Cyrillic); 36 SB, 52 SB (ASCII); 18 caps; digits at 92 and 196; Adwaita Mono 22, 24 (ASCII) | ~0.8 MiB |
| Terminal atlases | Adwaita Mono R/B at cells 13 × 26 and 11 × 23; ASCII, Latin-1, Cyrillic (~330 glyphs) | 0.39 MiB |
| Home labels | 5 × 2 coverage sprites (resting 260x44, lit 420x90 with icon and status line) | 0.24 MiB |
| Sprites, ARGB8888 | lens rings (160, 96, 56, 40 px), wordmark in two sizes, focus plate 64x64, photon 48x8 + 5 rotations, bottom scrim 1x160 (stretched) | 0.22 MiB |
| Icons, 8-bit coverage | 42 × 32x32 in two stroke weights | 0.08 MiB |
| Terminal state | grid + shadow grid, 32 KB per session, 8 sessions | 0.25 MiB |
| Sound cues | 5 × 48 kHz mono 16-bit | 0.08 MiB |

| Item | MiB |
|---|---|
| Graphics layer, 1280x720 ARGB8888, single buffer (framebuffer's reserved memory) | 3.52 |
| Plane: two 640x360 buffers | 0.70 |
| Assets above, without the optional loops | 2.4 |
| Program, heap, thumbnail scratch, QR encoder | 2.0 |
| **Total** | **≈ 9** (≈ 11 with both optional loops) |

Not counted: one `luxterm-relay` process per mirrored session (a small static program; its
size is not measured), the shells and dropbear children that exist anyway, and a running app
(DOOM II brings its own memory and frees the menu's plane while it runs).

## 13. If a hardware effect turns out not to work

| Missing | The design degrades to |
|---|---|
| Graphics-over-plane blending | each plane still is pre-composed into the graphics buffer when a screen opens (hidden by the fade); dirty rectangles restore from a 16-bit copy of the still (1.76 MiB). Fan and pool patches become graphics blits: the glow switches in one step. Terminal cells with the default background are written as opaque Ashen background instead of zeros: same cost. |
| Software plane dissolve too slow | dip to black instead: plane global alpha down, swap, up. |
| Plane global alpha | hard cut of the plane while the graphics layer is at alpha 0. |
| Real vertical sync | keep 30 and 15 fps steps on a timer. Register fades cannot tear; small rectangles tear invisibly. A terminal flood may show a torn frame for 66 ms. |
| Opaque writes slower than 10 Mpx/s | the terminal paint budget stays at 12 ms and covers fewer rows per paint: floods look slower, typing does not. |
| No reliable key-up from the remote | hold detection falls back to "repeats keep arriving": the bar fills while repeats come, a gap of more than 250 ms counts as released. |

## 14. Hardware and system assumptions to verify before building

Ordered by how much of the design rests on them.

1. **Graphics layer blended over a live video plane with per-pixel alpha.** Today `luxcast-rx`
   switches the graphics layer off while the plane shows frames, and the plane's frames live
   in the framebuffer's own memory. `docs/linux/reverse/DE_VIDEO_PLANE.md` marks the layer
   order as a guess. Needed: both on at once, graphics on top, per-pixel alpha honoured
   (straight or premultiplied), and the plane reading from memory that is not the graphics
   buffer.
2. **Memory for the plane.** 0.7 MiB of physically contiguous memory the display engine can
   read, outside the graphics buffer.
3. **Graphics global alpha** (`0x18808308`, bits 7:0 and enable bit 16): written every frame
   without flicker; multiplies with per-pixel alpha (section 10 item 5 and 9.12 assume so).
4. **Patch updates of the plane while it is displayed** (items 3, 16, 26): either writing into
   the visible buffer is clean enough, or patches go to the back buffer followed by `vp_flip`.
   Patch regions must be tile-aligned (16x32 tiles, rows swapped); the sizes above are.
5. **Scaler quality at 640x360 → 1280x720** for dark gradients and the ±1 dither. Look at
   `mockups/layers/01-home-plane-640x360.png` on the wall before trusting the mockups.
6. **Fill rates** with a cached mapping plus flush. Sections 9.6.7 and 10 assume 10 Mpx/s opaque
   and 4 Mpx/s blended; every row there scales linearly. Whether a framebuffer-to-framebuffer
   copy (for hardware-free terminal scrolling) is cheaper than a repaint is not known.
7. **Vertical sync.** `FBIO_WAITFORVSYNC` currently returns on a timeout; tolerated (13).
8. **Plane global alpha** (`0x19c`), known from disassembly only; used only by the fallback.
9. **Remote holds.** Holding a key autorepeats (verified). Still to measure: the repeat
   interval and how soon after release rc-core reports key-up, which set the short-BACK latency
   (9.1.1) and the 2 s OK hold.
10. **Handing the plane between the menu and the picture owners** (cast receivers, HDMI path,
    player): one owner at a time, with a defined black frame in between.
11. **Handing the whole display and the remote to an app.** `luxdoom` switches the framebuffer
    to a 432x200 mode, puts the console into `KD_GRAPHICS` and reads every `/dev/input/event*`
    itself. The launcher must stop drawing, release the plane, and restore its 1280x720 mode,
    the plane and its last screen when the app exits (or is ended after a hold). For apps
    without `Leave=hold-back` it implements the hold itself: it grabs the remote (`EVIOCGRAB`),
    forwards keys through a `uinput` device, holds BACK back until it knows short from long,
    and ends the app (SIGTERM, then SIGKILL after 2 s) when the hold completes. Apps that change
    the display mode cannot show the system's bar; they must draw their own.
12. **Cast receivers do not exist on Linux yet.** AirPlay mirroring (UxPlay-based) and every
    other mirroring protocol need the hardware H.264 decoder, which the project
    plan puts first; Miracast also needs Wi-Fi Direct
    alongside the normal connection on the `8733bu`, which is unverified, and the plan defers it.
    The Cast screen hides what is not there (9.4). HDMI depends on HDMI RX, whose code in
    `golden-port/` has never run on the hardware.
13. **The SSH mirror relay and the QR card on a real wall.** `dropbear -R -p 22`
    (`/etc/lux.d/30-sshd.sh`) runs logins through `/etc/profile`; the relay, the socket protocol
    and `nomirror` are new code; the emulator's parse rate and dropbear's throughput on the 74Kc
    are not measured. The 462 px card at ~72 % luminance: check glare, and scan it with two or
    three phones from 2–4 m; the decoder results in 9.6.2 are simulations.
14. **Controls that do not exist on Linux yet**: brightness, keystone, flip and aspect, HDMI
    input, a video decoder for the player. The rows are hidden until their driver exists.
15. **Panel orientation.** Rows are stored bottom-up because the panel is mounted upside down;
    the renderer and the pre-rendered plane assets must both follow that.

## 15. Mockups and how to regenerate them

```sh
cd luxmips/tools/design
python3 luxmenu_mock.py            # 16 stills, layers, QA images, text QA, contact sheet, QR check (~1 min)
python3 luxmenu_mock.py --motion   # motion-preview.mp4 and .gif, keyframes (~50 s, needs ffmpeg)
python3 luxmenu_mock.py --qr       # only the QR decode check (zbarimg and/or OpenCV)
python3 luxmenu_mock.py terminal   # only the screens whose file name contains the word
```

Needs Python 3 with Pillow (with libraqm), numpy, scipy and `qrcode`, the fonts of section 5,
and for the checks `zbarimg` and/or OpenCV. `LUXMENU_MOCKUPS=DIR` writes elsewhere.

| File in `scratchpad/luxmenu-mockups/` | Shows |
|---|---|
| `00-contact-sheet.png` | all sixteen at half size, 4 × 4, in this order |
| `01-home.png` | Home, five rays, Apps focused (Terminal has a session) |
| `02-terminal-waiting.png` | Terminal, no session: the QR card and the command |
| `03-terminal-one.png` | one session, 88 × 23: `luxfetch`, `uptime`, `ls`; the first-launch hint |
| `04-terminal-two.png` | two sessions side by side, 50 × 26: `top` and a shell (highlighted) |
| `05-terminal-grid.png` | three sessions in 2 × 2, 50 × 11; the fourth slot invites |
| `06-terminal-many.png` | five sessions: main pane 88 × 14 and a strip of four |
| `07-apps.png` | Apps, focus on DOOM II; proposals as dashed rings; a fourth group below |
| `08-cast-phone.png` | Cast, waiting for a phone |
| `09-cast-picture.png` | a phone's picture running, BACK held for 0.6 of 1 s |
| `10-hdmi-laptop.png` | HDMI, waiting for a laptop |
| `11-media-browser.png` | Media, videos on the USB stick |
| `12-settings-picture.png` | Settings → Picture, keystone focused |
| `13-settings-system.png` | Settings → System: start next time, updates |
| `14-settings-about.png` | Settings → About |
| `15-ambient.png` | Ambient, the idle state |
| `16-quick-panel.png` | MENU quick panel over a running picture |
| `motion-preview.mp4`, `.gif` | 8.4 s: Home from Cast to Apps, the photon, OK, Apps on Terminal, OK, the Terminal app |
| `layers/*-plane-640x360.png`, `layers/*-graphics-argb.png` | the two hardware layers of each screen |
| `qa/*-640x360.png`, `qa/*-grey.png`, `qa/grey-overview.png`, `qa/motion-keyframes.png` | legibility, greyscale, motion keyframes |
| `qa/qr-decode.txt`, `qa/*-qr-phone-4m.png` | the QR decode results and the harshest simulated phone frame |

Self-check of the final renders:

| Check | Result |
|---|---|
| Legible at 640x360 | yes on all sixteen; the smallest text is the M terminal cell (x-height 4.75 px at half size, still readable on screen) and the 18 px caps |
| Text QA (safe area, overlaps, runs closer than 7 px) | clean on all sixteen |
| Alignment, measured on the graphics exports | Home labels all start at x 872; clock, date, wordmark and legends at x 64; Ambient clock and date both end at x 1201 |
| Focus obvious in greyscale | yes on all screens (lit line, heavier and brighter text; on Apps the double ring; on terminal panes the lit header and solid cursor) |
| Large areas dark | mean luminance 4.8–6.9 % on menu screens (Home 5.8 %), 5.4 % Ambient, 9.0–14.9 % terminal sessions (content), 18.0 % Terminal waiting (the QR card), 17.6 % and 22.6 % over the stand-in picture (quick panel, Cast running) |
| Graphics-layer coverage | 1.5 % (Ambient) to 14.7 % (Media) on menu screens; 11–20 % on terminal screens; 27.6 % Terminal waiting; 20 % and 41 % over a picture (scrims) |
| QR decodes (9.6.2) | main code: both decoders, every case down to 3.3 camera px per module; invitation code: both decoders to 3 m, `zbarimg` only at 4 m |
| Motion | each label box shows one sprite per frame (`qa/motion-keyframes.png`) |

Known limits of the mockups: client addresses, session lengths, file names, the host key
fingerprint, "Anna's iPhone", the offered kernel 7.4.0-rc3 and the preview picture are
placeholders; swap total shows only the 96 M zram device (the USB swap partition's size is not
in the repository); process IDs and sizes in `top` are plausible, not captured. The plane
simulation uses a bicubic stretch, not the engine's own filter. The phone simulation is a model,
not a photograph of the wall. DOOM II is shown in Apps only; its own screen is the device
screenshot in `scratchpad/re-20261116/live/doom-legend2.png`.
