# luxcdb — Luanti content from ContentDB on the VF320 (2026-11-23)

The helper behind **LuxMenu › Games › Luanti › Get games…**: it lists the games that
[ContentDB](https://content.luanti.org) offers to a Luanti 5.18 client, downloads one over HTTPS
with full certificate checks, verifies it against the release's sha256 and size, unpacks it with
its own streaming zip reader and swaps it atomically into Luanti's user folders
(`/root/.local/share/luxanti/games/<name>`). luxanti itself stays offline (`USE_CURL 0`, no zip
code): nothing new runs while a world is loaded. Design: [../luxanti/DESIGN-content.md](../luxanti/DESIGN-content.md).
GPL-2.0-only. Phase P1 (games) is built; mods, texture packs (P2) and sound for downloaded games
(P3) are not.

| file | what |
|---|---|
| `luxcdb.c` | CLI; `serve` (single instance, queue in `/run/luxcdb`, two lanes, state/done files, pause rule, memory guard, idle exit) |
| `cdb_net.c` | libcurl 8.23 + Mbed TLS 4.1.2: two hosts, HTTPS only, redirects checked here, ChaCha20 first, caps, Range resume, clock check |
| `cdb_json.c` | jsmn plus a strict structure check; unescaping with UTF-8 and surrogate validation |
| `cdb_api.c` | ContentDB requests, catalogue merge, `games.tsv`, details, thumbnails, preflight (Range on the central directory) |
| `cdb_zip.c` | zip reader: central directory streamed from disk, `openat` extraction, limits; write-behind window |
| `cdb_install.c` | the install pipeline, removal, recovery, manifests |
| `cdb_world.c` | installed games, worlds (`world.mt`, `map_meta.txt`), the content lock, `installed.tsv`/`worlds.tsv` |
| `cdb_fix.c` | PNG reduction (cap 256 px, frame strips by width) and thumbnails, libpng row by row |
| `ltconf.c` | Luanti settings files, read and rewritten as `src/settings.cpp` does |
| `luxcdb_proto.h` | the job, state, done and TSV formats LuxMenu shares |
| `config/` | the trimmed client-only Mbed TLS configuration (Study B) plus threading |
| `catalog/` | `catalog.tsv` (installed as `/usr/share/luxcdb/catalog.tsv`), `overrides.tsv`, `mkcatalog.py` |
| `census/` | Study C's survey tools and `census-2026-11-23.json` (64 games measured) |
| `test/` | `unit.c`, `run_tests.py`, `mirror.py` (local HTTPS ContentDB), `mkzips.py` (hostile zips), `uikeys.c`, `fbshot.c` (device tests), `bench/` (Study B) |

## Build

```sh
cd luxmips/src/luxcdb
/usr/bin/make deps            # fetch (pinned, sha256-checked: deps.sha256) and build Mbed TLS, curl, jsmn
/usr/bin/make                 # luxcdb: static soft-float MIPS32r2, 1.05 MB stripped
/usr/bin/make check           # host: 464 checks + 92 unit (unit, zip corpus, mirror, crashes, worlds, serve, ENOSPC, harden)
/usr/bin/make check-mips      # the same with the MIPS binaries under qemu-mipsel -cpu 24KEc (415 + 92 unit)
/usr/bin/make check-softfloat licence-check   # spdx-check alone works outside a git checkout too
/usr/bin/make catalog         # regenerate catalog/catalog.tsv; catalog-check lists moved releases (network)
```

`deps.sh` builds zlib and libpng for the host from luxanti's pinned tarballs; the MIPS build links
luxanti's (`make -C ../luxanti deps`). `make -C ../luxanti dist` builds luxcdb and puts it, the
catalogue and the CA bundle into the luxanti dist.

| dependency | pin | licence as used |
|---|---|---|
| Mbed TLS with TF-PSA-Crypto | 4.1.2 LTS (to 2029-03) | Apache-2.0 OR GPL-2.0-or-later, used under **GPL-2.0-or-later**; the Apache-2.0-only Everest driver is off (`licence-check` fails on `Hacl_` symbols) |
| curl | 8.23.0 (HTTP, HTTPS; no proxy, cookies, HSTS, alt-svc, netrc, DoH, auth) | curl (MIT-style) |
| jsmn | `fdcef3eb` | MIT |
| zlib 1.3.1, libpng 1.6.50 | luxanti's pins | Zlib, libpng-2.0 |
| CA bundle | curl's `cacert-2026-11-05.pem` (Mozilla roots), separate file | MPL-2.0 data |

## On the projector

```
/usr/local/bin/luxcdb                       the helper (from luxanti's dist)
/usr/share/luxcdb/catalog.tsv, cacert.pem
/root/.local/share/luxanti/                 LUANTI_USER_PATH
  games/<name>/.luxcdb.manifest             what luxcdb installed: key, release, sha256, files with size and CRC-32
  worlds/<folder>/world.mt                  plus luxcdb_game_key and luxcdb_mode
  .luxcdb/lock                              content lock: luxanti-run holds it shared for the whole game
  .luxcdb/dl/  stage/  trash/  dirty  local.tsv
  cache/luxcdb/games.tsv list.tsv installed.tsv worlds.tsv downloads.tsv thumb/ info/ desc/ pre/
/run/luxcdb/queue/*.job  done/  state  pid  log
```

By hand (SSH): `luxcdb list`, `luxcdb install Wuzzy/tutorial`, `luxcdb world new --game tutorial
--title "Tutorial 1"`, then `LUXANTI_WORLD=tutorial_1 luxanti-run`; `luxcdb remove games/tutorial`;
`luxcdb recover` after a power cut (serve runs it at every start).

**What it contacts.** Only `https://content.luanti.org` (the API, `/packages/…/download/` and
`/thumbnails/2/…`) and `https://cdn.content.luanti.org` (zips, PNGs), port 443, and only while
LuxMenu is in front and the user opened the store or queued a job. Requests carry the User-Agent
`Luanti/5.18.0-luxmips (Linux mipsel) luxcdb/1`, `Accept-Language: en` and, for downloads,
`reason=new|update` as Luanti's own client sends them (ContentDB's statistics). When the clock is
before the build date (no RTC; 40-time.sh failed) it sends one plain `HEAD http://content.luanti.org/`
and sets the clock forward from its `Date:` header, accepted only between the build date and two
years after it. That header is not authenticated. A forged date far ahead would make every
certificate look expired until a reboot, so it is refused. A date inside the window can still be
forged on the local network. No account, no identifier, no listener.

**Rules.** serve stops at the next safe point and exits when an app, a game, the console or a
cast is in front (`/run/luxmenu.front`); jobs stay queued and partial downloads resume (Range) the
next time. One install at a time; nice 10 and the idle-ish I/O class; MemAvailable ≥ 8 MiB to
start, pause below 4 MiB or at > 1500 swap-ins/s; every written file goes through a write-behind
window (writeback every 256 KiB, at most 4 MiB unconfirmed) because the stick also holds swap and
shares the USB bus with the Wi-Fi chip. One `syncfs` per install (60 s watchdog, in a child), then a
`renameat2` swap under the content lock. `.luxcdb/dirty` holds a line `<dir>/<name> <key> <release>` for each
install whose sync did not complete. On the next start, `recover` verifies every file of the tree
that carries that key and release in its manifest. A damaged tree goes to the trash. A tree without
a readable manifest (a game copied by hand) or with another release's manifest (the swap never
happened) is left where it is. The manifest (`f <size> <crc> <path>` per file) is written as a
stream to `.luxcdb.manifest.tmp` and renamed. It is read back line by line, so memory does not grow
with it. The names of a package are capped at 4 MiB in total (`zip: names too long in total`),
which bounds the manifest to about 5.3 MB. A resumed download accepts a `206` only when it starts at
the offset asked for and names the release's size. Otherwise it starts again from byte 0.

**Run-time words.** The catalogue's fixes column also carries words that luxcdb only records:
`rangeNN` is read by `luxanti-run`, which starts that game's worlds with a view range of NN
nodes instead of 20 (`LUXANTI_RANGE`; see luxanti's README, "Games that need more than the
defaults").

**Image cap (`cap256`).** It decodes at most 16384 px per side and 64 Mpx per image, and 256 Mpx
per install (the largest of the 21 corpus packages needs 30 Mpx: MineClone2). Larger images are
left as they are and logged. An interlaced image is decoded whole only up to 4 MiB of RGBA. The
size checks use 64-bit arithmetic: on the 32-bit projector, 32768 × 32768 × 4 wrapped to 0.
Pause and Cancel stop the fixing between files and every 64 rows. A damaged image no longer leaks
the decoder's buffers (up to 4 MiB each) when libpng's error handler jumps out of the decoder.

**Catalogue classes** (from Study C's x86 survey, memory over Minetest Game lite): A Fits (≤ +3.5 MB),
B Tight, C Too big (install only with a 2 s OK hold), X Broken on 5.18 (no Install), `?` Untested
(Details › preflight reads the zip's central directory over Range and estimates from the Lua size).
The catalogue has 64 games (18 A, 10 B, 27 C, 9 X); `make catalog` rebuilds it.

## Languages

The texts luxcdb writes for LuxMenu to show as they are follow the menu's language
(`/var/lib/luxmips/lang`, read once when luxcdb starts; `serve` exits when idle, so a change applies to
the next one): the errors with the codes `space`, `type` and `exists` in the done file (other codes
LuxMenu words itself; a technical `space`/`exists` text goes to the log and the done file gets a
sentence), and the catalogue notes in the `note` column of `games.tsv`. Catalogs: `lang/<code>.lang`
(26 languages, English master, `make lang-check`), installed by `make install-lang DESTDIR=...` as
`/usr/share/luxmips/lang/luxcdb/<code>.lang`; without them everything stays English. A note's key is
`note.` + the note as a slug (`cdb_note()`): a new or changed note in `catalog/overrides.tsv` needs its
key in every catalog, else it stays English. Protocol words (phases, codes, TSV columns) are not
translated; ContentDB's own texts (titles, descriptions, tags) come as ContentDB sends them.

## Tests

`make check` (x86, sanitizers) and `make check-mips` (qemu): JSON (malformed, nesting, surrogates,
overflow, 1 MiB cap); settings files byte for byte; 52 hostile zips (`..`, absolute, backslash,
NUL/control names, symlinks and devices skipped, encryption, zip64 EOCD and locator, methods 12/14/93/99,
CRC, truncated central directory, offsets past the end, local name mismatch, duplicates, file/dir
clash, ratio and total bombs, 70k entries, depth 17, 256-byte component); 21 real ContentDB
releases (Tutorial, Mineclonia, VoxeLibre, NodeCore, 10 mods, 5 texture packs) extracted
byte-identical to Python's `zipfile`; a local HTTPS ContentDB with a fresh test CA: gzip and chunked
answers, redirects to another host, to `http:` and in a loop, Range resume, a 200 answer to a Range
request, 416, a connection cut mid-body, wrong Content-Length both ways, a slow drip (low-speed
abort and resume), 503/429 back-off, oversized JSON, null and wrong sha256, a wrong hostname, an
expired leaf, an unknown CA, an AES-only server (ChaCha20 refused → AES-128-GCM fallback); the
type matrix, metadata, image cap with a `nocap` pattern, update by exchange, removal; a crash
(`LUXCDB_CRASH_AT`) at each of 11 steps, fresh and as an update, then `recover`: the old or the new
tree, complete, nothing left over; worlds (Cyrillic folder names, seeds, disallowed map generators,
`disabled_settings`, rename keeps every other line, the content lock); serve (queue, state, done,
cancel, the pause rule, resume, idle exit); ENOSPC on an 8 MB tmpfs (`unshare -Urm`); `harden`
(review findings of 2026-11-23): an interlaced 32768 px PNG bomb, sides above 16384 px, more than
64 Mpx, an interlaced 3000 px image, a real Adam7 image reduced, truncated images freeing their
buffers after libpng's longjmp (LeakSanitizer), the pixel budget, Pause during the
fixing, a 206 from the wrong offset, a hand-copied game and an old-format dirty line kept by
`recover`, another release's tree kept, a damaged new tree still trashed, a 9 MB manifest verified,
the 4 MiB cap on names, `spdx-check` in an exported tree, and the heap peak of an install whose
manifest is 3.1 MB (under qemu with `LUXCDB_HEAPSTAT=1`: 0.36 MB; the in-memory manifest needed more than the manifest itself).
Measurements and the device run: [../luxanti/README.md](../luxanti/README.md#content-from-contentdb).
