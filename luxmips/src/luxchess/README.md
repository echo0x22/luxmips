# luxchess — chess on the VF320 (2026-12-05)

A LuxMIPS game: play the computer (8 levels, the top five are Stockfish 10) or a friend on one
remote. Own UI in the LuxMenu style (Inter, warm dark panel), the classic cburnett pieces, three
board themes, in all 26 languages LuxMenu offers (below, "Languages").

| file | what |
|---|---|
| `engine.c`, `engine.h` | our engine: rules (0x88 board, legal moves by king-attack test, SAN, FEN, draws), search (iterative deepening, PVS, transposition table 3 MiB, null move, futility, LMR, killers/history, check extension, quiescence), evaluation, a small opening book. Integer only. Plays levels 1-3 and stands in when Stockfish is missing. |
| `sf.c`, `sf.h` | Stockfish as a child process over UCI: nonblocking, every `go` numbered so a cancelled search's answer is dropped; the child dies with us (PR_SET_PDEATHSIG) |
| `levels.h` | the 8 levels (engine, Skill Level, node budget); their names are in the catalogs |
| `ui.h` | what the program's modules share: layout, colours, texts' ids, the state (`G` game, `V` screen, `NG` new-game choices), prototypes |
| `luxchess.c` | start-up, main loop, what to draw when (whole screen, board or panel, single squares, one card; the screen under an open card is kept) |
| `game.c` | moves (slide, half turn for two players), new game, take back, hints, saving, what each key does |
| `board.c` | squares, frame, picked piece, legal moves, promotion choice, result card, the half-turn animation; board themes |
| `panel.c` | players' cards, moves with figurines, game menu, new-game card |
| `jobs.c` | engine questions: our engine in a thread or Stockfish (`sf.c`), the answer shown no sooner than 0.55 s |
| `input.c` | remote (via LuxMenu), gamepads (`../luxpadmap.h`, `../luxmenu/gamepad_focus.h`), keyboards, touchpad -> actions |
| `display.c` | fb0 (bottom-up rows, cached mapping + cacheflush), tty1 graphics/text mode incl. crashes; PPM screenshots on the laptop |
| `gfx.c`, `gfx.h` | back buffer, clip, antialiased shapes, sprites, text (glyph packs, fitting: smaller font, cut with an ellipsis, two lines) |
| `strings.c`, `lang/<code>.lang` | the texts: one catalog per language (`en.lang` is the source), read once at start-up through `../luxi18n.h`; Thai mark placement |
| `stockfish/sf10-luxchess.patch` | 4 small changes to Stockfish 10 for the projector (below) |
| `tools/match.c` | laptop: games between two levels/engines with node budgets, for calibrating `levels.h` |
| `mkassets.py` | build time: Inter glyphs (6 sizes, ASCII + Russian Cyrillic), the English texts and the pieces (80 px board, 30 px figurines) into `assets.c`; per language the glyph pack `lang/<code>.lcf` |
| `tools/ui_shots.sh`, `tools/ui_shots.sums` | 34 scripted screens + 4 in each of de ja zh-CN ar th el ko vi on the laptop; `make check-ui` compares them pixel for pixel (the 12-05 split of the one-file program into modules changed none) |
| `tools/lang_shots.sh` | `make lang-shots`: the 4 language screens in all 26 languages as PNG (`build/lang-shots`), for reviewing translations |
| `engine_test.c` | perft against published counts, SAN, rules, mates, book, 3000 random games (hash, FEN round trip, unmake), speed |
| `chess.app` | LuxMenu entry (Games): name and description in all 26 languages |

## Levels

| | name | engine | budget | on the projector |
|---|---|---|---|---|
| 1 | Beginner | own, depth 1 + noise + random slips | | instant |
| 2 | Learner | own, depth 2 + noise | | instant |
| 3 | Casual | own, depth 3 + small noise | | < 1 s |
| 4 | Improver | Stockfish, Skill 5 | 8 000 nodes | ~0.4 s |
| 5 | Club player | Stockfish, Skill 8 | 12 000 nodes | ~0.6 s |
| 6 | Strong club | Stockfish, Skill 12 | 25 000 nodes | ~1.2 s |
| 7 | Master | Stockfish, Skill 18 | 80 000 nodes | ~3.5 s |
| 8 | Grandmaster | Stockfish, Skill 20 | 160 000 nodes | ~7 s |

The names (`level.1` ... `level.8` in `lang/<code>.lang`) are the ones a player of each language
expects: Russian and Ukrainian use the sports grades for 4-6 (3-й/2-й/1-й разряд, розряд), Polish
the categories (III/II/I kategoria), the others a ladder from beginner to club player, master
(Meister, Maître, マスター, 大师, ...) and grandmaster.

Calibrated with `make match` (node budgets, so the laptop plays as the projector would), 2026-12-05:
each level beats the one below (3 v 4: 5.5/16, 4 v 5: 0/16, 5 v 6: 1/12, 6 v 7: 4.5/16, 7 v 8:
2.5/16, scores of the lower level). Our own engine at 5 s (735 000 nodes) scores 8.5/12 against
level 6, 2/16 against level 7 and 0/12 against level 8. Levels 2-8 open from the small book
(variety); the computer never answers faster than 0.55 s. A hint is Stockfish at full strength,
40 000 nodes.

## Stockfish on the 74Kc

`luxchess-sf` = Stockfish 10 (GPL-3.0, separate program, source + patch here), static soft-float.
About 28 000 nodes/s, starts in ~1.1 s (magic bitboards and bitbases), 11 MB RSS with 4 MB hash.
`-Os` is the fastest build: O3 24 000, O2 26 000, Os 28 600 nodes/s — the instruction cache, not
the instruction count, limits it (QEMU count: ~6 200 instructions per node, i.e. ~0.2 per clock).
The patch: default Hash 16 -> 4 MB and pawn table 16384 -> 4096 entries (memory), node counters
as 32-bit atomics (a 64-bit atomic is a libatomic lock call on MIPS32), lsb/msb on 32-bit halves
(a 64-bit ctz/clz is a libgcc call). Before the patch: 21 000 nodes/s.

## Screen and controls

Board on the left; on the right the two players' cards (the side to move is outlined, "Thinking"
while the computer thinks, the material it is up), the moves with figurines, the key hints.
Highlights: the frame is cyan (no board theme has that colour) with a dark edge and a tint that
breathes while it is your move; a picked-up piece is lifted with a shadow on an orange square; its
legal moves are dark dots (rings on captures); with the frame on a legal empty square a faded copy
of the piece shows where it would stand, on a capture an orange ring marks the piece that would be
taken; last move a quiet yellow-green; check red; hint = the piece already picked with the frame on
its target (OK plays it). The breathing costs ~2 % CPU on the projector (one square every 70 ms)
and stops while the computer thinks.

- arrows · D-pad · stick move the frame; **OK** / Cross / Enter picks up and puts down;
  **BACK** / Circle / Esc cancels; **PLAY** / Triangle / Options / Tab opens the game menu
  (resume, new game, take back, hint, difficulty or board turning, flip the board, board theme,
  quit); Square / U takes back, L1 / R1 / H asks for a hint; the phone's touchpad moves the frame.
- **New game** card: opponent (computer / friend), level with a strength bar, colour (white, black,
  random) or, for two players, "turn the board": after every move the board turns (animated) so
  the side to move sits at the bottom. "Start" is focused: OK OK = a rematch.
- Under LuxMenu, MENU (hold) and INPUT keep their system meaning; volume and menu overlays come on
  the second display layer by themselves.

Drawing cost on the projector (74Kc, no FPU, no SIMD): colour mixing without divisions (red+blue in
one multiply), shadows only where nothing opaque covers them, boxes on the panel computed once per
row, and while a card is open only the card is drawn again (the screen under it is kept in
`scene`). Copies and fills go through `copy_px`/`fill_px` (gfx.c): whole 32-byte destination lines
are claimed with `pref 30` instead of being read from DRAM first (musl's memcpy/memset use no cache
hints), the source is read ahead, `buf` and `scene` are 32-byte aligned. Same pixels (qemu harness,
every frame hashed; `make check-ui`); a board-turn frame copies 1.8 MB to the screen and fills 1.6 MB
of squares, estimated ~20 ms less per turn frame from the 74Kc's measured copy rates (not yet timed on
the projector). `LUXCHESS_STATS=1` prints frame times and the board-turn frame count to stderr.
Sprites are drawn from run tables made on first use (opaque runs copied, the ~5 % translucent edge
pixels blended, transparent pixels never visited); the board's margin (two antialiased shadows) is
drawn once and copied back; rounded rectangles and frames sample only their corner squares (one
corner table per radius) and fill or mix the runs between; constant-colour mixing uses the DSP ASE's
paired-halfword multiplies (`mix_span`); the turning board's squares are one `fill_board`. Same
pixels again (qemu, six scenarios with and without LTO, `make check-ui`); QEMU instruction counts
per frame: board turn 6.53M -> 2.76M (1.42M of it the copy to the screen), breathing cursor 800k ->
251k, a move with its board redraw 14.2M -> 6.8M, the first screen 17.3M -> 11.9M.

State: `/var/lib/luxmips/chess/state` (settings + the moves of the current game, written with
fsync after every move; the game continues after a restart; version-1 files from the first release
load as they are). `LUXCHESS_DATA`, `LUXCHESS_LANG`, `LUXCHESS_SF` override directory, language
(default: `/var/lib/luxmips/lang`, as `LUXMIPS_LANG` does) and the Stockfish path;
`LUXMIPS_ROOT` prefixes the catalogs' path (laptop runs: `build/root`).

## Languages

All 26 languages of LuxMenu's picker (`python3 ../../tools/luxi18n.py langs`): en ru uk de ja ko
zh-CN zh-TW ar es fr it pt pl nl da nb sv fi ro tr el id ms vi th. The language is the system one
(LuxMenu writes `/var/lib/luxmips/lang`), read at start-up; a language change takes effect the
next time the game starts.

- **Texts**: `lang/<code>.lang`, LuxMenu's catalog format, 63 keys, English (`en.lang`) is the
  source. `strings.c` maps the screen's text ids to keys and resolves them once through
  `../luxi18n.h` (domain `luxchess`); English from `en.lang` is also built into `assets.c`,
  so a missing catalog shows English, never keys. No text has printf conversions: "7 · Master",
  "Your move · check!" are joined in the code (`join()`, reversed for Arabic).
  `python3 ../../tools/luxi18n.py check lang` must print ok (`make check` runs it).
- **Glyphs**: the linked atlas keeps the old set (ASCII, Russian Cyrillic, a few symbols), so
  English and Russian need nothing more. Every other language has a glyph pack
  `lang/<code>.lcf` made by `mkassets.py` (Inter for Latin/Greek/Cyrillic, Noto Sans
  Arabic/Thai/CJK with the language's regional forms, as LuxMenu), the sizes 16-44 the UI draws
  text in; only the system language's pack is read (one `malloc`, kept). Sizes: 1.5-19 KB for
  Latin-script languages and Ukrainian, el 80 KB, vi 68 KB, th 54 KB, ar 155 KB, ko 346 KB, ja 386 KB,
  zh-TW 402 KB, zh-CN 410 KB (all 26: 2.0 MB on disk). Missing characters stop the build.
- **Arabic**: `LX()` returns it shaped and in visual order; right to left, the panel's title and
  subtitle are right-aligned, the players' cards, menu rows and new-game rows are mirrored (label
  on the right, value with its arrows on the left, the level bars grow to the left) and key hints
  run from the right. The board and the moves stay as they are.
- **Thai**: with no shaping engine, tone marks over an upper vowel or SARA AM and marks over the
  stems of ป ฝ ฟ ฬ would collide; `strings.c` (`thai_marks()`) turns them into private-use
  characters for which `mkassets.py` draws the moved glyphs (the same rule in both).
- **Fitting**: a text that does not fit gets a smaller font, then is cut with "…" (from the left
  for Arabic); the note under "Turn the board" wraps to two lines; key hints use 16 px labels
  when a row would be too wide. `LUXCHESS_FIT=1` lists on stderr every text that was made
  smaller, cut or misses a glyph; the 26 catalogs produce no such line except the arrows below.

Known: the arrows ‹ › around a chosen value (`value_row`) were never in the linked atlas, so they
have never been drawn (space is kept for them). Adding U+2039/U+203A to `CHARS` in
`mkassets.py` fixes it and changes the screens with a chosen value row (`make ui-shots-update`).

## Build, check, install

`make fetch` once (pieces from lichess, pinned commit, `pieces.sha256`); `make` builds `luxchess`
and `luxchess-sf` (downloads the Stockfish 10 tarball, checks its sha256, applies the patch; needs
rsvg-convert, Pillow, fontTools and the Inter and Noto Sans Arabic/Thai/CJK fonts under
`/usr/share/fonts` for `assets.c` and the glyph packs, and the musl soft-float toolchain).
`make check`: engine checks, the catalogs, and a scripted session on the laptop (`luxchess-host` with `build/sf-host`: a move, the
computer's answer, take back; `LUXCHESS_KEYS=ok,up,...,wait,sleep:MS,shot:NAME,result:N` for more;
`LUXCHESS_STILL=1` fixes the breathing frame for screenshots). `make check-ui` after any change
that should not change the look; `make ui-shots-update` after one that should.
`make match` then `build/match lv:7 lv:8 16` for strength checks. `make lang-shots` for a look at
every language.
Install: `make install DESTDIR=<root>` puts `/usr/local/bin/luxchess`, `/usr/local/bin/luxchess-sf`
(0755), `/usr/share/luxmips/apps/chess.app` and `lang/*.lang` + `lang/*.lcf` in
`/usr/share/luxmips/lang/luxchess/`; then `luxmenu restart` while the menu is idle.

Licences: our code GPL-2.0-or-later; Stockfish GPL-3.0 (a separate program, spoken to over pipes;
source tarball + `stockfish/sf10-luxchess.patch`); pieces by Colin M.L. Burnett, GPLv2+ (as
distributed by lichess, see its COPYING.md); Inter, OFL-1.1; the glyph packs carry glyphs of Noto
Sans Arabic, Thai and CJK, OFL-1.1.
