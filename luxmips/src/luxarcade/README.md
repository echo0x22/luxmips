# luxarcade — falling blocks, minesweeper and snake on the VF320 (2026-12-05)

One program, three games, one LuxMenu entry each (Apps › Games): `luxarcade blocks`, `luxarcade mines`,
`luxarcade snake`. Written for the projector (the request: Tetris, Minesweeper and Snake, but very
beautiful): the falling-blocks game has the usual mechanics but its own name and look (LuxMIPS colours,
glassy tiles); nothing is taken from another game's art, music or name.

| Game | Keys (remote) | Gamepad |
|---|---|---|
| Blocks | ← → move · OK turn · ↑ drop · ↓ faster · PLAY/BACK pause | ✕ turn, L1/R1 turn back, ○ pause |
| Mines | arrows move · OK open (on a number with its flags: open around) · PLAY flag · BACK pause | ✕ open, □ flag |
| Snake | arrows steer (two turns can wait) · PLAY/BACK pause; pause card › Walls: solid or wrap around | d-pad, ○ pause |

MENU (or holding it, LuxMenu's way out) pauses everywhere; the pause card has Continue, New game, the
field size (Mines) or the walls (Snake: solid, or wrapping round to the other side; the frame glows mint
then) and Exit. That choice is remembered (`<game>.option` in the best file); wrapped snake games have
their own best score (`snake_wrap`). The end card shows the score (Mines: the time) and the best, saved in
`/var/lib/luxmips/arcade/best` (`blocks`, `snake`, `mines0..2` in ms). Texts are English, or Russian
when that is the system language (games keep to these two); the .app names and descriptions are in all
26 LuxMenu languages (LuxMenu's glyph packs, `luxmenu/mklang.py`, read them from the .app files).

## How it looks fast on the 74Kc

Every square is a tile painted once at start (gradients, shine, glow: `rr_vgrad`, `glow` in gfx.c) and
copied afterwards. Measured on the projector: the whole screen 91 ms (only on start, a card
closing, a new game), a move in the well 3 ms to draw + 8 ms to the screen (the 320 x 640 well is
redrawn whole), a snake step or a minesweeper square about 1 ms. Those times were with musl's
memcpy, which reads every destination cache line from DRAM before overwriting it; since 2026-12-08
tiles, background pieces and the copy to the screen go through `copy_px` (gfx.c: the source read
ahead, whole 32-byte destination lines claimed with `pref 30`, the back buffer 32-byte aligned). Same
pixels (qemu harness, every frame hashed: blocks, snake, mines identical); estimated from the 74Kc's
measured copy rates, not yet timed on the projector: a well move ~11 -> ~5 ms, the whole screen
~25-30 ms less. Both checkerboards (snake, opened mine
squares) are two tile sets by square parity, so nothing has to be redrawn as the snake moves. Idle CPU
is under 1 %.

Since 2026-12-08 (second pass) a screen is mostly copies: what never changes in a game (background,
title, board frames, empty panels and well, key chips; per field size or wall setting) is painted once
into back()'s layer (`look_static` in look.c), so a whole screen is one copy plus what moves; the
falling-blocks well draws and sends to the screen only the squares whose tile changed (and the squares
under a drop's streak); a soft drop redraws only the changed numbers. In gfx.c, as in luxchess:
rounded rectangles and frames sample only their corner squares (one coverage table per radius) and
mix the rest as spans (DSP paired multiplies), a card's shadow skips what the card covers, glows work
in runs of one alpha and never divide in 64 bits. Same pixels at every moment (qemu harness, frames
hashed: blocks incl. a line clear, mines incl. Hard, snake incl. wrap, en and ru, -O2 and LTO).
Instructions per frame under qemu, before -> after: start 174-206M -> 29-38M, whole screen (card
closing, first open) 29-71M -> 6-7M, a card or its row 21-24M -> 2.4-2.8M, a move in the well 1.6M -> 33-144k,
a hard drop 19M -> 1.4-2.4M, a soft drop 10.5M -> 0.2M, minesweeper cursor 251k -> 70k (Easy);
a snake step was already ~20k. Not yet timed on the projector.

## Files

`arcade.h` lists the modules. gfx.c, display.c and input.c come from luxchess (without the pieces and the
glyph packs; input.c's repeat timing is per game). font.c is generated: `make font.c` (mkfont.py, Inter;
the 72 px size has digits only).

## Build, check, install

    make                 # luxarcade for the projector (static, soft float)
    make check           # tools/rules_test.c (rotation and kicks, line clears, bags, safe first square,
                         # mine numbers, snake growth and collisions) + 7 scripted screens
    make shots           # the same screens as PNG in build/shots
    make fpu-check
    make install DESTDIR=<root>

Laptop runs: `LUXARCADE_KEYS="sleep:1200,left*3,up,shot:NAME,quit" ./luxarcade-host blocks` (simulated
clock; LUXARCADE_SEED, LUXARCADE_LANG, LUXARCADE_DATA). On the projector `LUXARCADE_STATS=1` prints the
drawing times.
