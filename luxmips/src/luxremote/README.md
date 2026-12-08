# LuxRemote: the phone remote (2026-11-17)

A web page the phone opens from a QR code. No app to install; it can be added to the home screen.
It is the IR remote and more: a touch D-pad (tap the edge, or swipe from the middle), OK, BACK,
INPUT, PLAY, MENU, POWER and the system volume; a keyboard that types into whatever has focus;
a touchpad; sending videos (they play at once) and photos (shown on the wall, and saved); the
app list with a "now playing" card (pause, ±10/±60 s, scrub, stop); and a landscape game pad
for DOOM and Minecraft Classic. In all 26 LuxMenu languages: the phone's language when it is one of
them (`navigator.languages`; zh-Hans/zh-Hant/zh-TW/zh-HK, pt-BR/pt-PT, nb/nn/no are mapped), else the
projector's (`"lang"` in the `hello` message and in `/whoami`, read through `../luxi18n.h`), else
English; Apps › Language picks another one. The page's words are `web/lang/<code>.lang` (English is
the master; `python3 ../../tools/luxi18n.py check web/lang`), put into the page by mkweb.py. The
app list carries `"names"` and `"comments"` ({language code: text}, every `Name[xx]`/`Comment[xx]`
of the .app file) next to the older `name`/`name_ru`/`comment`/`comment_ru`; the projector's own
English messages are shown translated by the page. The list can pass 64 KB: such a WebSocket frame
has a 64-bit length.

| Program / file | What |
|---|---|
| `luxremote` | the server: HTTP + WebSocket on port 8320, one process, one `poll()` loop, static mipsel, integer only |
| `kmod/uinput.ko` | `drivers/input/misc/uinput.c` built out of tree: the drm1 kernel has `CONFIG_INPUT_MISC` off |
| `install/59-luxremote.sh` | `/etc/lux.d/59-luxremote.sh`: loads uinput, starts the server (restart on crash, at most 5) |
| `web/index.html` | the page: HTML, CSS and JS in one file, nothing from the Internet (the phone may be offline) |
| `mkweb.py` | builds `web.h`: the page and the manifest (gzip -9), icons drawn here (the lens and the spectrum), Inter 400–650 Latin + Cyrillic as a 33 KB woff2 |
| `test/lrclient.py` | the pairing protocol in Python (tests, latency) |
| `test/wsclient.py` | host test, 80 checks (the laser dot and Center among them): `make test` |
| `test/qrtest.py`, `test/qrref.c` | the page's QR encoder against `../luxterm/qrcodegen.c`, bit for bit (node): `make qr-test` |
| `test/pagetest.py` | the page in headless Chrome, 42 checks (playwright, zbarimg): `make page-test` |
| `test/gyrotest.py`, `test/motionsim.py` | the air mouse and the pad's GYRO against simulated hand motion (DevTools virtual sensors): `make gyro-test` |

```
luxremote --daemon [-p PORT] [-v [-v]] [--max-upload MB]
luxremote --qr [--plain]     the pairing URL as a QR code in text (half blocks; colours when on a terminal)
luxremote --url              the pairing URL
luxremote --rotate           new token: every paired phone must scan again (the daemon is told by SIGHUP)
luxremote --evtest SECONDS   input events with CLOCK_MONOTONIC times (latency checks; not while the menu grabs)
```

## Input: three uinput devices

Every program that reads evdev sees the phone exactly as it sees hardware. Nothing in them
changed.

| Device | Keys | Why |
|---|---|---|
| `LuxRemote remote` | the 13 `rc-vf320` key codes plus explicit Source and Settings; autorepeat 500/125 ms (what rc-core gives the IR remote) | LuxMenu takes "KEY_OK and no KEY_A" as the remote (INPUT brings it back from the console only from a remote); luxcube takes OK/MENU/HOME without letters as the remote; luxdoom, luxplay, luxterm and luxvol read every device |
| `LuxRemote keyboard` | a US PC keyboard (no KEY_OK); autorepeat 250/33 ms | luxcube's keyboard test: A, Z and SPACE; the text console types through the kernel's keyboard handler |
| `LuxRemote touchpad` | REL X/Y, wheel, horizontal wheel, left/right/middle buttons | luxcube's mouse test: REL_X and BTN_LEFT; `/dev/input/mice` too |

Rules that make a phone safe as a remote:
- **Keys are pressed and released as the finger does.** BACK held for 1 s leaves an app, MENU held
  opens a game's system panel, and OK held for 2 s confirms, all as on the IR remote.
- **A key never stays down when the phone goes quiet.** While anything is held, the page sends a
  heartbeat every 400 ms. The server releases a key 1.5 s after its last heartbeat, and releases
  everything when the connection drops. The page also releases everything when it goes to the
  background.
- **Each device accepts only its own codes.** For example, the remote device cannot send KEY_A.
- **Text** (`t …`) becomes key presses on the US layout, at most 6 characters per 8 ms. An evdev
  reader's 64-event buffer never overflows, and the console takes them at once anyway.
  Characters outside the layout (Cyrillic) are not typed. The phone is told which ones and
  shows them. A keyboard tap (`tap k …`) that arrives while text is still queued waits in the
  same queue, so the page's ←, text, → of an edit in the middle of a line stay in that order.
- **Live typing** diffs the text field against what was already typed. Deletions become
  backspaces, edits in the middle become ←…⌫…→ (shells and text fields follow), and the
  phone's autocorrect works the same way. "Line" mode sends a whole line with Enter.

Volume goes straight to the system volume (`../luxvol/luxvol.h`: `luxvol_load`/`luxvol_set`, 31
levels, 25 = 0 dB), not as VOL keys. VOL keys would strafe in DOOM. Every paired phone is told
about a change, including changes made with the IR remote or the menu (the state file is
checked every second while a phone is connected).

## Screen: what the phone starts, it starts like the menu

To show a photo or run an app through the local fallback, the server switches to a free VT in
`KD_GRAPHICS` + `VT_PROCESS`, as LuxMenu and luxtermd do. LuxMenu then gets its release signal,
turns its plane off, releases its grabs and stops drawing. When we are done we switch back and
the menu redraws. The VT pitfall from luxterm is handled: we leave in `VT_PROCESS` and
acknowledge our own release.

- **Apps:** the server runs `/bin/sh -c Exec` in a session of its own (HOME=/root), as the menu
  does. `@console` switches to tty1; `@ambient` belongs to the menu and is not offered. While
  the menu itself has an app open, the phone's launch is refused ("leave it first"); a video the
  menu plays is stopped instead.
- **Video:** LuxRemote starts `luxplay FILE` for MP4, M4V and MOV. The player owns the video
  VT and returns to the previous VT when it exits. LuxRemote supervises its child and stops
  it on Back, Home or Input. The regular app screen must be available before launch.
- **Photo:** the phone decodes and scales the picture itself (any format the phone shows: HEIC,
  EXIF rotation and so on), letterboxed on the Ashen Ember background at 1280×720, and sends RGB
  rows (2.76 MB). They are written straight into the framebuffer, bottom-up, as they arrive, so
  the picture builds up on the wall and no frame-sized buffer exists on the projector. It stays
  up until BACK/OK/INPUT/MENU/Esc on any device, "Take the photo off the wall" on the phone, or
  30 min. The original file is uploaded next and saved.
- **Now playing:** luxplay has no status interface, so the card is an estimate, marked "≈". The
  process is found in `/proc` (ours or the menu's), its age comes from `starttime`, the duration
  from its first log line (ours: its stderr; the menu's: `/run/luxmenu-app.log`), and every
  pause/seek key it can have seen is counted: ours directly, the other input devices read
  without grabbing. Pause = PLAY, seek = LEFT/RIGHT taps 450 ms apart (luxplay takes one seek per
  pass of its loop; a scrub becomes N × 10 s), stop = BACK.

### Photos and videos from iPhone

Open the paired LuxRemote page in Safari, choose **Send**, then **Photo** or **Video**. Safari 17 and later have a built-in HEIC decoder. LuxRemote renders the photo on the phone and transfers the original separately. If the browser cannot open a photo, its upload history reports that the original was saved and suggests JPEG. A failed request to display an otherwise readable photo also appears in that history. When Wi-Fi returns, the next selection gets a fresh upload ticket. [WebKit HEIC support](https://webkit.org/blog/14445/webkit-features-in-safari-17-0/#heic)

For a camera video, use H.264 inside a MOV or MP4. An iPhone's **Settings → Camera → Formats → Most Compatible** setting records new photos as JPEG and videos as H.264. Apple also documents how to convert an existing HEVC clip. The projector player does not decode HEVC. [Apple camera formats](https://support.apple.com/en-us/116944)

On 20 November 2026 the installed daemon on port 8320 served its pairing QR and authenticated WebKit. The generated red/blue PNG matched the framebuffer and both colors appeared in a separate recording of the projected wall. An H.264 MOV sent from the same page presented all 40 frames on the native player with zero drops and decoder errors. Home and its original VT returned after playback. A physical iPhone remains untested. [Production playback](../../../scratchpad/iphone-video-20261120/live-production-media.log) · [Wall recording](../../../scratchpad/cast-boot-20261120/iphone-photo-wall.mp4) · [WebKit disconnect and image tests](../../../scratchpad/iphone-video-20261120/after.log)

## Uploads

- `/root/media/` (the menu's Media lists it: Videos/Photos/Music). Names are cleaned: no path,
  no quote or shell characters, no leading dot, at most 100 bytes (a longer name is shortened
  before its extension, never inside a UTF-8 character), and media extensions only.
  An existing name gets `-2`, `-3`, ….
- Each upload needs a **one-time ticket** asked for over the paired WebSocket. Then
  `POST /upload?k=TICKET` with the raw body. Content-Length must equal the declared size, the
  ticket works once, and it is valid for 60 s.
- Limits: one upload at a time; 40 tickets an hour; 4 GiB a file (`--max-upload`); 256 MiB must
  stay free; 30 s without data aborts. The `.part` file is removed on any failure, and one left
  by a power cut is removed when the server starts.
- Page cache: writeback starts every 4 MiB and written pages are dropped (`sync_file_range` +
  `POSIX_FADV_DONTNEED`), so a 1 GB video does not push the menu or a game into swap.

## Security (the Wi-Fi is open, the page is plain HTTP)

Anyone on Example-WiFi can reach port 8320, and on an open network anyone can read the traffic.
What protects the projector:

1. **The token** (16 random bytes from `getrandom`, base64url, `/var/lib/luxmips/remote.token`,
   0600) reaches the phone only through the QR code on the wall, in the URL's *fragment*
   (`http://IP:8320/#t=TOKEN`). Browsers never send a fragment over the network. The page keeps
   it in `localStorage`; it also stays in the address, so that "Add to Home Screen" carries it.
   No cookie is used: a cookie would go out in clear with every request, and the design keeps
   the token off the air.
2. **The token never crosses the air.** The WebSocket starts with a challenge. The server sends
   a nonce, the phone answers with its own nonce and HMAC-SHA256(token, nonces). The server
   proves itself back, and both sides derive a session key.
3. **Every command** is `SEQ MAC COMMAND`, with MAC = HMAC(session key, "SEQ COMMAND") cut to
   64 bits, and SEQ strictly increasing. Someone listening learns which buttons were pressed,
   but cannot press any, replay any, or learn the token.
4. **Uploads** use one-time tickets that are given only over that channel.
5. **Rate limits:** five wrong answers in 10 minutes block the address for 10 minutes (WebSocket
   and upload both answer 429). At most 6 unpaired WebSockets at once, 16 connections (8 from
   one address: a browser's 6 parallel fetches, its WebSocket and one spare, so one host cannot
   hold every slot), 10 s to pair, 600 messages/s per connection, 8 KiB frames, 8 KiB headers.
6. **Rotating:** `luxremote --rotate` on the projector, or "Unpair all other phones" on the phone
   (held for 1.5 s). The phone that asked gets the new token encrypted with its session key; all
   others are dropped and must scan the new code. `/run/luxremote.url` follows.
7. Page headers: `X-Frame-Options: DENY`, `frame-ancestors 'none'` (no clickjacking from another
   site's frame, where localStorage would hold the token), `nosniff`, `no-referrer`.
8. Every string sent to the phone (app names and comments, file names, what is in front) goes
   out as valid UTF-8, other bytes as `?`: a browser closes a WebSocket on anything else, and a
   file name from a CP1251 stick would otherwise lock every phone out while it plays.
9. The WebSocket is for our own page: an upgrade whose `Origin` is not the `Host` it asked is
   refused (403), so another site open on a phone cannot ask for the code on the wall or get
   that phone's address blocked. Programs that send no `Origin` (`test/lrclient.py`) are not
   affected; they still have to pair.
10. The page notices a projector that vanished without closing the socket: nothing back 14 s
   after a ping, and it drops the socket and reconnects (Connecting, then Offline).
11. A request's head has 10 s from the moment the connection opened, however slowly its bytes
   arrive (a slow-loris client does not keep a slot).

### Pairing that stays (2026-11-23)

`localStorage` is per origin, and the projector's address changes with DHCP: a phone paired at
`http://10.20.89.173:8320` knows nothing at `http://10.20.91.178:8320`. The name origin
(`http://luxmips.local:8320`) is the one that lasts, so everything leads there:

- **`GET /whoami`** answers `{"mdns":"luxmips.local","port":8320}` to anyone (the name is public
  through mDNS anyway; nothing else is told).
- **Opened by address, not paired:** the page asks `/whoami`, tries the name origin (a `no-cors`
  fetch, 2.5 s), and if the projector answers there it goes there, once per tab
  (`sessionStorage`), never from the name itself or from 127.x. The name's storage may hold the
  token already, and then the phone is paired at once. A page that is paired by address stays
  and shows the bar that offers the name with the token.
- **An old token in the address** (a bookmark or home-screen icon from before a rotation) no
  longer costs the good token in storage. The page tries the address's token, then the stored
  one, and clears storage only when the stored token itself is refused. A refused address is
  remembered (`lr.bad`) and tried last from then on. One page load costs at most two of the
  server's five wrong answers; the same old bookmark opened again costs none.
- **Tabs of one browser follow each other:** a tab on the pairing screen takes the token another
  tab stores (the camera usually opens the wall code in a new tab), and a rotation in one tab
  no longer wipes the new token through the other tab's "unpaired".
- **Apps › This phone › Add a phone:** the pairing link as a QR code and as text with a copy
  button, by name or, for a phone that cannot resolve `.local`, by address. The code is made in
  the page from the token it already has (byte mode, versions 1-6, error correction M, mask by
  penalty; about 6 KB of script, 2.2 KB gzipped). The server is not asked and the token is in no
  request.
  It is on the screen only while asked for.
- **Unpair this phone** (held, like the other): this browser forgets the token (storage, the
  address, the socket; other tabs of the same browser too). The token stays valid for the other
  phones, and a bookmark or home-screen icon that still carries `#t=` pairs again when opened.
  **Unpair all other phones** is the one that makes a new token.

What it does not protect against: someone who can *change* traffic on the network (ARP
spoofing) can serve a fake page to a phone that opens it and steal the token from that phone.
Only TLS with a certificate the phone trusts would prevent that; on an open network that is
the remaining risk. The server's proof at least warns the page when an impostor answers
without the token. SHA-256 is in JS because WebCrypto is not available to `http://` pages.

## Home screen (PWA) and look

- **Manifest:** `manifest.webmanifest`, name "LuxMIPS", standalone, background and theme colour
  Ashen Ember `#0c0e10`. Icons at 96–512 px, maskable 192/512 and SVG (the lens and the
  spectrum), plus `apple-touch-icon.png` and `apple-mobile-web-app-capable`.
- **Install card:** shown once as a banner on the Remote tab, and always under Apps › This phone
  until the page runs from the home screen. It gives steps for iOS Safari or Android Chrome
  (from the user agent).
- **What works on plain HTTP:**
  - **iOS:** "Add to Home Screen" opens full screen with its own icon.
  - **Android Chrome:** no `beforeinstallprompt`; "Add to Home screen" makes a shortcut that
    opens in a browser tab. The page says so.
- **Address and shortcuts.** Open `http://luxmips.local/` or the projector's current Wi-Fi
  address and select **Phone remote**. The shortcut retains the address used to open it. The QR
  includes the current IP, port and pairing fragment. The web client uses its current origin.
- **Look:** the menu's wordmark (**lux**mips), the beam entering the lens with a photon every
  6 s, a slow ember drift tinted by the tab's spectrum colour, keycap legends (BACK, INPUT, PLAY,
  MENU), glows on press, haptics. Inter 400–650 is embedded. Motion uses transforms and opacity
  only, and is off with `prefers-reduced-motion`.

## Air mouse: Laser and Pointer (2026-11-23)

The gyro did not work as it should. The cause was one line: the page read
`rotationRate` as (beta, gamma, alpha) = device (x, y, z), the old spec text. Chrome reports alpha,
beta and gamma as the rates about device x, y and z (measured: 1 rad/s about x reads alpha 57.3),
and so do WebKit and the current W3C draft. Read the old way, a turn became a twist and a tilt
became a turn, in every mode and in the pad's GYRO.

- **The attitude** (`web/index.html`, "6-DOF real-orientation gyroscope"): a quaternion integrated
  from `rotationRate` (device x, y, z), pulled toward gravity (Mahony) only while the accelerometer
  reads about 1 g; `DeviceOrientationEvent` checks gravity's sign and stands in when
  `rotationRate` is missing. The gyroscope's bias is learned only while the phone lies still (on a
  table: |ω| < 0.5°/s and |a| steady within 0.05 m/s² for 1.5 s, never during a press; τ 4 s, at
  most 1°/s an axis). It used to follow any rate under 1.8°/s and ate slow aiming.
- **One frame per press, both modes:** the press fixes the phone's natural pointing ray (screen top
  in a remote grip, the back in an upright camera grip; made horizontal) and the world's forward
  and right at that moment. Changing screen orientation while aiming selects the new screen axes
  and keeps the last visible laser position. Within each orientation the ray stays fixed in the
  device frame, so a twist along the line of sight moves nothing (any grip but a phone rolled
  in the hand, where the phone alone cannot know
  the twist axis).
- **Laser** (the default): hold the circle and a red dot appears in the middle of the picture.
  - It follows the phone 1:1 in angle: the picture spans 576°/speed across (36° at the default
    speed 16: a 2 m picture seen from 3 m) and 16:9 high. Past an edge the frame follows the phone,
    so the dot stops on the edge and leaves it as soon as you turn back.
  - The page sends `laser X Y` (0..10000 of the picture) from the `devicemotion` handler when the dot
    moved by 2 or more, and at least every 150 ms while held; `laser off` on release, latch off, a
    mode switch, leaving Air mouse or the Touch tab, and when the page is hidden. A light 1€ filter
    (in picture pixels: 1.5 Hz, 0.01 s/px, 8 Hz) keeps the lag at 5–13 ms and the hand's tremor at
    a quarter.
  - The projector owns the dot: luxremote keeps one owner (the phone that sent the last position),
    turns it off on the owner's `laser off`, when the owner's connection closes, and 0.5 s after its
    last line. It is never an input event: it never clicks and never moves the pointer.
  - **Where it shows:** over the menu (luxremote writes `laser X Y` / `laser off` into
    `/run/luxmenu.ctl`, at most one line per 16 ms, newest first, through one descriptor that stays
    open, without a log line each; the menu draws it on every screen, its photo viewer included)
    and over a photo sent from the phone (`screen.c` draws it into the framebuffer and puts back what
    it covered). Over an app, a video, a cast or HDMI-in it does not show yet; the owner is told
    (`{"t":"laser","where":"menu|photo|none"}`) and the page says so.
- **Pointer** (was "Relative"): hold to move the menu pointer (`m DX DY`); a quick tap clicks. It
  follows the world yaw and pitch rates in the press's frame, with a soft dead zone (0.4°/s
  subtracted, so no step) and a gain that rises with speed: speed × 0.6…1.5 units a degree
  (14–36 menu pixels a degree at 16).
- **Center:** in Pointer mode it sends `center` (luxremote: `pointer center` into the menu's FIFO
  while the menu is in front) and re-zeroes; in Laser mode it puts the dot back in the middle. (It
  used to send `m -1400 -800` then `m 640 360`; when the menu read both at once they merged into one
  move and the pointer ended in the corner.)
- **Enabling motion:** `pointerdown` never waits. Until motion is on the circle reads "Tap to enable
  motion", and `requestPermission` (Chrome 158 has it too; iOS allows it only from a click), the
  listeners and the 950 ms check run from the `click`. That press never starts pointing; a press
  whose finger is still down when the check ends starts then. The pad's GYRO works the same way.
  (A quick first tap used to leave "Aiming…" on with no finger down.) Events per second show next to
  the angles: about 60 in Chrome.
- Motion and orientation permissions are requested on the enabling tap. A granted source can
  operate on its own. Air mouse and the game pad show a site-settings hint when the browser
  reports blocked motion sensors. Changing that setting releases an active gyro control.
  After allowing access, tap again to retry on the same page. Permission without a usable
  sensor sample has a separate message.
  With orientation-only events the phone can go quiet at rest. While held, the page repeats the
  last dot position and releases a game turn when the readings stop. Cancelling a touch or leaving
  the Touch tab discards the pending press. Only the finger that started a hold can finish it.
- **KDE Connect** (Android app + desktop, studied 2026-11-23): its Presenter sends raw body rates
  (`dx = −ωz·s`, `dy = −ωx·s`, no fusion) and the desktop owns a dot that starts in the middle on
  each press, follows the edges and goes away on `stop` or after 500 ms. We took the owned dot, the
  fresh start per press, the edges, the explicit off and the timeout, and kept our attitude (it
  works in every grip; KDE's rates work only with the phone flat).
- **Tests:** `make gyro-test` runs the real page in headless Chrome with DevTools virtual sensors fed
  from `test/motionsim.py` (a simulated hand: grips flat, remote 25°, couch 45°, upright 85°,
  landscape, rolled; tremor, wander, gyro bias and noise, a 0.3 m forearm) against luxremote-host,
  in a network namespace of its own. The quick set (about 4 min) checks the axes (1 rad/s
  about device x, y, z in both modes), the laser's gain (0.95–1.05) and cross terms (±0.05) on a
  circle, a 90° twist in the hand (≤ 1 % of the width; with the hand's tremor and wander ≤ 1.5 %:
  the press makes the aim horizontal while the simulated forearm, the twist's axis, is pitched by
  the wander, ~0.25°, a cone of ~12 px at 90°), lag (flick ≤ 25 ms, circle ≤ 35 ms), tremor
  (≤ 50 % in 4–15 Hz), edges, a 1.2°/s creep (≥ 90 % of the travel), the messages, the first tap,
  the pointer's gain, dead zone and twist leak (≤ 20 units), and the pad's GYRO in Minecraft and
  DOOM. It also tests a live switch through all four screen angles, two fingers, cancellation,
  navigation during permission checks, denied and partial permissions, sparse orientation events,
  and switching back to the touchpad over ordinary HTTP. `GYRO_ARGS=--full` adds every trace in every grip and mode (~15 min). A pose is held with
  zero rate (`Trace.sample(t, rest=True)`): re-sending a moving sample would turn the phone for as
  long as it is held. Measured 2026-11-23:

| Check (simulated hand, Chrome 158) | Before | Now |
|---|---|---|
| 1 rad/s pitch up / turn left / twist, Laser | wrong axes (a turn read as a twist) | dot up 4074–4166 / left 2353–2363 / ≤ 35 units (ideal 4130 / 2330 / 0) |
| Same, Pointer | wrong axes | 204–205 up / 204–205 left / 0 (ideal 206 / 206 / 0) |
| Laser circle, remote grip: how x follows the turn and the tilt; lag | 0.49 of the turn, 0.78 of the tilt | 0.99 and 0.01; 12–13 ms (landscape the same) |
| Laser, 90° twist in the hand | up to 2650 px | 2.1–2.4 px; with tremor and wander 8–12 px |
| Laser lag, fast flick | 56 ms (axes fixed, old filter) | 4–5 ms |
| Tremor 4–15 Hz on the dot | — | 24–26 % of the hand's |
| Slow turn 1.2°/s for 6 s | ≤ 11 % of the travel | 106 % (the simulated bias, not learned in the hand) |
| Pointer twist leak (remote grip) | 239 units (axes fixed) | 0 |
| A 150 ms first tap with motion off | stuck "Aiming…", 97 moves, no click | motion on, nothing moves; then one tap = one click |

## mDNS, UI/a11y & keep-awake (updated 2026-11-22)

- **mDNS pairing & navigation:** `luxremote` now generates its QR / `/run/luxremote.url` with `http://luxmips.local:8320/#t=<token>` (using `gethostname()` + `.local`), sends `mdns`, `ip`, and `port` in the WebSocket `"ok"` payload, and displays a one-tap switch pill (`#mdnsbar`) preserving `#t=token` whenever opened by raw IPv4. The Chrome insecure-origin flag helper automatically includes `http://luxmips.local:8320,http://luxmips.local`.
- **Responsive layout & accessibility:** Removed `user-scalable=no`, adopted `100dvh`, full `safe-area-inset-*` + `scroll-padding-bottom`, centered desktop/tablet shell (`min-width: 720px`), `@media (pointer: fine)` scoped `overscroll-behavior`, `:focus-visible` outlines, `aria-live="polite"` status regions, `role="switch"`, semantic `<button>` controls, `role="dialog" aria-modal="true"` with `#app.inert`, and `prefers-reduced-motion`.
- **Availability** of motion is tested at run time: the API must exist (Chrome removes it from
  insecure pages) and events must arrive within 1 s. Otherwise the page shows the one-time fix with
  copy buttons: `chrome://flags/#unsafely-treat-insecure-origin-as-secure` with the current browser
  origin, then Relaunch. On iOS it says plainly that Safari needs HTTPS.
- **Keep-awake:** Wake Lock where the page counts as secure; otherwise `nosleep.mp4` (2.7 KB,
  2 s black, looped muted, started on the first tap). The server answers HTTP ranges, which
  iOS needs for video.
- **The code on the wall** ("Show the code on the projector" on the pairing screen):
  - An unpaired page sends `showcode`. If nothing is playing, the server draws the QR
    full-screen on its VT: the light card, a beam into the lens, captions pre-rendered by
    mkweb.py from `lang/<code>.lang` for every language (run-length coded, about 300 KB): the line
    in the projector's language, the same in English under it (for any other language), the BACK
    hint. Install `lang/*.lang` to `/usr/share/luxmips/lang/luxremote/` (`make install-lang`):
    luxremote reads the language through them, again at most every 2 s.
  - Limits: at most once per 30 s; gone after 90 s, on any key, or when a phone pairs.
  - Why not a PIN: a 6-digit PIN typed on the phone could be brute-forced offline from a
    recording of the open Wi-Fi. The code on the wall never crosses the network.

## The way out, and apps through the menu (2026-11-17, morning)

Apps could hang in the background with no way out from the phone. Games
(Remote=yes) grab every input device, so neither a long INPUT from the IR remote nor the
phone's keys ever reach the menu.

- **Apps tab:**
  - The phone writes `launch <id>` (the .app basename without ".app") into the menu's FIFO
    `/run/luxmenu.ctl`. The FIFO is opened `O_WRONLY|O_NONBLOCK`; ENXIO is retried 3×30 ms,
    so luxremote never blocks.
  - The menu then starts and supervises the app exactly as from its own screen.
  - LuxRemote owns the photo VT and the fallback app VT when there is no FIFO. Each uploaded video uses luxplay's own VT.
- **What is in front:**
  - `/run/luxmenu.front` (`state=menu|app|console|other`, `name=`, `id=`, `pid=`) goes into
    every phone's state, checked each second while a phone is connected.
  - Without the file, the server guesses from `/proc` (the menu's child) and the active VT.
- **The way out, on every tab:** a chip under the header, "Minecraft Classic · ✕ Close",
  whenever an app, the console, or our own photo/video is in front.
  - **INPUT:** tapped is the normal HOME key; held 0.7 s (a red ring fills, vibration) is
    close plus Home.
  - **Game pad:** "Hold: exit game" in its bar.
- **`close` / `home` on the server:**
  1. Our photo, video or app first.
  2. Else `close` or `home` into the FIFO.
  3. Without the FIFO: in the console, a HOME tap from the remote device; for the menu's app,
     SIGTERM to its process group, only after checking that the menu owns it (ppid = the
     menu, or a session leader), then a HOME tap 1.5 s later for `home`.
  4. With nothing open, the phone is told so.
- **Host tests:** 49 checks, including the FIFO (`launch sleep`, `close`, `home`), the front
  state, and "nothing open".

## What the home menu should show (for luxmenu)

- **Where:** a "Phone" row or screen (Settings, or an entry of its own in Apps › System), not
  permanently on Home: whoever sees the code can pair. Home's status line could show
  "Phone ready".
- **What:** the QR of the single line in `/run/luxremote.url` (mode 0600; the menu runs as root),
  drawn like luxterm's waiting card. Design 6.4: card `#C4BAAA`, modules `#0A0908`, quiet zone
  at least 2 modules. Encode with ECC LOW or MEDIUM and boost on: the URL is 53 bytes, version 3
  (29 modules) at LOW, version 4 at MEDIUM. Under it, the address without the token
  (`IP:8320`) in Mono, and a hint: "Scan with the phone's camera".
- **When it changes:** the file is rewritten (written to a temp file, then renamed) when DHCP moves
  the address (checked every 3 s) or the token is rotated. Re-read on mtime change, like the
  clock. No file means the server is off or there is no network: show "Phone remote is off".
- **Optional:** a "New code (unpair phones)" action in that row runs `luxremote --rotate`.

## Build and install

```sh
cd luxmips/src/luxremote
/usr/bin/make web.h          # after editing web/index.html
/usr/bin/make                # luxremote (mipsel, static) + luxremote-host (laptop: events to stderr)
/usr/bin/make kmod           # kmod/uinput.ko against worktrees/linux-drm (vermagic 7.4.0-rc2-vf320-drm1)
/usr/bin/make test page-test fpu-check   # test and page-test: in a network namespace with a LAN-like address
/usr/bin/make gyro-test      # makes its own namespace
```

The laser dot needs the menu that draws it (`../luxmenu`, `ui_laser_ctl()`, 2026-11-23): install
luxremote and luxmenud together. An older menu takes `laser …` and `pointer center` as unknown lines
and ignores them, so the dot would show only over our own photo.

| From | To | Mode |
|---|---|---|
| `luxremote` | `/usr/local/bin/luxremote` | 755 |
| `kmod/uinput.ko` | `/lib/modules/7.4.0-rc2-vf320-drm1/extra/uinput.ko` | 644 |
| `install/59-luxremote.sh` | `/etc/lux.d/59-luxremote.sh` | 755 |

Off at boot: `touch /etc/luxremote.disable`. Log: `/run/luxremote.log` (truncated at 256 KB; /run
is a 4 MB tmpfs).

## Verified on the projector (2026-11-17, kernel 7.4.0-rc2-vf320-drm1, DDR 1200)

Driven from the laptop with `test/lrclient.py` (the same protocol as the page), with the sound muted.

| Check | Result |
|---|---|
| Boot path `/etc/lux.d/59-luxremote.sh` | uinput loaded, three devices: `LuxRemote remote` (kbd, event2), `keyboard` (kbd, event3), `touchpad` (mouse0, event4); `/run/luxremote.url` 0600 |
| Pairing | the page in headless Chrome (JS SHA-256/HMAC) and the Python client both pair; wrong token denied |
| Menu reacts to the phone's remote | DOWN changes 17 910 framebuffer pixels (the focus moves), UP restores the screen exactly (0 differ) |
| Console from the phone, typing | `launch console.app` → tty1; `echo luxremote-typed-$((6*7)) > /tmp/lrtyped⏎` typed into the root shell → the file says `luxremote-typed-42`; INPUT on the phone's remote → back to the menu (tty2), so the menu takes the device as the remote |
| evdev | `--evtest` saw remote, keyboard and touchpad events (60 mouse moves at 60 Hz, 108 key events) |
| Volume | `vol 12` → `/var/lib/luxmips/volume` = `12 0`; put back to `15 1` (muted) |
| Video | upload with play: saved to `/root/media`, luxplay on our VT (tty3); now playing: duration 20 s from luxplay's log line, position; pause holds the position (3295 ms after 1.5 s), resume + 10 s → 15.2 s; stop → menu in 0.6 s |
| Photo | 2.76 MB of RGB rows in 2.6 s over the shared Wi-Fi; the framebuffer holds them the right way up (centre pixel = the test's `#FFD696`, alpha 255); BACK on the remote device → menu |
| App from the phone | Terminal: our VT, then luxtermd's own (tty4); stop from the phone → menu in 0.5 s (first run found a bug, fixed: the VT given back by luxtermd is now handed on to the menu) |
| Host test | 46 checks (`make test`), ASan + UBSan clean |

Numbers:

| | |
|---|---|
| WebSocket round trip, laptop ↔ projector over Wi-Fi | median 4.7 ms, p90 5.7, max 6.9 (n = 30) |
| Server: command received → event in evdev (same clock, `--evtest`) | median 0.24 ms, max 0.31 (n = 20) |
| So a tap reaches the menu in | ≈ one-way Wi-Fi (~2.5 ms on this laptop; a phone's radio adds its own) + 0.25 ms, then the reader's next frame (menu ≤ 16 ms) |
| Memory | VmRSS 1.2 MB (VmHWM 1.2 MB), VmSize 1.9 MB; binary 1.3 MB static (182 KB of it the page, icons, font) |
| CPU | 60 Hz mouse stream 4.4 %; paired and idle 0.96 % (state checks every second); no phone connected: one poll a second |

Not tested yet (needs a real phone): a real phone's camera on the QR code, touch
feel and haptics, Add to Home Screen on Android/iOS, photo decode of HEIC, a large video over
the phone's Wi-Fi, the game pad inside DOOM and Minecraft Classic, typing with Gboard/iOS
autocorrect.

The laser was checked on the projector's framebuffer on 2026-11-26 using
browser-generated attitude. After a 90° screen rotation, an upward tilt left the old installed
page's dot at (468, 360). On the installed build `5379f13ef10f`, rotating through 90°, 180°,
270° and back to 0° kept the dot at (468, 360). The same upward tilt at each angle moved it to
(468, 153), and releasing the laser cleared the dot. A physical phone's sensor permissions, event rate, latency and gyro bias
still need a hands-on check.
