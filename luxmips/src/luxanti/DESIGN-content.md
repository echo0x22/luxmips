# Luanti content from ContentDB on the projector: design to build (2026-11-23)

Status: design only. Nothing is implemented yet. It merges two competing designs (section 1) and
rests on three studies of 2026-11-23: A (Luanti 5.18's content client vs. this port), B (device,
TLS and transport) and C (which ContentDB games, mods and texture packs fit). Numbers come from
those studies unless marked *estimate*.

Paths are relative to `workspace/`:

| short | path |
|---|---|
| LA | `luxmips/src/luxanti` (this port) |
| CD | `luxmips/src/luxcdb` (new: the content helper) |
| LM | `luxmips/src/luxmenu` (LuxMenu) |
| LT | `scratchpad/third_party/dl-luanti/luanti` (Luanti 5.18.0 + patches 0001-0006) |
| user | `/root/.local/share/luxanti` on the device (`LUANTI_USER_PATH`) |

## 0. Summary

The goal: download other games in Luanti: games, and with
them mods and texture packs from ContentDB (https://content.luanti.org), on the projector itself,
usable with the IR remote and the controller, without breaking what works today.

What gets built:

- **Games › Luanti**, a new category in LuxMenu's Games hub. It lists every Luanti world (one row
  each; OK plays it) plus **New world…** and **Get games…**, a store view drawn at LuxMenu's native
  1280×720 in the hub's own three-column layout. The remote, the DualSense, the phone remote and a
  USB keyboard/mouse all work there, with LuxMenu's existing on-screen keyboard for search.
- **`luxcdb`**, a small static helper in C (Mbed TLS 4.1.2 LTS through libcurl 8.23.0, zlib,
  libpng, jsmn). It talks HTTPS to ContentDB with full certificate checks and downloads a release
  to the USB stick with resume. It checks the file against the release's sha256 and size, unpacks
  it with a streaming zip reader into a staging folder, applies install-time fixes, and swaps the
  result atomically into Luanti's ordinary user folders. It runs only while LuxMenu is in front,
  one install at a time, and exits when idle.
- **A curated catalogue** shipped in the image, generated from Study C's census. It labels each
  package Fits, Tight, Too big, Broken or Untested. Everything ContentDB offers to a 5.18 client
  can be installed; unfit packages need a deliberate confirmation, broken ones are disabled.
- **luxanti stays the offline engine it is today**: `USE_CURL 0`, the libzip stub, no main menu,
  `luxanti --world … --go`. The only engine change is an 8-line builtin Lua patch: the GC tuning
  goes into every Lua environment, and `request_http_api` gets a stub that returns nil. The
  launcher takes a shared lock. Nothing new runs while a world is loaded.

Phases:

| phase | content | days |
|---|---|---|
| P0 + P1 | games | ≈ 18.5 |
| P2 | mods with dependency install, texture packs, updates | 4 |
| P3 | sound for downloaded content | 2.5 |
| L | licence fix for a pre-existing problem (section 15) | 0.5 |
| docs | READMEs, THIRD_PARTY, export manifest, memory notes | 0.5 |
| total | | ≈ 26 |

## 1. How this design was chosen

Two designs were scored from 1 to 5 against the goal and the constraints.

- **Design 1, "native"**: Luanti's own main menu in a second luxanti mode, with libcurl in the
  engine.
- **Design 2, "lean"**: a helper process, a curated catalogue and a LuxMenu hub.

| criterion | D1 | D2 |
|---|---|---|
| does what was asked (games, mods, texture packs from the projector) | 5 | 4 |
| memory and CPU within limits, with margin | 3 | 5 |
| robustness (network, clock, space, power loss, bad packages) | 4 | 5 |
| security | 4 | 4 |
| UX with remote and controller at 1280×720 | 3 | 4 |
| effort and risk to what works today | 3 | 4 |
| licensing | 5 | 4 |
| **total** | **27** | **30** |

Design 2 is the base. These parts come from Design 1:

- libcurl over Mbed TLS, as measured in Study B, instead of a hand-written HTTP/1.1 client: less
  network-facing parsing code of our own.
- The threaded resolver and `MBEDTLS_THREADING_*`.
- Install of mods' hard dependencies through ContentDB's dependency API, choosing providers the way
  upstream does (Design 2 only refused a mod with missing dependencies).
- The order of preference for map generators.
- The test harness: hostile zip corpus, fault injection at every step, a local HTTPS mirror with a
  test CA, ENOSPC on a small tmpfs.
- The fix for the OpenSSL-licensed `lib/sha256/sha256.c` already compiled into luxanti.

Checking both designs against the code found five errors, corrected here:

1. **MENU on the IR remote is not "options".** Inside LuxMenu it opens the Settings panel:
   `LM/input_dev.c:88` maps `KEY_MENU` to `K_SETTINGS` for the HiChip receiver, and
   `LM/ui.c:6391` sends `K_SETTINGS` to `system_panel()`. So no store action depends on MENU;
   actions are focusable buttons on the card (section 11).
2. **A `map_meta.txt` written before the first start must carry a seed.** `loadGameConfAndInitWorld`
   seeds only a file it creates itself (`LT/src/content/subgames.cpp:438-447`). Without one the seed
   falls back to `MapgenParams::seed = 0` (`LT/src/mapgen/mapgen.h:117`), and every new world of a
   game would be the same map.
3. **A builtin Lua patch needs the builtin SHA-256 table regenerated.** In `LA/Makefile:72` the rule
   for `builtin_files.cpp` depends only on `builtin/*/*.lua`: neither on `builtin/init.lua` nor on
   `build/patched.stamp`. Otherwise Luanti logs "SHA256 of builtin file … does not match" on every
   start (`LT/src/script/cpp_api/s_security.cpp`, `safeLoadFile`).
4. **ContentDB's Minetest Game is `Luanti/minetest_game`.** Its game id is `minetest` once `_game`
   is stripped, and ContentDB also accepts `Luanti/minetest`. Our `share/games/minetest` always
   wins (`subgames.cpp:133-165`), so the store shows it as "Built in".
5. **`secure.enable_security` no longer exists in 5.18.** It is ignored with a warning
   (`scripting_server.cpp:55-65`); only the `--insecure-no-sandbox` flag disables mod security.

## 2. What the user gets

**LuxMenu › Games › Luanti** (a new rail row):

- **Get games…** opens the store. P2 renames it "Get games, mods & textures…".
- **New world…**: pick an installed game, the mode, the map generator and a name, then Create &
  play.
- **One row per world** (name, game, fit dot). OK plays it. Recent and Home's PLAY resume work per
  world.

**Native › Luanti** is unchanged: one press starts the world `world` with Minetest Game (lite).

**The store** has these sections:

| section | phase | contents |
|---|---|---|
| Recommended | P1 | Fits |
| More games | P1 | Tight and Untested |
| Too big & broken | P1 | Too big and Broken |
| Installed | P1 | updates and removal |
| Downloads | P1 | progress, pause, resume, cancel |
| Mods | P2 | for a world's game |
| Texture packs | P2 | |

While a job runs, every LuxMenu screen shows its progress, and a toast appears when it is done.
In-game controls and behaviour do not change.

## 3. Architecture

```
 LuxMenu (luxmenud, root, in front)                        luxcdb serve (root, nice 10, I/O best-effort 7)
 Games hub ─ Luanti category ─ store view                  ┌────────────────────────────────────────────────┐
  │ write  /run/luxcdb/queue/*.job  ─────────────────────► │ interactive lane: lists, details, thumbnails,  │
  │ read   /run/luxcdb/state, done/*  ◄─────────────────── │   preflight, dependencies (keep-alive HTTPS)   │
  │ read   user/cache/luxcdb/*.tsv, thumb/*.argb (mmap) ◄─ │ install lane: release record → download →     │
  │ run    luxcdb scan | world … | txp …  (sys_run ≤0.1 s) │   verify → unpack → fixes → sync → swap        │
  │ spawn  luxcdb serve --detach  (when it queues a job)   │ guard: front state, MemAvailable, swap-in      │
  │                                                        └──────────────────┬─────────────────────────────┘
  │ OK on a world                                                             │ HTTPS: libcurl + Mbed TLS 4.1.2
  ▼                                                                           ▼
 sh -c "LUXANTI_WORLD='w' /usr/local/bin/luxanti-run"         content.luanti.org (API)   cdn.content.luanti.org
   └ flock -s user/.luxcdb/lock; exec luxanti --world … --go  (engine unchanged, offline)    (zips, thumbnails)
```

Rules that keep it safe:

1. **luxcdb works only while `/run/luxmenu.front` says `state=menu`** (LuxMenu writes it atomically;
   `LM/apps.c:278-315`). When an app, a game, the console or a cast receiver is in front, luxcdb
   stops at the next safe point and exits. Jobs stay queued and partial downloads stay for resume.
   So luxcdb never competes with a game for the ~20 MB.
2. **luxanti contains no network code**: `USE_CURL 0` stays.
3. **A content lock** (`user/.luxcdb/lock`) protects a running game's files even if rule 1 fails.
   `luxanti-run` holds it shared for the whole game; luxcdb takes it exclusively, for milliseconds,
   around swaps, removals and world or config writes.
4. **One install at a time, at most 4 TLS connections** (2 per lane), idle connections closed
   after 15 s.

## 4. Files

### New: CD = `luxmips/src/luxcdb/` (GPL-2.0-only, SPDX headers)

| file | contents | size *estimate* |
|---|---|---|
| `luxcdb.c` | CLI; `serve` (detach, single instance, queue, lanes, state/done files, pause rule, memory guard, idle exit); `recover`; `scan` | ~700 lines |
| `cdb_net.c/.h` | libcurl wrapper: fetch to memory or file, manual redirects with the host allowlist, cipher policy, timeouts, body caps, Range resume, CURLSH (DNS + TLS sessions), clock check and HTTP-Date resync | ~350 |
| `cdb_json.c/.h` | jsmn tokens, field lookup, string unescape (UTF-8 validation, `\u` and surrogate pairs), integer parse with overflow checks; input ≤ 1 MiB, depth ≤ 64 | ~250 |
| `cdb_api.c/.h` | ContentDB requests and parsing (lists, details, release record, dependencies, updates), catalogue merge, TSV writers, Markdown → plain text | ~500 |
| `cdb_zip.c/.h` | streaming zip reader (central directory walked from disk, rules of 8.5, `openat` extraction, central-directory-only mode for preflight); written so it could later back `LA/compat/zip.h` | ~450 |
| `cdb_install.c/.h` | staging, type and base-folder detection, naming, `.conf` metadata, manifest, `syncfs` watchdog, swaps, removal and trash, recovery, verification | ~600 |
| `cdb_world.c/.h` | world new/rename/delete, map generator choice, `map_meta.txt`, `world.mt` edits (mods, P2), `minetest.conf` edit (`texture_path`, P2), `worlds.tsv`/`installed.tsv` | ~400 |
| `cdb_fix.c/.h` | PNG cap with libpng row streaming; texture-pack GUI halving; P3: Ogg → PCM (Tremor) and resampling | ~400 |
| `ltconf.c/.h` | Luanti settings files: `key = value`, `"""` multi-line values, comments and unknown keys kept, `[end_of_params]`; size caps (parses world files that game Lua can rewrite) | ~200 |
| `luxcdb_proto.h` | job, state, done and TSV formats shared with LuxMenu | ~80 |
| `config/lux_tls_user.h`, `config/lux_crypto_user.h` | Study B's trimmed client-only Mbed TLS configs plus threading | — |
| `catalog/catalog.tsv`, `catalog/overrides.tsv`, `catalog/mkcatalog.py` | curated catalogue and its generator | ~120 rows |
| `census/` | Study C's census tools (`survey_sp.py` with the `lxsurvey_sp` mod, `analyze.py`, `merge.py`, `txp_eval.py`) and `census-2026-11-23.json` | — |
| `test/` | host tests, `mirror.py` (local HTTPS ContentDB), `mkzips.py` (hostile corpus), fuzz drivers, Study B's `qcount.c` | — |
| `deps.sh`, `deps.sha256`, `Makefile`, `README.md` | pinned fetch and build; targets in section 5 | — |

### New: LM files

| file | contents | size *estimate* |
|---|---|---|
| `luanti.c/.h` | reads the TSVs, writes job files, spawns `luxcdb serve --detach`, polls state/done at 4 Hz while a job runs, maps the focused thumbnail | ~400 lines |
| `luanti_ui.c` | store view, card buttons, Details, Downloads, New-world box, world actions, progress line, confirm holds, pointer hover | ~800 |
| `sim/test_luanti.py` + stub `luxcdb` | simulator tests (section 17.3) | — |

### Changed files

| file | change |
|---|---|
| `LM/games.h`, `LM/games.c` | `GC_LUANTI` (10th category, only when `/usr/local/bin/luxanti` exists); world entries `luanti:<folder>`; two action rows, excluded from All and Recent; `games_build_app` for worlds |
| `LM/ui.c` | `scene_games()`/`games_key()` hand over to `luanti_ui.c` for the Luanti category and the store; 4 wrappers export `header`, `hints`, `caps`, `say`; new edit modes for find and world name |
| `LM/input_dev.c` | DualSense △ (`LUXPAD_TRIANGLE`) → `K_PLAY`, so a pad reaches Find (today no pad button does) |
| `LA/patches/0007-builtin-gc-and-http-stub.patch` | about 8 lines of builtin Lua (section 16) |
| `LA/Makefile` | builtin hash table follows the patches; `dist` adds luxcdb, the catalogue and the CA bundle |
| `LA/luxanti-run` | shared content lock |
| `LA/la_sound.cpp` | P3 only: PCM lookup by content key |
| `LA/la_sha256.c`, `LA/compat/my_sha256.h`, `LA/sources.mk` | L only: replace the OpenSSL-licensed SHA-256 |

## 5. Build and dependencies

All builds are static, soft-float MIPS32r2, with LA's musl.cc `mipsel-linux-muslsf` toolchain and
LA's CFLAGS (`-O2 -march=74kc -mtune=74kc -msoft-float -mno-mips16 -fno-pic -mno-shared
-ffunction-sections -fdata-sections`). Every new dependency is fetched by `CD/deps.sh` with a pinned
version and checked with `sha256sum -c deps.sha256`. Nothing binary is committed.

| dependency | pin | sha256 | licence, as used |
|---|---|---|---|
| Mbed TLS (with TF-PSA-Crypto) | 4.1.2 LTS, supported to 2029-03: `https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.1.2/mbedtls-4.1.2.tar.bz2` | `392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126` | Apache-2.0 OR GPL-2.0-or-later, **used under GPL-2.0-or-later** |
| curl | 8.23.0, same tarball luxcast pins: `https://curl.se/download/curl-8.23.0.tar.xz` | `8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5` | curl (MIT-style) |
| jsmn | commit `fdcef3ebf886`, same pin as luxcast: `https://raw.githubusercontent.com/zserge/jsmn/fdcef3ebf886fa210d14956d3c068a653e76a24e/jsmn.h` | `1ed6154dedf009212a08a397e9c4ed50a0ce31d5a8301bb294e137ae3188c13b` | MIT |
| CA bundle | curl's `cacert-2026-11-05.pem`, 118 Mozilla roots, 200,116 B: `https://curl.se/ca/cacert-2026-11-05.pem` | `427c064216761a1e72a8b30f0d954d08cb6e4435a82091fb865afd20c8497285` | MPL-2.0 data file, not linked |
| zlib 1.3.1, libpng 1.6.50 | reused from LA's sysroot (`LA/deps.sha256`); CD's Makefile runs `make -C ../luxanti deps` first | — | Zlib, libpng-2.0 |
| P3: Tremor, libogg | luxspd's pins: Tremor `820fb3237ea81af44c9cc468c8b4e20128e3e5ad`, libogg tag `v1.3.5`; add a release-tarball sha256 for libogg | — | BSD-3-Clause |

**Mbed TLS.** CMake, static, programs and tests off, with
`MBEDTLS_USER_CONFIG_FILE="lux_tls_user.h"` and
`TF_PSA_CRYPTO_USER_CONFIG_FILE="lux_crypto_user.h"`. These are Study B's trimmed configs, now under
`CD/config/`:

- client only: no server, DTLS, renegotiation or PKCS7;
- `MBEDTLS_SSL_OUT_CONTENT_LEN 4096`;
- AES-GCM with `MBEDTLS_GCM_LARGE_TABLE`, and ChaCha20-Poly1305;
- X25519, P-256 and P-384; ECDSA and RSA verify; SHA-2;
- **plus `MBEDTLS_THREADING_C` and `MBEDTLS_THREADING_PTHREAD`**: two lanes share curl's TLS session
  cache, PSA's key store and the RNG.

`MBEDTLS_ECDH_VARIANT_EVEREST_ENABLED` stays off: `tf-psa-crypto/drivers/everest` is Apache-2.0
only.

**curl.** CMake, static, with these options:

- `CURL_USE_MBEDTLS=ON`;
- `CURL_ZLIB=ON` (gzip for JSON);
- `ENABLE_THREADED_RESOLVER=ON` (DNS lookups can time out); socketpair stays enabled, since the
  resolver signals through it;
- `USE_NGHTTP2=OFF`, `CURL_USE_LIBPSL=OFF`, `CURL_CA_BUNDLE=none`, `CURL_CA_PATH=none` (the bundle
  is set per handle).

Disabled, as in Study B's `build-curl-min.sh`: every protocol except HTTP and HTTPS, cookies,
alt-svc, HSTS, netrc, DoH, all authentication methods and verbose strings. **`CURL_DISABLE_PROXY=ON`
as well**: no `*_proxy` environment variable can redirect traffic.

**Makefile targets (CD):**

| target | what it does |
|---|---|
| `luxcdb` | MIPS, stripped |
| `luxcdb-host` | the same sources and pinned libraries built for x86, for tests |
| `check` | host tests |
| `check-mips` | tests under qemu |
| `fuzz` | fuzz drivers |
| `check-softfloat` | 0 FPU instructions, as in LA |
| `licence-check` | fails on any `Hacl_` symbol (Everest), any OpenSSL symbol, or a source file without an SPDX header |
| `catalog` | regenerates the catalogue |
| `catalog-check` | network: lists moved releases and new games |

Size: Mbed TLS ≈ 272 KB and curl ≈ 382 KB (Study B's trimmed builds), plus libpng, zlib and our
code: ≈ 1 MB of static text *estimate*, in a binary that is never resident during play.

## 6. Device paths and formats

```
/usr/local/bin/luxcdb
/usr/share/luxcdb/catalog.tsv, cacert.pem
user/ = /root/.local/share/luxanti                     (LUANTI_USER_PATH, unchanged)
  games/<name>/  mods/<name>/  textures/<name>/        installed content, upstream layout and .conf metadata
     .luxcdb.manifest                                  our install record (below)
  worlds/<folder>/world.mt, map_meta.txt               plus luxcdb_game_key = author/name
  minetest.conf                                        texture_path (P2); other lines untouched
  pcm/<size>-<crc32>.pcm                               P3: decoded sounds of downloaded content
  .luxcdb/lock                                         content lock
  .luxcdb/dirty                                        targets whose durability is not confirmed
  .luxcdb/local.tsv                                    local marks: oom, broken, hidden
  .luxcdb/dl/A__N__R.zip[.part] + .json                downloads and their release records (resume)
  .luxcdb/stage/  .luxcdb/trash/                       disposable
  cache/luxcdb/  games.tsv txp.tsv mods-*.tsv search-*.tsv installed.tsv worlds.tsv
                 thumb/A__N.argb  desc/A__N.txt  info/A__N.tsv  pre/A__N.tsv
/run/luxcdb/  queue/  done/  state  pid  serve.lock    tmpfs (/run is 4 MB in all; these are tiny)
```

`/tmp` and `user/` are on the same f2fs, but luxcdb keeps all of its temporary files under
`user/.luxcdb`, so every final step is a rename within one directory tree.

**Job file.** `queue/<prio>-<unix-ms>-<rand>.job`, where prio is 1 for interactive jobs and 5 for
installs and removals. It is written as `.tmp` and renamed, one `key=value` per line:

```
op=install          # list|search|info|thumb|preflight|deps|install|update|remove|gc|cancel|pause|resume
key=Wuzzy/tutorial
release=<id>        # optional: default is the catalogue pin, else the list's release
reason=new          # new|update|dependency (sent to ContentDB, as upstream)
world=<folder>      # optional: enable in this world when done (mods)
unfit=0             # 1 = the user confirmed a Too big install with the 2 s hold
cap=auto            # auto (catalogue) | 256 | off
```

**State file.** `/run/luxcdb/state` is replaced (tmp + rename) at most 4 times a second, one
`key=value` per line: `pid`, `job`, `op`, `key`, `title`, `phase` (queued, waiting, resolving,
downloading, verifying, unpacking, fixing, installing, syncing, done, failed, paused, cancelled),
`done`, `total`, `files`, `rate`, `eta`, `paused` (menu, memory, net, clock, busy), `queued`.

**Done file.** `/run/luxcdb/done/<job>` holds one line: `ok`, or `err <code> <text>`. LuxMenu
deletes it once shown.

**TSV files.** One header line `#luxcdb-tsv 1 <columns>`. Fields are sanitized: tabs and control
characters become spaces, invalid UTF-8 becomes U+FFFD, and lengths are capped.

| file | columns |
|---|---|
| `games.tsv` | key, title, author, short description (≤ 200 B), live release, pinned release, class, Δ MB, zip MB, map generator, fixes, flags, note, installed release, has thumbnail |
| `txp.tsv`, `mods-*.tsv`, `search-*.tsv` | the same columns where they apply |
| `installed.tsv` | type, key, folder, title, release, fixes, broken |
| `worlds.tsv` | folder, world name, gameid, game title, game key, game present, class, mode, map generator, mods enabled |

A thumbnail `.argb` is a 16-byte header (`LXA1`, width, height, 0) followed by premultiplied
0xAARRGGBB pixels: the format of LuxMenu's `struct sprite`.

**Manifest.** `.luxcdb.manifest` (text) holds `key=`, `release=`, `sha256=` (of the zip),
`installed=`, `fixes=` and `luxcdb=`, then one line per file: `f <size> <crc32> <relative path>`,
taken after the fixes. Luanti ignores the dotfile.

## 7. ContentDB requests

`Q` = `protocol_version=54&engine_version=5.18.0&hide=nonfree&hide=desktop_default`, what a 5.18
desktop client sends. Studies A and C found `5.18.0-luxmips` accepted and treated the same:
ContentDB keeps only MAJOR.MINOR.

| purpose | request | size |
|---|---|---|
| games | `GET /api/packages/?type=game&Q` | 178 packages, 46 KB (14 KB gzip) |
| texture packs (P2) | `GET /api/packages/?type=txp&Q`, plus `fmt=keys` lists for `tag=16px`, `less_than_px`, `32px`, `64px`, `128px` (the short format has no tags) | 32 KB + 5 × < 4 KB |
| mods for game G (P2) | `GET /api/packages/?type=mod&game=G&sort=score&order=desc&limit=48&Q` (More: 96, then 192 at most) | ≤ 250 B per package |
| mod search (P2) | `…&type=mod&q=<text>&limit=48&Q`, with or without `game=` (that filter misses mods that support all games) | small |
| details | `GET /api/packages/<a>/<n>/`: long description, licence, media licence, content warnings, tags, dev state | a few KB |
| release record | `GET /api/packages/<a>/<n>/releases/<R>/`: `size`, `sha256`, `url`, title, date | < 1 KB |
| dependencies (P2) | `GET /api/packages/<a>/<n>/dependencies/?only_hard=1&Q` | small |
| updates (P2) | `GET /api/updates/?type=mod&type=game&type=txp&Q`, Installed screen only, cached 24 h | 107 KB (48 KB gzip) |
| download | `GET /packages/<a>/<n>/releases/<R>/download/?reason=new\|update\|dependency` → 302 → `https://cdn.content.luanti.org/uploads/<hash>.zip` | 0.03–91 MB |
| preflight | Range GET on the release record's `url` (CDN): the last 64 KiB, then the central directory | ≤ 2 MiB |
| thumbnail | the list's `…/thumbnails/1/<f>` with `/1/` → `/2/` (as upstream's `screenshots.lua`) → 302 → CDN PNG, 270×180 | ≈ 87 KB |

Request headers:

- User-Agent: `Luanti/5.18.0-luxmips (Linux mipsel) luxcdb/1`.
- `Accept-Encoding: gzip` for JSON only; identity for zips and PNGs.
- `Accept-Language: en`.

Downloads go through `…/download/?reason=` so that ContentDB's statistics stay right. Preflight goes
straight to the CDN and counts as nothing.

## 8. luxcdb

### 8.1 Process model

- **Start.** LuxMenu spawns `luxcdb serve --detach` (vfork + exec, not `sys_run`) when it queues a
  job and `/run/luxcdb/pid` is not alive. The child double-forks and calls `setsid`, so luxmenud
  keeps no child. It takes `flock(/run/luxcdb/serve.lock, LOCK_EX|LOCK_NB)`, which keeps it a single
  instance, runs `recover`, then works the queue.
- **Priority.** It sets its own priority: nice 10 and I/O best-effort 7.
- **Threads.**
  - Main thread: inotify on `/run/luxcdb/queue` and on `/run` (for `luxmenu.front`), the state
    writer, and guard samples every 2 s.
  - Interactive lane: lists, details, thumbnails, preflight, dependencies.
  - Install lane: installs, updates, removals, deletion of trash.
- **Connections.** Each lane keeps one curl easy handle per host alive for at most 15 s idle
  (`CURLOPT_MAXAGE_CONN`). One `CURLSH` shares DNS and TLS sessions, with pthread lock callbacks.
- **Interactive jobs coalesce**: a newer thumbnail or details request for the same key replaces the
  older one, and LuxMenu waits 300 ms after the focus stops moving before asking.
- **Idle exit**: 60 s after both lanes are idle and the queue is empty.
- **Survives LuxMenu restarts**: its state lives in `/run`.

### 8.2 Resource rules

**Pause rule.** When `luxmenu.front` is replaced and `state` is not `menu`:

1. Both lanes stop at the next safe point: the end of a 64 KiB write, the end of a file while
   unpacking, or just before a swap.
2. Connections close, and luxcdb exits with code 0.
3. LuxMenu spawns it again when it is back in front and the queue is not empty.

**Content lock.** luxcdb takes `LOCK_EX|LOCK_NB` around every swap, removal, and world or config
write. If the lock is busy, it reports `paused=busy` ("Waiting for the game to close") and retries
every 2 s.

**Memory guard.** It reads `/proc/meminfo` (MemAvailable) and `/proc/vmstat` (pswpin) every 2 s with
`read()`, never by forking. The thresholds are those of the `vf320-swap-wifi` note:

| condition | action |
|---|---|
| MemAvailable ≥ 8 MiB | an install may start |
| MemAvailable < 4 MiB, or swap-in > 1500 pages/s for 3 samples | install lane pauses |
| MemAvailable > 8 MiB and swap-in < 200 pages/s for 10 s | install lane resumes |
| paused for 2 min | job fails with `memory` |

**Write-behind window.** Downloads, unpacking and fixes all write to the stick, which also holds
swap and shares the USB bus with the Wi-Fi dongle. So:

- every written file gets `sync_file_range(WRITE)` after each 256 KiB;
- once more than 4 MiB of written data is not confirmed, the oldest ranges or files get
  `sync_file_range(WAIT_BEFORE|WRITE|WAIT_AFTER)` and `posix_fadvise(DONTNEED)`, then are closed
  (≤ 64 files open);
- the zip being read gets `DONTNEED` behind the reader.

This is luxremote's upload pattern (`luxremote.c:916-944`) extended to many files.

### 8.3 HTTPS policy

**Hosts and redirects.**

- `CURLOPT_PROTOCOLS_STR "https"`; only the clock-sync handle uses `"http"`.
- Redirects are not automatic. luxcdb follows at most 3 `Location`s itself, and each must be
  `https://` on exactly `content.luanti.org` or `cdn.content.luanti.org`, port 443.

**Certificates.**

- `CURLOPT_SSL_VERIFYPEER 1`, `CURLOPT_SSL_VERIFYHOST 2`, `CURLOPT_CAINFO
  /usr/share/luxcdb/cacert.pem`, TLS 1.2 at least.
- Today ISRG Root X2 anchors ContentDB's chain (leaf P-256 ← YE1/YE2 ← Root YE ← X2): a full
  handshake verifies 3 P-384 signatures and 1 P-256.
- The full Mozilla bundle is used on purpose. A curated subset would be brittle, and the cost is
  acceptable in a helper: 52 M instructions and ≈ 256 KB per new connection, since curl with Mbed
  TLS parses the CA file again for each.

**Ciphers.**

- `CURLOPT_TLS13_CIPHERS "TLS_CHACHA20_POLY1305_SHA256"` and `CURLOPT_SSL_CIPHER_LIST
  "TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256:TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256"`.
  Both hosts accept a ChaCha20-only offer and pick AES-GCM whenever it is offered; ChaCha20 costs
  44–46 instructions per byte against 376 for AES-256-GCM.
- On `CURLE_SSL_CONNECT_ERROR`, retry once with the AES-128-GCM suites added, remember that per host
  for the process, and log it.

**Session resumption.** Through the CURLSH: a reconnect costs 83 M instructions instead of 298 M.

**Timeouts.** Connect 10 s. `CURLOPT_LOW_SPEED_LIMIT 1024` with `CURLOPT_LOW_SPEED_TIME 30`. API
requests 60 s in total.

**Body caps** (`CURLOPT_MAXFILESIZE_LARGE`, and checked again in the write callback):

| body | cap |
|---|---|
| headers | 16 KiB |
| JSON | 1 MiB |
| thumbnail | 512 KiB |
| preflight | 2 MiB |
| zip | exactly the release's `size` |

**Resume.** `CURLOPT_RESUME_FROM_LARGE`:

| answer | action |
|---|---|
| 206 | append |
| 200 | restart from 0 |
| 206 that does not start at the offset asked for, or names another total size | restart from 0 (never written at the wrong offset) |
| 416 | treat the file as complete and verify it |

**Clock.** TLS runs only when `time()` ≥ the build time compiled into luxcdb. Otherwise luxcdb sends
one plain-HTTP `HEAD http://content.luanti.org/` and sets the clock from its `Date:`. It only ever
moves the clock forward, and only to a date between the build time and two years after it (review
2026-11-23: a forged date far ahead made every certificate look expired until a reboot). It trusts
the header no more than `40-time.sh` does. Then it writes `/run/lux-timesync`. If the clock is still wrong, the job fails with `clock`.

**Network.** With no default route in `/proc/net/route`, luxcdb reports `paused=net` ("Waiting for
Wi-Fi") and retries every 10 s for up to 10 min.

### 8.4 Install pipeline (one job)

1. **Release record.** `GET /api/packages/A/N/releases/R/` gives size, sha256 and url. A null
   sha256 fails with `nohash` ("ContentDB has not checked this version yet; try later"). Study C
   found none among the newest releases of 137 packages.
2. **Admission.**
   - MemAvailable ≥ 8 MiB.
   - Free space on the user file system ≥ size + max(3 × size, the catalogue's unpacked size) +
     256 MiB. Study B measured unpacked sizes of 1.2–2× the zip (VoxeLibre 84 → 104 MB, Mineclonia
     30 → 60 MB, NodeCore 1.4 → 2.4 MB).
3. **Download** to `.luxcdb/dl/A__N__R.zip.part`, with the record saved next to it as `.json`.
   - If a `.part` for the same record exists, its bytes are hashed first (49 instructions per byte)
     and the download resumes with Range.
   - SHA-256 (PSA) is updated with every chunk.
4. **Verify** size and sha256, then rename to `.zip`. On a mismatch, delete the file, download once
   more from scratch, then fail with `hash`.
5. **Scan** the central directory (8.5) for the exact unpacked total, and check free space again:
   ≥ total + 256 MiB.
6. **Unpack** into a fresh `.luxcdb/stage/<job>/x/`.
7. **Base folder and type**, as `pkgmgr.get_base_folder` and `get_folder_type` decide
   (`LT/builtin/mainmenu/content/pkgmgr.lua:250-306`).
   - The base is the top folder or its single subfolder.
   - `init.lua` means a mod; `modpack.conf` or `modpack.txt` a modpack, which is accepted as a mod;
     `game.conf` a game; `texture_pack.conf`, or nothing, a texture pack.
   - A type that differs from ContentDB's fails with `type`.
8. **Target.**
   - Games go to `user/games/<name>`, mods to `user/mods/<name>` (the name must match `^[a-z0-9_]+$`),
     texture packs to `user/textures/<name>`.
   - A game whose `normalizeGameId(name)` is `minetest` or `minetest_lite` fails with `conflict`:
     it is "Built in".
   - A folder already installed from a different author asks for confirmation (2 s hold).
9. **Fixes** (8.6) on the staged tree.
10. **Metadata** in the staged `.conf`, exactly as upstream writes it
    (`LT/builtin/mainmenu/content/contentdb.lua:92-132`):
    - `title` and `description` if missing;
    - `name` (not for games);
    - `author` and `release`;
    - `aliases`: for games, the last component of each alias that differs from the name.

    Then write `.luxcdb.manifest`, streamed to `.luxcdb.manifest.tmp` and renamed (memory stays
    constant; the zip's names are capped at 4 MiB in total, so the manifest stays under ≈ 5.3 MB).
11. **Durability.** Append `<dir>/<name> <key> <release>` (tab-separated) to `.luxcdb/dirty`, then call `syncfs()` in a child process
    with a 60 s watchdog: one sync per install, never per file.
12. **Swap**, under the content lock, through `syscall(SYS_renameat2)` (f2fs supports both flags):
    - a new package: `RENAME_NOREPLACE` from the stage to the target;
    - an update: `RENAME_EXCHANGE`. The old tree lands in the stage folder and is renamed into
      `.luxcdb/trash/`.
13. **Finish.**
    - If the `syncfs` completed, remove the target from `dirty` and delete the zip. If not, keep
      both: the next start verifies the package.
    - Run `scan` to rewrite the TSVs, and write the done file `ok`.

### 8.5 Zip rules

- **End of central directory** within the last 64 KiB + 22 B.
  - zip64 is rejected: EOCD fields of 0xFFFF or 0xFFFFFFFF, or a zip64 locator.
  - Multi-disk archives are rejected.
  - The central directory's offset and size must lie inside the file.
- **The central directory is walked from disk** with a 64 KiB buffer, so memory does not grow with
  the number of entries. libzip needs ≈ 245 B per entry: 2.6 MB for Mineclonia's 10.6k entries.
- **Entries.**
  - Method 0 or 8; the encryption bit is rejected.
  - The data-descriptor flag is allowed, since sizes come from the central directory.
  - The local header's name must equal the central directory's, and the local header must lie
    before the central directory.
- **Names.**
  - UTF-8; CP437 is converted to UTF-8 when bit 11 is clear.
  - No NUL or control characters, no `\`, not absolute, no `.`, `..` or empty components.
  - A component ≤ 255 B, the path ≤ 1024 B, depth ≤ 16.
- **Entry types**, from the Unix external attributes: only regular files and directories. Symlinks,
  devices and FIFOs are skipped and logged. Permission bits are ignored: files 0644, directories
  0755.
- **Limits.**
  - At most 65,535 entries.
  - Each entry ≤ 200 × its compressed size + 1 MiB.
  - The total ≤ min(1 GiB, free space − 256 MiB).
- **Extraction.**
  - Every path component is opened from the stage's directory fd with `openat(…,
    O_DIRECTORY|O_NOFOLLOW)` or created with `mkdirat(…, 0755)`, never by joining strings.
  - Files are created with `openat(…, O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0644)`.
    Duplicate names and file/directory clashes therefore fail, and the archive is rejected.
  - Raw inflate (windowBits −15) in 64 KiB chunks; CRC-32 and size are checked per entry.
- **Any rejection** deletes the stage, installs nothing, and fails with `zip:<reason>`.

### 8.6 Install-time fixes

**Image cap at 256 px.**

- Applies when the catalogue says `cap256`, or for an untested game when the user ticks "Reduce
  images" under More…. It is never automatic: `[combine` offsets and HUD sizes are in source pixels.
- Every PNG whose larger side is above 256 px gets a power-of-two box downscale in premultiplied
  alpha.
- Vertical frame strips (h = k × w) are scaled by their width, so the frame count stays.
- libpng streams rows. An interlaced image above 4 MB decoded is left as it is. Sizes are computed
  in 64 bits: on the 32-bit projector, 32768 × 32768 × 4 wrapped to 0, and libpng wrote rows into
  a 0-byte block (review 2026-11-23).
- Limits on the CPU the fix may burn: at most 16384 px per side and 64 Mpx per image, and 256 Mpx
  decoded per install. The largest of the 21 corpus packages needs 30 Mpx (MineClone2). Images above
  the limits are left as they are and logged. Pause and Cancel stop the fixing between files and
  every 64 rows.
- The decoder's buffers belong to the caller, whose `setjmp` branch frees them: before that, every
  damaged image leaked up to 4 MiB (found by the PNG fuzzer during the 2026-11-23 fixes).
- The catalogue can name exceptions with `nocap=<glob>`.
- Study C examples: Minetest Classic's 640 px skybox; PRANG! 33 → 1.6 MB; Slide Space
  25 → 1.7 MB.

**GUI halving** (texture packs). Images above 64×64 at half size: the rule `LA/Makefile:132-136`
applies to Minetest Game, whose 9-slice form background border is patched to 5 px.

**Map generator.** Chosen at world creation (10.1).

**Ogg → PCM** (P3). See 10.6.

### 8.7 Atomicity and recovery

**Invariant.**

- `games|mods|textures/<name>` always holds the complete old tree or the complete new one.
- Everything else lives in `.luxcdb/{dl,stage,trash}` and can be thrown away.
- The only durable intent is `.luxcdb/dirty`.

**`recover`** runs at every serve start, or as `luxcdb recover`:

1. Delete `stage/*`. Delete `trash/*` in the background, yielding every 500 files.
2. Verify each tree listed in `dirty` against its manifest: size and CRC-32 of every file, ≈ 25
   instructions per byte. The manifest is read line by line, with no size cap.
   - Only a tree whose manifest names the key and release of the `dirty` line is judged. A tree
     with no readable manifest (a game copied by hand) or with another release's manifest (the
     power went before the swap) is left where it is and logged (review 2026-11-23: these were
     trashed). An old-format line (`<dir>/<name>` alone) judges only a tree that has a manifest.
   - A damaged package goes to the trash, is marked `broken` in `local.tsv`, and gets a "Reinstall"
     offer, which uses the kept zip when it is still there.
3. Clear `dirty` after a completed `syncfs`.
4. List partial downloads (`dl/*.part` with their `.json`) as paused jobs. Delete `.part` files
   older than 7 days.

Queued jobs that had not started are lost on reboot, because `/run` is tmpfs. That is accepted:
partial downloads are found again.

**Other writes.**

- A new world is built in `worlds/.new-<rand>/` and renamed into place.
- Edits to `world.mt`, `map_meta.txt` and `minetest.conf` go to a temporary file plus a rename, and
  keep every other line.
- Removal is a rename into `trash/`, then deletion.

Why one `syncfs` and verification instead of an fsync per file: f2fs checkpoints were seen hanging
for minutes under memory pressure, and after a kernel oops (`vf320-luxanti` memory note). With the
watchdog, a hang delays nothing but the "dirty" clean-up, and it happens in a separate process, not
in the menu.

### 8.8 Preflight for untested games

luxcdb reads the zip's central directory from the CDN with Range requests and, without downloading
the zip, counts:

- Lua source bytes;
- PNG count and bytes;
- Ogg bytes;
- model files;
- entries and the unpacked total.

Study C's census of 62 games sets the hint:

| Lua source in the zip | hint shown |
|---|---|
| ≤ 330 KB | "probably fits" (every class A game) |
| 330–730 KB | "may not fit" (mixed) |
| ≥ 730 KB | "probably too big" (every game measured +8 MB or more) |

The card says, for example: "Lua code 1.3 MB: probably too big for this projector (estimate)". The
predictor misses small-Lua games that are image-heavy or churn the GC; the PNG bytes are shown next
to it.

### 8.9 Local operations (CLI, synchronous)

These take ≤ 0.1 s, except deletions, which are queued as `gc` jobs.

- `luxcdb scan` writes `installed.tsv` and `worlds.tsv`.
- `luxcdb world new --game ID --title T [--mapgen M] [--mode creative|survival] [--key A/N]`:
  - **Folder:** `[a-z0-9_-]{1,32}` from the title (Cyrillic transliterated, else `world_<n>`),
    unique.
  - **world.mt:** exactly what `loadGameConfAndInitWorld` writes (`world_name`; `gameid`;
    `backend = sqlite3`, or `dummy` when game.conf says `map_persistent = false`;
    player/auth/mod_storage on sqlite3; `creative_mode`; `enable_damage`), plus
    `luxcdb_game_key = A/N`. Luanti keeps unknown keys.
  - **map_meta.txt:** `mg_name = M`, `seed = <random u64 from getrandom()>`, `[end_of_params]`.
    Luanti keeps an existing file (`subgames.cpp:438-447`).
  - Worlds of the built-in Minetest Game get no `map_meta.txt`: v6, as today.
- `world rename W T` changes `world_name` only.
- `world delete W` renames the world into the trash.
- P2: `world mods W +m -m …` and `world game W minetest` (switch a lite world to the full game).
- P2: `txp use NAME|none`.
- `remove TYPE/NAME` is queued as a job, so it is serialised with installs.

## 9. Catalogue

`CD/catalog/catalog.tsv`, installed as `/usr/share/luxcdb/catalog.tsv`. Examples from Study C:

```
#key                    type class release delta_mb zip_mb unpacked_mb mapgen     fixes  flags note
Wuzzy/tutorial          game A     <pin>   -1.4     6.0    <mb>        singlenode -      -     Learn the basics
maccam912/backcountry   game A     <pin>   -1.6     2.2    <mb>        v7         -      beta  Survival sim
sfan5/minetest_classic  game A     <pin>   -2.7     0.8    <mb>        v6         cap256 -     Mapgen GC via patch 0007
Warr1024/nodecore       game B     <pin>   +8.3     1.4    <mb>        v6         -      cpu   Server 10-24x MTG at idle
ryvnf/mineclonia        game C     <pin>   +194     30.4   60          -          -      -     3514 items, Lua 91 MB
AFCM/subway_miner       game X     <pin>   -        12.2   <mb>        -          -      -     Crashes on 5.18 strict vectors
TenPlus1/bonemeal       mod  A     <pin>   +0.0     0.1    <mb>        -          -      -     For Minetest Game
```

`delta_mb` is the memory delta over Minetest Game (lite), after the listed fixes. Flags: `beta`,
`wip`, `cpu` (server CPU), `gc` (GC churn), `firststart` (a heavy first start), `kbd` (needs a
keyboard), `retry` (start twice).

| class | meaning | label | install |
|---|---|---|---|
| A | Δ ≤ +3.5 MB over MTG-lite and server CPU ≤ ~2× MTG | green "Fits" | normal |
| B | +3.5 to +8 MB, or a CPU or transient-memory risk | amber "Tight" | allowed; warning on the card and before play |
| C | above +8 MB even with images capped | red "Too big" | only with a 2 s OK hold |
| X | broken on 5.18 as shipped | red "Broken" | disabled unless a row carries a fix |
| ? | not in the catalogue | grey "Untested" | allowed; preflight hint |

First content, all from Study C:

- **A:**
  - Tutorial, Backcountry (beta), Minetest Classic (cap256; its mapgen-environment GC comes from
    patch 0007), Agent X, Box World 3D, Labyrinth, Alter, Jail Escape (wip).
  - Thinking With Arrows (ContentDB serves 0.4 to 5.18), Cave Game (v7), Void and "The secret story
    of spacetravel" (both v7: they crash on v6).
  - With cap256: PRANG!, Slide Space, Sokoblox, Balloonair (carpathian), The Unexpected Gambit
    (flat).
  - With notes: Eyeballs (gore, GC churn) and Shadow Forest (GC churn).
- **B:** NodeCore and NodeCore ALPHA (CPU), Glitch (builds 16 levels on the first start), Klots,
  Nodeverse, Minegistics.
- **C:** Mineclonia, VoxeLibre, Repixture, Exile, Hades Revisited, Asuna, Lord of the Test,
  Voxelgarden, Lazarr!, Castrum (CPU), Extra Ordinance (CPU: measured on the projector 2026-12-07, its
  arena takes about 12 minutes to build; README "Games that need more than the defaults"), COW (Lua
  heap grew to 313 MB in 15 s), and the rest of Study
  C's §3c. The no-cURL crashers that load with patch 0007 keep their measured class.
- **X:** Subway Miner, The Velvet Crystal, The Library, Farlands Reloaded, Artifact and Blockbomber
  (5.18 strict vectors), BlockColor, XaEnvironment, Loria (needs a trusted mod for FFI). Little Lady
  is amber with the note "if the first start fails, start it again".
- **Mods (P2):** Study C §4 with its Δ values. worldedit is flagged `kbd`; i3, mesecons, xdecor,
  everness and moreblocks are red.
- **Texture packs (P2):** classed by tag, without rows.

**Pinning.**

- `release` is the tested release id. Installs use it unless the user picks More › "Install newest
  (untested)".
- A newer live release shows "Newer version (untested)".
- If ContentDB deleted the pinned release (404), the card offers the newest release, labelled
  untested.

**Maintenance.**

- `make -C CD catalog` regenerates the catalogue from `census/census-2026-11-23.json` and
  `overrides.tsv`; `make catalog-check` lists moved releases and new games.
- Device measurements override `delta_mb`.
- The catalogue ships with the luxanti dist: there is no separate download or trust channel.

**Local marks** in `.luxcdb/local.tsv` change the badges:

| mark | set when | badge |
|---|---|---|
| `oom` | the memory guard ended a game | "Did not fit here" |
| `broken` | the user marked it, or verification failed | "Broken" |
| `hidden` | the user hid it | not listed |

## 10. Worlds, mods, texture packs, updates, removal

### 10.1 Map generator for a new world of a downloaded game

Luanti enforces `allowed_mapgens` and `disallowed_mapgens` only in its own main menu (Study C §6),
so the choice is made here:

1. Candidates: every map generator, minus game.conf's `disallowed_mapgens`, and only the
   `allowed_mapgens` when that key is set.
2. The default is the first candidate from this list:
   - the catalogue's map generator;
   - the game's own `minetest.conf` `mg_name`;
   - the first of v7, flat, v6, valleys, carpathian, singlenode, fractal, v5.

The New-world box cycles through the candidates. Minetest Game keeps luxanti's v6 default.

### 10.2 Mode

New worlds of downloaded games default to Survival (damage on). Minetest Game keeps Creative, as
today. Open question (section 20).

### 10.3 Mods (P2)

Mods are installed globally in `user/mods` and enabled per world.

**Dependencies**, resolved before install:

1. Call `dependencies/?only_hard=1`.
2. A dependency name is satisfied by a mod of the world's game (modpacks included) or by an
   installed mod.
3. Otherwise pick a provider the way upstream does: an installed package first, then one by the
   same author, else the first listed (ContentDB lists them by score).
4. Recurse, up to depth 8 and 32 packages.

**Plan.** The user sees it first (for example "Installs mesecons + 2 dependencies, +4.1 MB of
images"). Each package is its own install job. When all are installed, luxcdb sets
`load_mod_<name> = true` for the mod, its dependencies and every mod of a modpack.

**Lite worlds.** If a dependency is a Minetest Game mod that the lite game drops (stairs, farming,
walls, xpanes, carts, boats, tnt, …), the screen says "needs the full Minetest Game" and offers
"Use full Minetest Game for this world" (`gameid = minetest`, with a memory warning).

**Costs.** Known memory costs from Study C §4 are shown, with a warning when the world's total would
exceed the +3.5 MB headroom.

**Removal** first sets `load_mod_<name> = false` in every world, then moves the mod to the trash.

### 10.4 Texture packs (P2)

- Installed in `user/textures/<name>`. They are global, as upstream: the `texture_path` line in
  `user/minetest.conf`.
- luxanti reads that line at start. In `--go` mode it never rewrites `minetest.conf`: patch 0003's
  `luxanti_exit_now` ends the process before `main.cpp:292`.
- The default filter is tags `16px` and `less_than_px`. 32 px is amber; 64 px and 128 px are red
  and listed only under "All sizes".
- GUI halving is applied at install (8.6).
- Removing the active pack clears `texture_path`.

### 10.5 Updates

- **Games**: the list's release against the installed `release` in game.conf. A pinned game updates
  only to its pin unless the user picks the newest.
- **Mods and texture packs** (P2): `/api/updates/` filtered to installed keys.
- An update is the same pipeline with `reason=update` and an EXCHANGE swap, so the old version stays
  playable until the swap.

### 10.6 Sound for downloaded content (P3)

- luxcdb links Tremor and libogg and decodes every `.ogg` of an installed game or mod to mono S16
  22050 Hz, as `make dist` does with ffmpeg.
- Files are named `user/pcm/<size>-<crc32>.pcm`, keyed by the Ogg file's bytes, so there are no name
  clashes between games. The manifests count references.
- `la_sound.cpp`:
  - `loadSoundData(name, data)` computes the key (zlib `crc32` over the bytes, ≈ 25 M instructions
    for 7 MB of Ogg *estimate*) before it drops the data;
  - `pcm(name)` tries `user/pcm/<key>.pcm`, then `share/pcm/<name>.pcm`.
- Disk use is 44 KB per second of audio.
- Until P3, downloaded games are silent: la_sound plays only pre-decoded PCM.

### 10.7 Removal

- **A game.** The screen lists the worlds that use it and offers two choices, each confirmed with a
  2 s OK hold:
  - "Remove game": the worlds stay and show grey, "Game missing: Get it". The game is found again
    through `luxcdb_game_key` or the gameid.
  - "Remove game and N worlds".
- **Built-in games** are never removable.
- **Mods and texture packs**: as in 10.3 and 10.4.

## 11. UX

### 11.1 Games › Luanti

The 10th rail row (`g_cat_y(9) = 614`, above the hints at 678) appears only when
`/usr/local/bin/luxanti` exists.

**Rows:**

1. **Get games…** (dashed, with the reason, when luxcdb is missing, like `Needs=`).
2. **New world…**
3. One row per world: name, game short tag, and a dot in the game's class colour (grey when the game
   is missing).

`installed.tsv` and `worlds.tsv` come from luxcdb. When they are missing or older than the `games/`
and `worlds/` folders, LuxMenu first runs `luxcdb scan`: on the first start after installing, after
luxanti-run made the default world, or after a game was copied by hand. It does not run again for
the same folder times, or within 30 s after a failure. Without the files (no luxcdb), the built-in
games and the world folders are listed as they are. Create & play with no game says "No game to
play: Get games… first".

**On a world row:**

- OK plays it, with `luanti.app`'s attributes: Remote=yes, Pad=yes, Leave=hold-menu.
- ▶ moves focus to the card's buttons: Play, Mods… (P2), Rename, Delete (2 s hold).
- The card shows the game, mode, map generator, last played and the class note.

**New world…** turns the card into a box:

| row | values |
|---|---|
| Game ◀▶ | installed games with class dots, built-in ones included; red needs the 2 s hold |
| Mode ◀▶ | Survival or Creative |
| Map ◀▶ | the candidates of 10.1 |
| Name | OK opens the on-screen keyboard; default "<Game> 1" |
| **Create & play** | creates the world and starts it |

### 11.2 Store view

The store is a sub-view of the hub with the hub's geometry: rail at x 96–294, list at x 336–810 with
7 rows of 58 px, card at x 856–1216.

- **Rail:** Recommended, More games, Too big & broken, Installed, Downloads (P2 adds Mods and
  Texture packs). PLAY on the rail refreshes the list; otherwise lists are cached for 24 h.
- **Rows:** title, author, size, state (Installed ✓, Update, 45 %, Paused, Failed) and a class dot;
  "n of N" and a page bar, as in the hub.
- **Card:**
  - the 270×180 thumbnail, title, author and 3 lines of description;
  - a facts line, for example "6.0 MB · Fits: ≈1.4 MB less memory than MTG lite · Map: singlenode";
  - focusable buttons:
    - **Install**, **Update** or **Play** (Play opens New world… with this game);
    - **Details**;
    - **More…**: Install newest (untested), Reduce images, Mark as not working / Clear mark,
      Remove.
- **Details:** a full-width page with the plain-text description (▲▼ scroll), licence, media
  licence, content warnings, tested release, what luxcdb changes (image cap, map generator), and
  the download and unpacked sizes.
- **Find:** PLAY in a list opens LuxMenu's on-screen keyboard (EN/RU). In games and texture packs it
  filters the loaded list by title, author and description, ignoring case. In Mods it runs a server
  search.
- **Downloads:** rows with phase, MB, rate and ETA; card buttons Pause/Resume and Cancel; failed rows
  show the reason and Retry.
- **On every LuxMenu screen** while a job runs: a thin progress line above the hints ("Installing
  Tutorial 45 %"), and a `say()` toast when it ends.
- **Thumbnails:** LuxMenu asks for the focused row's thumbnail after 300 ms at rest, plus the next
  two rows, and maps only the focused `.argb`. The gfx record/diff keys sprites by pointer, so a new
  thumbnail must arrive as a new mapping or bump a generation in the draw parameters.

### 11.3 Key maps

The store uses only keys that LuxMenu already routes.

| action | IR remote | DualSense | phone (LuxRemote) | USB keyboard / mouse |
|---|---|---|---|---|
| move | ▲▼◀▶ | D-pad, left stick | touch D-pad; touchpad hover focuses | arrows; hover |
| select, install, play | OK | ✕ | OK; left click | Enter; left click |
| back one level | BACK (held 1 s: Home) | ○ | BACK; right click | Esc, Backspace; right click |
| go to the card's buttons | ▶ | ▶, or OPTIONS | ▶ | → |
| find (list), refresh (rail) | PLAY | △ (new: △ → `K_PLAY`) | PLAY | Space |
| confirm destructive or unfit | hold OK 2 s (ring) | hold ✕ 2 s | hold OK | hold Enter |
| volume | VOL±, MUTE | – | VOL± | – |
| Settings panel, Source drawer | MENU, INPUT (as today; not used by the store) | PS = Home | MENU | – |
| in a game | unchanged | unchanged | unchanged | unchanged |

### 11.4 Messages

Each error code maps to one short line with one action:

| code | message | action |
|---|---|---|
| `net` | "No connection" | Retry |
| `clock` | "Network time is not set: check Wi-Fi" | Retry |
| `tls` | "Secure connection failed" | none; never bypassed |
| `nohash` | "ContentDB has not checked this version yet" | try later |
| `hash` | "Download was damaged" | Retry |
| `space` | "Needs X MB, Y MB free" | Remove… |
| `memory` | "Paused: memory is low" | none |
| `zip` | "Damaged or unsupported archive" | none |
| `type` | "Not a game" (or "Not a mod", …) | none |
| `conflict` | "Already built in" | none |
| `busy` | "Waiting for the game to close" | none |
| `404` | install: "That version is no longer on ContentDB"; remove: "It was not installed"; list: "ContentDB did not find the list" | OK |
| `http` | 429 or 5xx: "ContentDB is busy: try later"; other: "ContentDB refused the download" | Retry |
| `json` | "ContentDB sent something unexpected: try again later" | Retry |
| `io` | "Could not write to the USB stick" | none |
| `toolarge` | "ContentDB sent too much: try again later" | Retry |
| `internal`, anything else | "Something went wrong in luxcdb" / "Something went wrong: try again" | none |

No raw code or server text reaches the screen. Details shows ContentDB's `dev_state` in words
("No longer developed" for `AS_IS`) and the tested version without its release number.

The Games hub is English-only today, so the store is too. Russian strings are an open
decision (section 20).

## 12. Memory and CPU budget

| process | when | memory | CPU (IPC 0.6–1.0 at 1008 MHz: 1 G instructions ≈ 1.0–1.65 s) |
|---|---|---|---|
| luxanti | during play | **+0 MB** (P3: about 20 KB for the key map) | +0 (P3: CRC-32 of the Ogg data at load) |
| luxcdb | store open or a job queued, LuxMenu in front | heap ≈ 1.5–2 MB at peak *estimate*; RSS ≈ 3 MB with the touched code | see below |
| LuxMenu | store open | ≤ 0.2 MB of heap for lists of ≤ 300 rows, plus one mapped 194 KB thumbnail; 0 elsewhere | a 4 Hz state poll while a job runs; the scene is recorded again only when the state changed or a thumbnail is due (the store at rest: 3 passes in 6 s, from the 2 s status poll; it was 22) |

**luxcdb heap.** It is made up of:

- up to 4 connections, each ≈ 256 KB of parsed CA plus 35–65 KB of TLS plus curl's handles (Study B:
  one connection 471 KB peak and 315–334 KB kept; two connections 800 KB peak and 646 KB kept);
- JSON ≤ 0.3 MB;
- unzip ≈ 0.2 MB;
- the PNG cap ≈ 0.2 MB.

The test limit is 2.5 MB.

**luxcdb CPU** (instruction counts from Study B):

| work | cost |
|---|---|
| games list, first request | 316 M |
| a later request on the same connection | 13 M |
| NodeCore install | 0.66 G with ChaCha20 (1.14 G with AES) |
| Tutorial install (6 MB) | ≈ 1.5 G *estimate* (handshakes ≈ 0.6 G with CA parsing, then 46 + 49 + 25 instructions per byte) |
| Mineclonia install (class C) | 5.5 G |

- **Headroom:** 18.8 MB MemAvailable with LuxMenu idle (Study B). luxcdb takes about 15 % of it. The
  game's budget does not change.
- **Transfer time** at the measured 6–9 Mbit/s: Tutorial ≈ 6–8 s, Mineclonia ≈ 28–41 s.
- **CPU share during a download:** ChaCha20 3–8 %, SHA-256 about 5 %.
- **Not measured yet:** the f2fs file-creation rate on the stick (the device test does).

## 13. Failure handling

| situation | detected by | behaviour |
|---|---|---|
| no Wi-Fi or default route | `/proc/net/route`; connect error | `paused=net`, retry every 10 s for up to 10 min, then `net`; cached lists stay browsable, marked stale |
| DNS failure, timeouts | threaded resolver; connect 10 s | back-off of 2, 8 and 30 s |
| clock before the build time | `time()` | one HTTP-Date sync (forward only); else `clock` |
| certificate does not verify | `CURLE_PEER_FAILED_VERIFICATION` | `tls`, never bypassed; if the clock looks wrong, resync once and retry |
| server refuses ChaCha20 | handshake error | one retry with AES-128-GCM added, remembered per host |
| 429, 5xx | status | back-off of 2, 8 and 30 s; Retry-After honoured; at most 3 tries |
| pinned release gone (404) | status | offer the newest, labelled untested |
| other 4xx | status | fail with the code |
| stall (< 1 KiB/s for 30 s), dropped connection | low-speed limit; curl error | reconnect and resume with Range, 3 tries, then Paused (`.part` kept) |
| size or sha256 mismatch | verify step | delete, one fresh download, then `hash` |
| disk space | `statvfs` before the download and after the scan; `ENOSPC` | `space` with the numbers; stage removed; `.part` kept |
| low memory, swap storm | `/proc` every 2 s | pause; `memory` after 2 min |
| app, game, console or cast in front | `/run/luxmenu.front` via inotify | stop at a safe point and exit; resume later |
| game running at swap time | content lock | wait (`busy`) |
| damaged or hostile zip | zip reader | `zip:<reason>`; nothing installed |
| wrong type, id conflict | detection | `type` or `conflict` |
| `syncfs` hangs | 60 s watchdog | "Writing to the USB stick is slow"; continue; `dirty` makes the next start verify |
| power cut, `kill -9` | `dirty`, leftovers in `stage` and `trash` | `recover` at the next start |
| LuxMenu restarts | none needed | serve continues; state lives in `/run` |
| luxcdb crashes | pid gone without a done file | "Install stopped: Retry"; `recover` on the next start |
| downloaded game fails or runs out of memory | new lines in `/run/luxmenu-app.log` (LuxMenu notes the offset at launch): "memory guard", "Runtime error from mod", "Could not find or load game" | one-line message plus "Mark as not working"; a guard exit sets `oom` |
| world whose game is missing | scan | grey row, "Game missing: Get it" |

## 14. Security

**Transport.**

- Peer and host verification against the Mozilla roots.
- Two allowed hosts, HTTPS only, including every redirect; ChaCha20 suites.
- No proxies (compiled out); busybox TLS is never used: it checks no certificates.
- The unauthenticated HTTP-Date sync is used only when the clock is before the build time. It only
  moves the clock forward, and only to a date at most two years after the build time. Residual risk:
  someone on the open Wi-Fi could set a wrong time within that window, which matters only together
  with a stolen key of an older ContentDB certificate.
  It is the same trust as `40-time.sh`.

**Integrity.** sha256 and size come from the TLS-verified API record, served by a different host than
the CDN that serves the zip. A null sha256 is refused.

**Archives.** The rules of 8.5: no traversal or symlinks by construction (`openat` walk), limits on
entries, ratio and total size, and a 256 MiB free-space reserve on the root file system.

**Where content can go.**

- Only `user/{games,mods,textures,pcm,worlds}`, `user/cache/luxcdb` and `user/.luxcdb`, all opened
  from fixed root directory fds.
- luxcdb never writes `secure.*` keys.
- A game folder cannot shadow a built-in id.

**Untrusted input to our own parsers.**

- JSON from ContentDB, which carries authors' strings.
- zip, PNG and (P3) Ogg.
- `world.mt`, `map_meta.txt` and `.conf` files: game Lua may rewrite anything inside its world
  folder, so luxcdb and LuxMenu parse them with caps (line ≤ 4 KB, file ≤ 64 KB) and validate keys,
  for example `luxcdb_game_key` against `^[A-Za-z0-9_-]+/[a-z0-9_]+$`.

All of these are fuzzed on the host.

**What Luanti's mod sandbox covers** (5.18, `LT/src/script/cpp_api/s_security.cpp`). Downloaded Lua
runs in a whitelisted environment:

- no `os.execute` or `io.popen`;
- no native modules and no FFI (`require` is replaced; `jit` keeps only its arch, os and version
  fields and flush/on/off/opt/status);
- no bytecode loading;
- `io.open`, `os.remove` and `os.rename` are path-checked:
  - read-only: builtin, the game folder and the mod folders;
  - read-write: only the current world (not its `worldmods/`, `game/` or `.git`) and the global
    mod data path;
  - the settings file: neither;
- no HTTP: `request_http_api` returns nil (our stub; there is no cURL);
- no insecure environment: `secure.trusted_mods` and `secure.http_mods` stay empty, and 5.18 can
  drop the sandbox only with `--insecure-no-sandbox`, which nothing passes.

**What it does not cover:**

- memory and CPU exhaustion. luxanti's memory guard and `oom_score_adj 500` handle memory; a busy
  loop hangs the game until EXIT GAME or a hold on PS.
- filling the stick through world data or mod storage: there is no quota.
- engine bugs reachable from the Lua API, and LuaJIT or JIT bugs.
- the media parsers applied to downloaded files: libpng and IrrlichtMt's TGA, B3D, OBJ, X and glTF
  loaders (`LA/sources.mk`). A crafted model or image attacks the engine, and luxanti runs as root.
  Ogg is never decoded at play time (la_sound drops it), which removes one parser.

**Residual risk.** Everything runs as root. Recommended follow-ups: run luxanti and luxcdb as an
unprivileged user (with groups for fb0, input and snd), and add a disk guard to luxanti's
memory-guard thread.

**Privacy.** Requests look like upstream Luanti's; the User-Agent names the build, and downloads carry
`reason=`. No identifiers, no accounts, no new listener.

## 15. Licensing

Our code (luxcdb, the LuxMenu and luxanti changes, the catalogue and census tools) is GPL-2.0-only
with SPDX headers. The luxcdb binary is GPL-2.0-only.

| component | licence | use |
|---|---|---|
| Mbed TLS 4.1.2 with TF-PSA-Crypto | Apache-2.0 OR GPL-2.0-or-later, used under **GPL-2.0-or-later** | static in luxcdb |
| ‣ Everest driver (`drivers/everest`, HACL X25519) | **Apache-2.0 only** | must stay off; `licence-check` fails on `Hacl_` symbols |
| ‣ p256-m | Apache-2.0 OR GPL-2.0-or-later in 4.1.2 | allowed; off unless measured faster |
| curl 8.23.0 | curl (MIT-style) | static in luxcdb |
| jsmn | MIT | header in luxcdb |
| zlib, libpng | Zlib, libpng-2.0 | static in luxcdb (already in luxanti) |
| Tremor, libogg (P3) | BSD-3-Clause | static in luxcdb |
| CA bundle | MPL-2.0 data | separate file, fetched by script, not linked |
| Luanti 5.18 | LGPL-2.1-or-later | patch 0007 (builtin Lua) added to the existing six |
| ContentDB packages | their own licences, shown on Details | downloaded by the user for own use. Local changes (image cap, PCM) are never redistributed. Nothing from ContentDB goes into the image or the repository; the test corpus is fetched by script (pinned ids + sha256). |

**Excluded:** OpenSSL 3 (Apache-2.0 only), wolfSSL ≥ 5.8 (GPLv3), BearSSL (TLS 1.2 only, dropped
by curl), libzip (not needed).

**Pre-existing, fixed as task L** (a separate commit, not part of the feature):

- `LT/lib/sha256/sha256.c` and `my_sha256.h` carry the OpenSSL and SSLeay licences, with the
  advertising clause and "cannot … be put under another distribution licence [including the GNU
  Public Licence]". That is incompatible with a GPL-2.0-only binary.
- It is compiled into luxanti today (`LA/sources.mk:358`) for `util/hashing.cpp` and `util/srp.cpp`.
- Fix:
  - `LA/la_sha256.c` and `LA/compat/my_sha256.h` provide the same API (`SHA256_CTX`,
    `my_SHA256_Init/Update/Final`, `my_SHA256`, `my_SHA256_Transform`, `SHA256_DIGEST_LENGTH`) on
    our own GPL SHA-256 (as in `luxremote`/`luxcast`);
  - `sources.mk` drops the file, and `INC_LT` drops `-I$(LT)/lib/sha256`.
- Tests: FIPS 180 vectors, a singleplayer SRP login, and no builtin-hash warnings.

**Publishing.**

- `oss/linux/manifest.txt` gets `copy luxmips/src/luxcdb luxmips/src/luxcdb` and excludes for
  `luxmips/src/luxcdb/build/*`, `luxcdb` and `luxcdb-host`.
- `oss/linux/THIRD_PARTY.md` gets rows for Mbed TLS and the CA bundle, and luxcdb is added to the
  existing curl, jsmn and Tremor/libogg rows. The Luanti row says 7 patches.

## 16. Changes to luxanti and LuxMenu (complete), and coordination

### luxanti

1. **`patches/0007-builtin-gc-and-http-stub.patch`**, about 8 lines (take the next free number at
   merge time):
   - `builtin/init.lua`, before the INIT dispatch: `collectgarbage("setpause", 110)` and
     `collectgarbage("setstepmul", 300)`. These are `luxanti_tune`'s values, now in every Lua
     environment (game, async, mapgen, menu). That covers downloaded games and Minetest Classic's
     mapgen environment, whose noise buffers wait for the GC (x86 RSS 20 → 78 MB in Study C).
   - `builtin/game/misc.lua`: `if not core.request_http_api then function
     core.request_http_api() return nil end end`. nil is the documented answer for an untrusted
     mod. With it Asuna, Dreambuilder, Skyblock: Zero, Nonsensical Skyblock and Mogue load
     (Study C).
2. **`Makefile`.**
   - `build/mips/gen/builtin_files.cpp` also depends on `build/patched.stamp` and
     `$(LT)/builtin/init.lua`, so the table matches the patched files.
   - `dist` runs `$(MAKE) -C ../luxcdb` and adds `usr/local/bin/luxcdb` and
     `usr/share/luxcdb/{catalog.tsv,cacert.pem}`.
3. **`luxanti-run`**, before the `exec` (busybox has `flock` and `timeout`; the lock stays on the open
   file that `exec` hands to luxanti):

   ```sh
   mkdir -p "$data/.luxcdb"
   exec 9>>"$data/.luxcdb/lock"
   timeout 5 flock -s 9 || { echo "luxanti-run: content update in progress" >&2; exit 75; }
   ```

   LuxMenu shows exit code 75 as "Wait: a download is being installed". Everything else stays as
   today: `world`, `LUXANTI_WORLD`, `LUXANTI_GAME`, `oom_score_adj`.
4. **P3:** `la_sound.cpp` content-key lookup, about 25 lines.
5. **L:** `la_sha256.c`, `compat/my_sha256.h`, `sources.mk`, `INC_LT`.

**Unchanged:**

- `USE_CURL 0` and `compat/zip.h`;
- the renderer (`la_driver.cpp`, patches 0003 and 0006);
- `la_input.cpp`, `la_device.cpp`, `la_fb.cpp`, `la_settings.cpp`, `la_bench.cpp`;
- all other Luanti C++;
- the one-click command line.

### LuxMenu

- `games.h` and `games.c`: the category, world entries, action rows and Exec lines.
- `ui.c`: hand-over hooks, 4 export wrappers, edit modes.
- `input_dev.c`: △ → `K_PLAY`.
- New files: `luanti.c` and `luanti_ui.c`.
- Tests: `make check-luanti check-luanti-mips`.
- LuxMenu's other screens, its supervisor role and its `front` and `ctl` files are untouched.

### Coordination

- **Performance study** (profiling luxanti; may change the renderer later).
  - This design does not touch the renderer.
  - Patch 0007 changes when GC tuning takes effect: in every Lua environment and before mods load.
    Tell the study before merging and re-run `make qemu-bench`.
- **Gamepad work.** `LA/la_input.cpp` and the luxpadmap work were changing at the same time.
  This design leaves `la_input.cpp` alone. The 2-line change in LuxMenu's `input_dev.c`
  (which also uses `luxpadmap.h`) has to be coordinated with that work.
- **Shattered Pixel Dungeon and bootloader work:** no overlap.
- **Device sessions:** the device lock and `scripts/vf320sh.py` only. No reboot without
  asking first.

## 17. Test plan

### 17.1 Host (`make -C luxmips/src/luxcdb check`)

These run on an x86 build of the same sources and the same pinned libraries.

**JSON.** Recorded API answers: games, texture packs, mods, release record, dependencies, updates,
package details. Malformed input: truncation, nesting deeper than 64, huge numbers, bad escapes,
lone surrogates, invalid UTF-8. Pass: no crash, correct values.

**Zip, hostile corpus** from `test/mkzips.py`. Each case must be rejected with the expected reason and
leave nothing outside the stage:

- `../`, absolute paths, backslashes, NUL and control characters;
- symlink and device entries (skipped);
- encryption; zip64 EOCD and zip64 locator; methods 12, 14, 93 and 99;
- a CRC mismatch, a truncated central directory, a central-directory offset past the end;
- a local name different from the central directory's;
- duplicate names, a file/directory clash;
- a ratio bomb, a total-size bomb, 70k entries, depth 17, a 256-byte component.

**Network.** `test/mirror.py` (Python run with `-I`; `http.server` + `ssl`; a test CA generated per
run) serves recorded API answers and zips. `luxcdb-host` built with `-DLUXCDB_TEST` honours
`LUXCDB_BASE`, `LUXCDB_CDN` and `LUXCDB_CAFILE`; the production binary has no overrides. Cases:

- gzip JSON, chunked bodies, keep-alive reuse;
- an allowed redirect, a redirect to another host, a redirect to `http:`, more than 3 redirects;
- 206 resume, a 200 answer to a Range request, 416;
- a slow drip (low-speed abort, then resume), a connection closed mid-body, a Content-Length larger
  or smaller than the body, oversized JSON;
- a wrong hostname, an expired leaf, an unknown CA;
- a ChaCha-only server, and an AES-only server through `openssl s_server -ciphersuites
  TLS_AES_128_GCM_SHA256` (the fallback);
- a null sha256 (refused); an sha256 mismatch (one retry, then `hash`).

**Install.**

- The type matrix: game, mod, modpack, texture pack; at the top level or in a single subfolder; the
  wrong type.
- `.conf` metadata equal to golden files made by upstream's `contentdb.lua` code run in host LuaJIT
  on the same input.
- The manifest.
- `LUXCDB_CRASH_AT=<step>` (test build) at every step of 8.4, then `recover`: the invariant holds
  and nothing is left over.
- An update through EXCHANGE; removal; a conflict with a built-in id.
- `ENOSPC` with the user path on a small tmpfs (`unshare -Urm`).

**Worlds.**

- `world.mt` equals what x86 Luanti 5.18 writes for the same game, minus `luxcdb_game_key`.
- The map generator rule table.
- `map_meta.txt` is accepted: the host Luanti server starts with the chosen map generator and a
  non-zero random seed, and two new worlds get different seeds.
- Folder names from Cyrillic titles.
- The `minetest.conf` edit keeps every other line byte for byte.

**Fixes.**

- The image cap on RGBA, palette, grey, 16-bit, interlaced and frame-strip PNGs: dimensions, and the
  premultiplied box filter against a reference.
- GUI halving.
- P3: Tremor output against ffmpeg's within a small RMS error; key names equal to la_sound's.

**Fuzzing** (libFuzzer: at least 1 h per target before a release, 10 min in `check-fuzz-quick`): the
JSON reader, the central-directory walker and extractor (into a tmpfs stage), the `.conf` parser
and the PNG cap.

**Licences:** `licence-check` and the SPDX headers (`spdx-check` also in an exported tree without
git, and on `luxanti-run`).

**Review findings of 2026-11-23** (`run_tests.py --only harden`): the interlaced 32768 px PNG bomb and
the other image limits, the pixel budget, Pause during the fixing, a 206 from the wrong offset,
recovery that keeps a hand-copied game, an old-format `dirty` line and another release's tree, a
damaged new tree still trashed, a 9 MB manifest verified, the 4 MiB cap on names, and (under qemu)
the heap peak of an install with a 3.1 MB manifest (0.36 MB).

### 17.2 qemu-mipsel (`make check-mips`, `qemu-mipsel -cpu 24KEc`, no FPU)

- **Unit suite** on the static MIPS binary, plus `check-softfloat` (0 FPU instructions).
- **Against the host mirror:** the games list, 30 thumbnails, NodeCore and Tutorial installs, and a
  synthetic 30 MB zip with 10k entries. Heap peak through `--wrap` accounting ≤ 2.5 MB, and no
  growth with the number of entries.
- **Instruction counts** with Study B's `qcount` plugin (moved to `CD/test/`): list refresh ≤ 0.4 G;
  Tutorial install ≤ 2 G; the ChaCha20 path is used (AES only in the AES-only case).
- **End to end in emulation:**
  1. Install Tutorial from the mirror into a temporary `LUANTI_USER_PATH`.
  2. `luxcdb world new --game tutorial`.
  3. Run `LA/build/mips/luxanti.unstripped --world … --go` with `LUXANTI_BENCH=20 LUXANTI_SOUND=0`
     and Study A's stand-in display.

  Pass: the game loads, `debug.txt` has no Lua errors, and the heap matches Study C's estimate
  (Tutorial −1.4 MB against lite, within +1 MB).
- **luxanti regression:**
  - patches 0001–0007 apply; `make check-softfloat`;
  - `make qemu-bench` before and after patch 0007: instructions per frame and heap for Minetest Game
    within noise;
  - no builtin-hash warning in `debug.txt`.
- **Study C's x86 harness** (moved to `CD/census/`), with patch 0007: Asuna, Mogue and Dreambuilder
  load, and Minetest Classic's mapgen-environment RSS stays well below the 20 → 78 MB seen without
  GC tuning.

### 17.3 LuxMenu simulator (`make -C luxmips/src/luxmenu check-luanti check-luanti-mips`)

A stub `luxcdb` (a shell script) writes canned TSV, state and done files and logs every job and argv
it receives. Scripted keys check that:

- Games › Luanti lists the worlds from `worlds.tsv`; OK on a world prints the exact Exec line
  (`LUXANTI_WORLD='…' /usr/local/bin/luxanti-run`), including names with quotes.
- Get games › Recommended › Tutorial › ▶ › Install writes the expected job file; the progress line
  follows the state file; the toast appears; the card's button turns to Play.
- New world…: the values cycle, the name is entered with the on-screen keyboard, and Create & play
  runs `luxcdb world new …` with the right argv, then the Exec line.
- Find with PLAY and the on-screen keyboard filters the list.
- A Too big install and a Remove both need the 2 s hold.
- Downloads: pause and cancel; every error code shows its message (the sim logs each message as
  `luxmenu-sim: say "…"`): `net`, and a 503 as "ContentDB is busy: try later".
- First start after an install (no TSVs): LuxMenu runs `luxcdb scan` and lists the worlds and games.
  When the scan cannot run, the world folders and built-in games are listed as they are. With no game
  at all, Create & play says why.
- The store at rest records the scene at most 4 times in 6 s (`label` lines give the pass count).
- Pointer hover reaches rows and buttons; the IR MENU key still opens Settings; △ acts as PLAY.
- Screenshots pass `--verify`, and every existing `check-*` suite still passes, on the host and for
  MIPS.

### 17.4 Device, end to end, with one lightweight game: Tutorial (`Wuzzy/tutorial`)

Why Tutorial: class A, 6.0 MB zip, singlenode, Δ −1.4 MB against lite, Lua 178 KB, and dev state "as
is", so its release does not move between runs.

**Rules:**

- an OK for the session (ask before anything that could reboot);
- `flock -w 1800 scratchpad/device/screen.lock`;
- all device I/O through `scripts/vf320sh.py` (RULE 1);
- nothing heavy running (`pidof luxcube luxdoom luxplay luxpad luxterm luxanti luxspd`);
- the perf study's thrash guard (stop at MemAvailable < 4 MiB or swap-in > 1500 pages/s for 3
  samples);
- deploy with `scratchpad/luanti-work/tools/sync.py dist` (the luxanti dist, which includes luxcdb),
  and luxmenud with `luxmenu.dat` together.

**Steps:**

0. Once, Study B's calibration command (in the `vf320-contentdb-transport` note): seconds per
   instruction and the Wi-Fi rate.
1. Baseline: Native › Luanti starts `world` exactly as before. Record MemAvailable, pswpin and free
   space.
2. Install through the UI, with the IR remote or scripted keys from a temporary uinput device:
   Games › Luanti › Get games › Recommended › Tutorial › Install.
   - Every 2 s, from a second SSH session using shell builtins only, sample MemAvailable, pswpin,
     luxcdb's VmHWM and VmRSS, `se.sum_exec_runtime` of luxcdb and luxmenud, and
     `/run/luxcdb/state`.
   - Ping the gateway from the laptop throughout.

   **Pass:**
   - the install finishes within 60 s at ≥ 2 Mbit/s, and the log shows the sha256 verified;
   - MemAvailable stays ≥ 8 MiB and swap-in < 200 pages/s;
   - Wi-Fi never drops;
   - LuxMenu's frame misses (`luxmenud -v`) are no worse than at rest;
   - luxcdb's VmHWM ≤ 4 MB, and luxcdb exits ≤ 60 s after the install ends.
3. New world… → Tutorial (map generator: singlenode) → Create & play.
   - Tutorial runs; `session.py --bench 40` on that world records heap and fps.
   - EXIT GAME from the system panel returns to LuxMenu.
   - The world is listed and is in Recent; Home's PLAY resumes it.
4. Robustness:
   1. `kill -STOP` luxcdb for 40 s during the download, then `-CONT`: low-speed abort, Range resume,
      verification passes.
   2. `kill -9` during the download: LuxMenu shows "stopped: Retry", and the download resumes.
   3. A test build with `LUXCDB_CRASH_AT=swap`, then a restart: `recover` leaves the old or the new
      Tutorial complete.
   4. Launch another app mid-download: luxcdb pauses and exits; back in LuxMenu, it resumes.

   No power-cut test without an explicit OK.
5. Remove Tutorial and keep its world: the world shows "Game missing: Get it". Reinstall from the
   store: the world plays again.
6. Regression: Native › Luanti and the existing `world` are unchanged, LuxMenu's other screens
   behave as before, and the perf study's bench numbers are within noise.

Results go into `CD/README.md` and the memory notes (RULE 4).

### 17.5 Gates before merging

- `make -C luxmips/src/luxanti check-softfloat qemu-bench` (no change beyond noise).
- `make -C luxmips/src/luxcdb check check-mips licence-check`.
- LuxMenu's `check-*` suites, the new ones included.
- `scripts/oss_export.py oss/linux/manifest.txt ../opensource/luxmips --check`.

## 18. Phases and effort

| phase | work | days |
|---|---|---|
| P0 | Move the study tools out of the scratch area, which a cleanup can erase: TLS configs, `qcount.c` and bench sources → `CD/test/`; census scripts and data → `CD/census/` | 0.5 |
| P1 games | deps, build and licence guard 1.0 · curl wrapper (redirects, policy, resume, clock) 1.0 · JSON 0.5 · zip reader and preflight mode 1.5 · install, swap, recover, world ops, scan 2.0 · serve (queue, lanes, pause, guards, write-behind, thumbnails, details, preflight, catalogue merge) 2.0 · image cap 1.0 · catalogue tooling and first catalogue 1.0 · patch 0007, Makefile, launcher lock, dist 0.5 · LuxMenu (category, store, card buttons, New world…, Downloads, progress line, on-screen keyboard hooks, △) 4.0 · tests 2.0 · device validation 1.5 | 18.0 |
| P2 | mods (lists, search, dependency resolver and install plan, enabling per world, lite → full switch) 2.0 · texture packs (lists by tag, GUI halving, use/none) 1.0 · updates screen 0.5 · tests 0.5 | 4.0 |
| P3 | Tremor/libogg build 0.5 · decode, resampling, manifests 1.0 · la_sound key lookup 0.5 · tests 0.5 | 2.5 |
| L | `la_sha256.c` replaces the OpenSSL-licensed SHA-256 (separate commit) | 0.5 |
| docs | CD, LA and LM READMEs, THIRD_PARTY, export manifest, memory notes | 0.5 |
| **total** | P1 alone gives downloadable games after about 18.5 days | **≈ 26** |

## 19. Out of scope

- **Luanti's own main menu and in-engine ContentDB browser.** `USE_CURL` stays 0 and `compat/zip.h`
  stays a stub (the zip reader could back it later).
- **Downloads while a game, another app, a cast or the console is in front;** background or
  automatic updates.
- **Multiplayer:** server list, joining servers, remote media, server announcements.
- **The phone and the laptop as content paths:** a store panel in LuxRemote, `lux luanti-get`, and
  `luxcdb import` (the pipeline would support them later).
- **ContentDB extras:** accounts, reviews, ratings, screenshot galleries (one thumbnail per package),
  collections, translated package text.
- **Per-world texture packs:** they are global, as upstream.
- **Trusted or insecure mods:** `secure.http_mods`, FFI (for example Loria),
  `--insecure-no-sandbox`. Never.
- **Fixing downloaded games' code:** class X stays disabled.
- **Hardening follow-ups:** running luxanti or luxcdb as an unprivileged user; a disk quota or disk
  guard for world data (recommended).
- **Measuring every game's fit on the device:** classes come from the catalogue and the local marks.
- **Catalogue updates over the air:** the catalogue ships with the luxanti dist.
- **Russian strings in the store:** the Games hub is English-only today (section 20).
- **Media formats:** JPEG textures (luxanti has no JPEG loader), and any conversion beyond the image
  cap, GUI halving and Ogg → PCM.
- **Installing from zip files** on a USB stick or a media share.
- **A system-wide CA store** (`/etc/ssl`): luxcdb carries its own bundle.
- **Engine versions after 5.18** (protocol 54).

## 20. Open decisions

1. Should **"Too big & broken"** be listed at all? Proposed: its own rail section; Too big installs
   only with a 2 s hold; Broken stays disabled.
2. **Mode for new worlds of downloaded games:** Survival (proposed) or Creative?
3. **Native › Luanti**: keep starting `world` (proposed), or resume the last world played?
4. **Russian strings** in the store?
5. **P3 sound conversion** (install time, plus 44 KB per second of audio on the stick): yes or no?
6. **Content warnings** (gore, horror, …): show everything with labels (proposed)?
7. **DualSense △ = PLAY** everywhere in LuxMenu (proposed)?
