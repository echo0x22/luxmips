# luxsurf: a web browser on the projector (NetSurf 3.11 + a uBO-style ad blocker)

NetSurf's framebuffer frontend, cross-built as one static MIPS32r2 soft-float binary (musl),
drawing straight into `/dev/fb0` and driven by the IR remote, the phone remote and USB keyboards
and mice. Ads are blocked with the default uBlock Origin lists, compiled on the laptop into an
index the browser mmaps.

Status 2026-11-28: builds reproducibly; tested under qemu-user on the laptop (pages, screenshots,
D-pad navigation, instruction counts). **Not yet run on the projector** (it was down that day);
`tools/device-measure.sh` installs and measures it in one locked session.

## Why NetSurf 3.11

- Current release (2023-12); upstream master is active (commits in November 2026) but unreleased.
  The release tarball is one pinned file with every library at matching versions; master fixes can
  be cherry-picked as patches later.
- Forks checked: NeoSurf (CobaltBSD, last push 2024-07, GTK-oriented), visurf (Wayland only,
  stopped), MacSurf (Mac OS 9). None is lighter or better maintained for a Linux framebuffer.
- Firefox was abandoned (docs/linux/FIREFOX_EXPERIMENT_2026-11-28.md: 128 MiB libxul, 3 minutes to a
  page). NetSurf: a 6 MB binary, 18 M instructions to start, ~5 MiB of its own memory on a light page.

## Build

    ./build.sh all       # fetch (sources.lock, sha256) -> deps -> netsurf -> adblock -> dist
    ./build.sh test      # filter lists -> index, tests/run-adb-tests.sh, tests/run-input-test.sh

- `sources.lock`: NetSurf, musl toolchain, zlib, Mbed TLS 4.1.2 (client-only config in `config/`,
  the TLS study's), curl 8.23.0 (HTTP/HTTPS, threaded resolver), libpng, libjpeg-turbo (DSP R2),
  libwebp (DSP R2), expat, FreeType, DejaVu fonts, the Mozilla CA bundle.
- `patches/netsurf-0001-luxsurf.patch` (regenerate with `./build.sh mkpatch` after editing
  `build/src/netsurf-all`), `patches/curl-0001-parse-ca-once.patch`; our own files are copied in:
  `nsfb/vf320.c` (libnsfb surface), `core/` (ad blocker adapter, element hiding, link targets,
  per-site switches), `frontend/lux_nav.c` (remote navigation, control FIFO, timings),
  `adblock/adb.c` (matcher).
- `dist/`: `/usr/local/lib/luxsurf/` (nsfb 6.0 MB, launcher, res/, fonts/ 4 MB, ca-bundle.pem,
  adblock.idx 4.7 MB) and `/usr/share/luxmips/apps/luxsurf.app`. 15 MB in all.

## On the projector

- Display: `/dev/fb0` 1280x720 ARGB, cached mapping, rows bottom-up (upside-down panel). libnsfb
  gets the last row and a negative line length, so every plotter draws the flipped picture in place
  (no back buffer); `update()` writes the touched rows back with one cacheflush. Patched in libnsfb:
  alpha 0xFF in pixels (the layer blends), loops that compared row pointers, the full-width copy.
- Input (menu app, `Remote=no`, `Leave=hold-back`): the menu keeps MENU/INPUT/volume and ends the
  app on BACK held 1 s; the rest reaches the browser.
  - D-pad: focus ring (amber) moves to the nearest link or form field in that direction; nothing
    there: scroll 60 % of a screen (left/right: a page). UP at the top: toolbar (Back, Forward,
    Reload, Home, address, Block, JS, zoom); LEFT/RIGHT choose, OK press, DOWN back to the page.
  - OK: open the link / press the button / put the caret in a text field. BACK: history back (in a
    text field: leave it). PLAY: the address bar (empty; Enter or OK opens or searches DuckDuckGo
    HTML; BACK restores it).
  - Phone remote: its keyboard types (ASCII only: luxremote cannot send Cyrillic yet; the control
    FIFO's `text` command can), its touchpad moves a pointer that clicks normally.
- Control FIFO `/run/luxsurf.ctl`: `open URL`, `key up|down|left|right|ok|back|play`, `text UTF-8`,
  `adblock on|off`, `shot FILE.ppm`, `shot-half FILE.ppm`, `mem`, `quit`.
- Per-site switches in `/root/.luxsurf/sites` (Block off, JS on); cookies in `/root/.luxsurf/`.

## Settings chosen (res/Choices)

- JavaScript off (Duktape built in, on per site with the JS button). Measured on bbc.com/news under
  qemu: with JS 4.1 G instructions to done instead of 1.7 G, 76 fetches / 1.3 MB instead of 24 /
  0.4 MB, +6 MiB of memory; NetSurf's DOM/JS support breaks more than it fixes on modern sites.
- Memory cache 4 MiB (NetSurf gives a quarter to decoded images); no disk cache (writes and reads
  on the stick compete with Wi-Fi: vf320-swap-wifi); 8 fetches, 4 per host; animations off.
- Pictures above ~1.3 MP are decoded at 1/2, 1/4 or 1/8 size (JPEG: scaled IDCT, fast integer DCT,
  plain upsampling; WebP: scaled decode). A 2900x5367 JPEG takes 3.9 MiB instead of 62 MiB.
- Font 14 pt, DejaVu Sans/Serif/Mono with Cyrillic; Accept-Language ru, en.

## Ad blocker

`adblock/compile.py` (laptop) parses uBO/ABP syntax into `adblock.idx`; `adblock/adb.c` matches.

- Lists (lists.lock, licences in LICENCES.md): uBlock filters, Badware, Privacy, Unbreak, Quick
  fixes, EasyList, EasyPrivacy, Peter Lowe, Online Malicious URL Blocklist, RU AdList.
  `tools/update-lists.sh` renews the pins.
- Network filters: `||host^`, `|`, `^`, `*`, `@@`, `$script/image/stylesheet/object/xhr/
  subdocument/document/font/media/websocket/ping/other/all` and negations, `$third-party/1p/3p`,
  `$domain=` (negations, `name.*` entities), `$to=`, `$denyallow=`, `$important`, `$badfilter`,
  `$redirect=` (blocks without the replacement), `$generichide/$elemhide/$specifichide`; hosts
  files. Index: hashed host table (113k `||host^`), uBO-style token buckets (each filter under its
  rarest whole token, with the token's offset so one alignment is tried), per-site table for
  token-less `$domain=` filters, a URL-prefix table for the 111k `||host/path^$document` malware
  entries (consulted for documents only). Versioned header, FNV checksum (checked by the tests and
  with `LUXSURF_ADB_VERIFY=1`), sha256 of the input lists.
- Skipped and counted (build/adblock-report.json): 448 regular expressions, 10988 scriptlets,
  3779 procedural cosmetics, 4035 popup-only, 471 `$redirect-rule`, 295 `$removeparam`, 155 `$csp`,
  239 `$urlskip`, ~3800 selectors libcss cannot parse, and a few others.
- In NetSurf: every fetch passes `hlcache_handle_retrieve`, where the wanted content type and the
  asking page are known; a blocked fetch becomes an empty `data:` URL of the expected kind (a
  blocked page shows a short "blocked" page). Element hiding: after the DOM is complete the page's
  class/id names select the generic selectors filed under them, plus the site's own (minus its
  `#@#` exceptions), as one extra stylesheet.
- Of the 365 generic selectors without a class/id, only the 45 on rare elements (amp-ad, iframe,
  ins...) are kept: all 365 doubled a page's work (measured below).

### Ad blocker costs (qemu-mipsel instruction counts, 74Kc model)

| | |
|---|---|
| matcher, 584 real requests from 5 pages | 49 k instructions/request (~70 µs on the 74Kc); 21 ad URLs: 31 k |
| PSL lookup (libnspsl) | 12 k instructions each: cached (32 hosts) in the adapter |
| index file | 4.7 MB, mmapped read-only with MADV_RANDOM; pages read by 584 requests: 948 KiB |
| element hiding on a heavy page (dailymail, 1.3 MB HTML, local copy) | +2.4 % (45 rare-element selectors); was +121 % with all 365 |
| unit tests | 80 vectors (tests/unit.vectors): block, exception, important, badfilter, domain/entity, party, types, anchors, to/denyallow, document, generichide, cosmetics; 24 real-list vectors |

## Speed work (each measured under qemu with instruction counts)

| Change | Before | After |
|---|---|---|
| curl + Mbed TLS parse the CA bundle once per process, not per connection | bbc.com/news: 7 parses, 2295 M instructions | 1 parse, 1978 M (−14 %); ~256 KiB of heap per open connection less |
| registrable-domain cache | 69 k instructions/request (harness) | adapter: ~24 k less per request |
| drop costly generic selectors | +121 % on a heavy page | +2.4 % |
| scaled picture decoding | 2900x5367 JPEG: 62 MiB bitmap | 3.9 MiB |
| blocking itself (rbc.ru, JS off) | 34 fetches, 2578 M instructions | 11 fetches, 1575 M (−39 %) |

Not done, evaluated: disk cache on the stick (stick reads fight Wi-Fi), the SoC's JPEG engine
(needs a driver and a YCbCr→RGB pass; NetSurf decodes only visible pictures, so the gain is a
fraction of image-heavy pages), the second CPU (MIPS32 R1, no DSP: slower than libjpeg-turbo's
DSP R2 code here; a decode job queue for it is days of work for a small share of page time).

## Laptop tools

- `tools/qemu-page.py URL OUT` one page under qemu: screenshot, timings, fetches, blocked, peak
  guest memory, instruction counts to first paint and done (`lux_mark()` + `build/qcount.so`).
- `tools/qemu-batch.sh DIR name=URL...` pages with and without blocking.
- `tools/qemu-local.sh DIR OUT page.html...` deterministic runs (private network namespace, local
  server, `build/qroot` for fast DNS failure), blocking off/on/element-hiding variants.
- `tools/qemu-keys.sh URL OUT cmds...` drive the remote navigation through the FIFO, screenshots.
- `tests/run-adb-tests.sh`, `tests/mips-bench.sh` matcher tests and MIPS cost;
  `tests/run-input-test.sh` the vf320 surface's input devices (fake evdev devices, unplugging).

## 2026-12-05: all LuxMenu languages

- **Texts:** `lang/<code>.lang` (26 languages, English master; `luxmips/tools/luxi18n.py check lang`),
  installed as `/usr/share/luxmips/lang/luxsurf/<code>.lang` (`./build.sh dist` puts them into
  `dist/usr/share/luxmips`). `frontend/lux_nav.c` reads them through `luxmips/src/luxi18n.h` (copied
  into the NetSurf tree by `build.sh tree`): the keyboard's labels and hints follow the menu's language.
- **Start page:** one template, `res/start.tmpl.html`; `tools/mkstart.py` writes `start.<code>.html` for
  every catalog (and `start.html` = English) at `./build.sh dist`. Arabic is written shaped and in
  visual order (NetSurf has no bidi and no shaping) and the page is mirrored with CSS. The Wikipedia tile
  opens the language's own edition. `luxsurf` picks the page, `accept_language` and fonts by language.
- **Keyboard:** Latin plus a second layout in the menu language's letters (Russian, Ukrainian, Greek,
  Thai Kedmanee, Arabic; Russian for the others); the preview bar shows Arabic shaped.
- **Fonts:** NetSurf has one font file per face and no fallback, so `tools/instance-inter.py` merges Noto
  Sans Thai and Noto Sans Arabic into the Inter faces (+165 KB each; Inter's vertical metrics kept, so
  Latin pages render exactly as before). Chinese, Japanese and Korean need a CJK font as the sans-serif
  face: `luxsurf` uses `fonts/cjk-<code>.otf` (else `cjk.otf`/`cjk.ttc`) when present; none is installed
  by default (a Noto Sans CJK region face is about 16 MB). Arabic web pages other than ours render
  unshaped, left to right (NetSurf limitation).
- **Not translated yet:** the toolbar labels (Home, Block, JS, "Block: N") and the status bar are in
  NetSurf's `gui.c` (the patch); their texts are in the catalogs (`toolbar.*`) and `lux_text()` is ready
  for them. NetSurf's own `Messages` (error pages) stay English.

## 2026-11-28: look, languages, a measurement trap

- **Start page:** a search bar and ten site tiles in the projector menu's Prism palette
  (`res/start.html` English, `res/start.ru.html` Russian). `luxsurf` picks the page and
  `accept_language` from the menu's language (`/var/lib/luxmips/lang`). NetSurf's flex layout
  misplaces heights, so the page uses blocks and inline-blocks only.
- **Font:** Inter (the menu's face) is the sans-serif face. Static Regular and SemiBold are instanced
  from `res/fonts/InterVariable.ttf` by `tools/instance-inter.py` (deterministic output).
- **Browser chrome:** dark toolbar, status bar and scrollbars, an ink-on-dark address field and an
  amber caret (`fbtk.h` colours in `patches/netsurf-0001-luxsurf.patch`).
- **Blocking does not slow pages down.** In fresh processes on the same page (en.m.wikipedia,
  qemu instruction counts) blocking on is 2.83 G instructions and 14 MiB anonymous memory, and
  blocking off is 3.25 G and 17 MiB. `tools/device-measure.sh` loads each page with blocking on
  first and then off in the same browser, so the second load profits from DNS, TLS sessions and
  the memory cache. Compare modes in separate browser runs.
- The 2026-11-28 device run stopped at the third page because the projector's USB Wi-Fi dongle
  hung (network watchdog reports in `/var/log/netwatch/`), not because the browser crashed.
