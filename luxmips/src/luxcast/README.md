# luxcast — screen casting to the projector (2026-11-17)

Laptop (and phone) screens on the VF320 over Wi-Fi with sound: H.264 on the SoC's hardware
decoder, paired and encrypted because the projector sits on an open shared network.

| Piece | Where | What |
|---|---|---|
| `luxcastd` | projector, `/usr/local/bin`, boot drop-in `/etc/lux.d/59-luxcast.sh` (installed 2026-11-17; off: `touch /etc/luxcast.disable`) | the receiver daemon: TCP 7330 (LXC2 casts), UDP 7330 (discovery), HTTP 7380 (phone form for ScreenStream and network video) |
| `scripts/luxcast` | laptop | the one-command sender: KDE screencast portal → x264 → LXC2; Opus sound |
| receiver core `lxrx.[ch]` | linked into luxcastd | H.264 / MJPEG / PCM / AAC / Opus in, picture and sound out, one clock (reusable: Miracast) |
| `lxproto.h` | | the LXC2 protocol (handshake, pairing, records, message types) |
| `lxcrypto.[ch]` | | SHA-256, HMAC, X25519, ChaCha20-Poly1305 (portable C, no FPU) |
| `lxsess.c`, `luxcastd.c` | | per-connection children (cast, pairing, browser page, ScreenStream pull) and the daemon (policy, keys, state file) |
| `lxscreen.c`, `lxui.c`, `lxfont.h` (`mkfont.py`) | | own VT + graphics layer; the PIN / code screens and the info line in the LuxMenu design (Inter 420/620) |
| `lang/*.lang`, `lang/*.lxp` | projector, `/usr/share/luxmips/lang/luxcast/` | the texts of lxui and luxcastd (screens and the phone page) in all 26 LuxMenu languages (`luxi18n.h`, system language from `/var/lib/luxmips/lang`), and per-language glyph packs (CJK, Thai, Arabic, Greek, Vietnamese...) that lxui maps for the current language; `make fonts` regenerates `lxfont.h` and the packs from the catalogs of luxcast, luxyoutube, luxdlna, luxmiracast and luxairplay, `make install` copies both |
| `test/` | laptop | `make test`: crypto vectors, end to end against `luxcastd-sim` (the same daemon with decoder, plane and ALSA simulated), the ScreenStream path against a fake ScreenStream 4.5 server |

## Steps

**Laptop (CachyOS/KDE).** `scripts/luxcast` (needs `python-gobject`, `python-dbus`, `python-cryptography`,
gst-plugins `pipewire`, `x264`, `opus`: all installed). First time: the projector shows a 6-digit PIN,
type it in the terminal; KDE asks which screen to share (tick "Allow ... without asking next time",
then "Share Laptop screen"). From then on `luxcast` starts casting and returns to the shell;
`luxcast --stop` stops, `luxcast --status` shows fps, latency and bitrate, `luxcast --fg` stays in the
foreground with a live line. It never sends more than the panel's 1280x720 (the picture keeps its
aspect: 1152x720 for this laptop's 16:10 screen) and aims for 60 fps. Other options: `luxcast IP` (if discovery broadcasts are blocked),
`--source test` (clock + ticks test picture), `--source FILE`, `--fps 30`, `--bitrate KBPS` (upper
limit; the sender follows the link below it), `--no-audio`. On the projector: hold BACK 1 s to stop,
a short BACK or any key shows the info line, OK toggles a statistics overlay.

**Android through the laptop.** With the tablet's display on, run
`scripts/luxcast luxmips.local --android SERIAL --fg --fps 30` on the laptop. Use
the serial from `adb devices`. This requires authorized ADB, a local ADB server, scrcpy
4.x or 5.x with its matching server, and GStreamer with the H.264 decoder and
`imagefreeze` elements. Set `SCRCPY_SERVER_PATH`
if the server file is outside `/usr/share/scrcpy`. Playback audio requires Android 13
or newer and an app that allows playback capture. Sound also plays on the tablet.
Use `--no-audio` for picture only. The laptop opens separate live video and stereo
audio streams, fits each picture to the projector's canvas, and reports readiness
after the receiver shows a frame. A static screen remains visible while audio is
idle. A paired projector can reconnect by LAN address or mDNS name.
[scrcpy stream protocol](https://github.com/Genymobile/scrcpy/blob/v5.0.1/doc/develop.md#standalone-server) ·
[Android playback audio](https://github.com/Genymobile/scrcpy/blob/v5.0.1/doc/audio.md#duplication)

The Android tablet and the physical VF320 completed a moving-picture and stereo-tone check at 960×544 and 30 fps. The board showed 186 frames, reported zero dropped pictures and consumed 280,928 stereo samples per channel. [Hardware receipt](../../../scratchpad/cast-boot-20261120/relay-fixture-live.log)

**Phone, quick path (ScreenStream, picture only).** Install ScreenStream (Play Store / F-Droid).
Start Local (MJPEG) in ScreenStream. Open Cast on the projector and scan its QR. Enter the address
shown by ScreenStream and its PIN if enabled. The link uses the current LAN address, expires, and
grants one cast. You can also type the URL on the projector, select “Show a code on the projector”
and enter the six digits. Use Left/Right on the Cast screen to set the buffer for the next session.
Stop from the phone page, from ScreenStream, or by holding BACK on the projector for one second.
If the phone stops delivering complete MJPEG pictures, the receiver releases the screen after
ten seconds and accepts a fresh QR session. The first picture has a fifteen-second startup window.

ScreenStream Local 4.4.2 and 4.5 use different PIN dialogs. Enter the PIN shown on the phone
in the same LuxMIPS form for either version. The receiver checks for the 4.4 WebSocket
without sending a PIN. A 4.4 source receives just the PIN proof and returns the session's
stream address. A rejected PIN ends the attempt. A Android tablet shared Android Settings
with the 4.4.2 PIN enabled. The projector reported seven 1280×800 source frames, zero drops
and zero errors in the static screen sample. Stopping returned it to pairing.
[Device test](../../../scratchpad/cast-boot-20261120/ss44-final-trial.log) ·
[Projected picture](../../../scratchpad/cast-boot-20261120/screenstream-wall.mp4)

ScreenStream settings (rule: never more than the panel's 1280x720, aim for 60 fps):
Image → "Image size" fixed 1280 x 720 without stretch (or "Scale" 30 % on a Pixel: 324x720 portrait),
Frame rate → limit 60, JPEG quality 70-80. The projector decodes JPEG in software (~45 ns per pixel):
a portrait 324x720 picture decodes in ~10 ms, a full 1280x720 one in ~27 ms (~35 fps at most).

**Phone, H.264 over Wi-Fi.** Choose **RTSP → Server → H.264** in ScreenStream and start sharing.
From Cast on the projector, scan the QR with the phone and paste the full `rtsp://` address.
The receiver prefers interleaved TCP and also accepts UDP. Select **Play AAC or Opus audio** in the phone form to play a mono or stereo track supplied by the source. The same option applies to HTTP video links. Leaving it unchecked keeps ALSA closed.
On the Android tablet, ScreenStream 4.4.2 can share a single app with sound directly to the projector. Enable **Internal audio** under **Audio settings** and use Android's **Share one app** option. Microphone capture is optional.
The browser confirms playback after the projector displays a frame. A source that offers only
H.265 gets a message to select H.264. A direct HTTP H.264 MP4, MPEG-TS or unencrypted HLS
playlist, or a multipart MJPEG camera URL, works in the same form. The sender and projector
must be able to reach each other. The receiver uses the SoC's H.264 decoder for these inputs.
The Android app's Global (WebRTC) mode still needs a WebRTC receiver and its signaling service.
[ScreenStream modes](https://github.com/dkrivoruchko/ScreenStream#stream-modes)

**Discovery from other apps.** `http://luxmips.local/` opens the phone remote and casting form.
The current IPv4 address also works when the phone cannot resolve a local name. For GNOME
Network Displays, open Apps → Phone & sound → Miracast on the projector.

**Google Cast on an unmodified phone is unsupported on VF320.** LuxMIPS has no Google Cast
device receiver. Google's public receiver SDK runs apps on existing Cast-enabled hardware.
Developer Console registration requires the Cast device's own serial number. Chromium's Open
Screen receiver can be tested with a sender explicitly configured to trust its developer
certificate. Google has a manufacturer contact for companies building Android TV devices.
There is no published device onboarding procedure for this MIPS Linux port in those materials.
[Cast architecture](https://developers.google.com/cast/docs/overview) ·
[Device registration](https://developers.google.com/cast/docs/registration) ·
[Open Screen receiver setup](https://chromium.googlesource.com/openscreen/+/HEAD/cast/docs/USING.md) ·
[Android TV manufacturer enquiries](https://www.android.com/gms/contact/)

The factory VF320's Screen Cast menu provided Miracast, AirPlay, DLNA and USB phone mirroring.
The factory image contains both “running” and “stopped” templates for `/apps/YouTube`.
Both also occur in the SDK's DLNA web server (`libdlna.a`). The SDK's separate
`libdial.a` and `libiptv-yt.a` contain its YouTube Lounge and media endpoints.
These endpoint strings are absent from the factory image, and the factory cast initializer
at `0x8002d334` has no DIAL init call. Playback through factory DIAL is unverified.
The separate vendor Linux SDK ships MIPS builds of `libdial.so` and
`libiptv-yt.so`. Its saved Linux configuration disables DIAL and IPTV. The optional
service depends on vendor DLNA callbacks and a registered YouTube application.
LuxMIPS uses its own UPnP renderer. YouTube's “Link with TV code” requires a running YouTube
TV app to generate the code. The pairing codes on the LuxMIPS web form are for LuxMIPS.
[Vendor Linux DIAL glue](../../../SDK_variants/hclinux-2024.02.y.2/hclinux/SOURCE/hccast/dlna/hccast_dial_service.c) ·
[YouTube TV pairing](https://support.google.com/youtube/answer/7640706)

The pinned cross-build in `build-avformat.sh` builds libavformat with RTSP and the HTTP media
formats. `build-screenstream-ws.sh` supplies libcurl 8.23.0 and jsmn 1.1.0 for ScreenStream
4.4's WebSocket dialog. Host builds use the installed libavformat, libavcodec, libavutil and
a WebSocket-enabled libcurl through pkg-config. The first build downloads the pinned sources
into the project's third-party cache.
`make test` runs the simulated sender and receiver in a private Linux network namespace.
It needs unprivileged user namespaces, `unshare` and `ip`. A dummy WLAN gives the QR link
a reachable address inside that namespace. The suite opens the advertised URL, tests
ScreenStream recovery and plays H.264/HTTP through the phone form.
`make test-network` runs the networking tests in an existing test network with a LAN address.
`sh test/netns.sh python3 test/test_media.py --rtsp` also tests real TCP-only and UDP-only
GStreamer RTSP servers, stop and reconnect.

## Security (open shared Wi-Fi)

- Nothing reaches the screen without a key made by pairing, and pairing needs a 6-digit PIN that
  only the projector's screen shows (`/run/luxcast.state` too, for the menu). The PIN goes into an
  X25519 EKE (`lxproto.h`): an eavesdropper learns nothing useful, an active attacker gets one guess
  per attempt; 3 wrong PINs end the PIN and block the address for 10 min.
- Every record after the handshake is ChaCha20-Poly1305 with per-direction keys: the stream cannot be
  watched, injected into or hijacked (only cut). Paired clients authenticate with HMAC challenges;
  the key never crosses the network.
- Anti-annoyance: one pairing at a time, at most 6 PIN/code prompts per 10 min, BACK on a PIN screen
  refuses and blocks that address for 30 min, and by default (`pairing=idle`) a prompt only appears
  while the menu or console is in front: never over a game, a video or a running cast.
  `pairing=off` freezes the set of paired devices; `luxcastd --forget-all` drops them all.
- Paired casts may start whenever the screen is idle; a new cast from a paired device replaces the
  running one. A cast never interrupts a full-screen app (it is refused with "busy: doom2 is open").
  AirPlay switched on in the menu (`luxairplay --headless`, sound only) is not such an app: it
  refuses a cast only while a phone is playing through it.
- The ScreenStream path is plain HTTP by design (ScreenStream's MJPEG mode): the start needs a
  one-time 6-digit code from the wall (or the menu's one-time QR link), but the picture travels
  unencrypted and a determined attacker on the same Wi-Fi could watch or tamper with it. Use the
  laptop path or the app for anything private; set a PIN in ScreenStream so others cannot open the
  phone's stream directly.

## Measured (2026-11-17, projector at 1188 MHz, DDR 1200, shared Wi-Fi)

Laptop → projector, `scripts/luxcast` with the `--source test` picture (x264 superfast zerolatency,
Main, 1 reference, no B-frames, 4 slices; Opus 128 kbit/s 10 ms frames), decoded on the SoC:

| Run | fps shown | capture → engine latched (p50 / p95 / max) | stream | notes |
|---|---|---|---|---|
| 40 s, sound on, luxvol fixed (03:00) | **61.0** (2574 frames, 11 dropped) | first 10 s **30-31 / 38 ms**; then the link fell below 1 Mbit/s: 250 ms | 3.8 → 1.0 Mbit/s | **CPU: luxcastd 29 % (all threads), system 30 % busy** |
| 40 s, sound on (02:55) | 59.0 (2457, 6 dropped) | 38 / 52 / 70 ms | 3.7 Mbit/s | luxvol was spinning at 87 % CPU then (another daemon, fixed since) |
| 50 s, sound on, `--bitrate 4000` | **60.5** (2827 frames, 9 dropped) | **31 / 40 / 47 ms** | 3.0 Mbit/s | final estimator (p90 jitter), RTT 4-8 ms |
| 25 s, sound on, `--bitrate 4000` | 60.5 (1494, 7 dropped) | 33 / 40 / 43 ms | 3.6 Mbit/s | |
| 25 s, sound on, first version (peak-decay jitter) | 48 | 120 / 144 / 218 ms | 3.1 Mbit/s | RTT 5-52 ms that minute, 3 % ping loss |
| 20 s, no sound, first version | 46 | 122 / 369 / 1085 ms | 1.7 Mbit/s | same bad minute: TCP stalls |

ScreenStream path on the projector (a ScreenStream 4.5-compatible test server on the laptop sending
60 fps; page → code on the wall → cast → stop from the page): portrait **324x720 at 60 fps**
(luxcastd 47 % CPU), landscape **1280x576 at ~32 fps** (luxcastd 84 % CPU: software JPEG is the
limit; the sender was throttled to what the projector decoded), 0 decode errors. So: phone held
upright 60 fps; a rotated full-width phone picture ~30 fps (the H.264 app would do 60).

- "capture → latched" = sender's capture timestamp to the moment the display engine fetched the
  frame (projector clock mapped to the laptop's by the PING/PONG minimum-RTT offset). Glass to glass
  adds the scan-out (0-16.7 ms, ~8 on average) and, for real screen capture, KWin → PipeWire
  (about one refresh at 120 Hz): **~50 ms glass to glass estimated** on a calm network. A camera check
  (photo of a millisecond clock on the laptop next to its projection) is still to do.
- Hardware decode 5.3-6.3 ms per 720p frame. Network: raw TCP to the projector 6-9 Mbit/s, RTT 4-50 ms
  depending on the minute; the shared network AP sometimes NATs client-to-client traffic (the projector then
  sees the access point’s address for every client) and blocks broadcasts (discovery falls back to the last address).
- Laptop side: 3840x2400 capture scaled to 1152x720 + x264: ~6.5 ms per frame, ~0.7 core at 60 fps.
- What the buffer does: the projector shows each frame at pts + base + L, L = 90th percentile of the
  last 2 s of arrival jitter (+4 ms), at least 30 ms with sound (ALSA ring + scheduling). A first
  version held the decaying *peak* instead: one TCP retransmission stall kept every frame 100+ ms late
  for seconds (row 3). The sender drops frames before x264 when more than 4 are unacknowledged or the
  oldest is 120 ms old, and lowers x264's bitrate by 25 % when that happens (back up +10 %/s, floor
  600 kbit/s: at 03:00 the link carried only ~1 Mbit/s for half a minute and the old 1.5 Mbit/s floor
  built a standing queue). The adaptive buffer is capped at 150 ms (audio 180 ms): on a bad minute some
  frames come late instead of everything lagging a quarter second.
- CPU on the projector during a 720p60 cast with Opus sound: luxcastd 29 % of the CPU (all threads:
  network + ChaCha20, Opus decode, ALSA, presenter and decoder polling), system 30 % busy; the
  hardware decode itself is 5.3-6.3 ms per frame.

## Receiver core API (`lxrx.h`) — for the Miracast sink and anything else

```c
struct lxrx_opts o;  lxrx_opts_default(&o);        /* latency -1 = adaptive, sync = 1 */
o.event = cb; o.event_arg = me; o.label = "Pixel 9 · Miracast";
struct lxrx *r = lxrx_open(&o);                     /* maps /dev/mem, takes /run/lxrx.lock; no screen yet */
lxrx_video_start(r, LXRX_H264, 1280, 720);          /* takes the screen (own VT; the menu lets go) */
lxrx_audio_start(r, LXRX_PCM_S16BE, 48000, 2, NULL, 0);  /* or LXRX_AAC + AudioSpecificConfig (none = ADTS), LXRX_OPUS */
for each access unit:  lxrx_video_frame(r, annexb, len, pts_us, lxrx_now_us());
for each audio packet: lxrx_audio_frame(r, data, len, pts_us, lxrx_now_us());
lxrx_stats(r, &st);                                 /* fps, latency, jitter, decode time, drops */
lxrx_close(r);                                      /* audio off, plane off, screen back to the menu */
```

- Video: one Annex-B access unit per call (SPS/PPS before IDRs; any number of slices; B-frames work
  but add reorder delay; keep heights a multiple of 16: the decoder's flip turns bottom padding into
  top rows). Up to 1920x1080 if the stream uses <= 3 reference frames (flipped copies must fit
  16 MiB). Calls return at once: AUs wait in a compressed jitter buffer and are decoded ~14 ms before
  they are due. `LXRX_MJPEG`: one JPEG per call, any size, shown at once (no jitter buffer).
- Audio: AAC and Opus are decoded by the second CPU when its firmware has the audio kernels
  (`clean_dev/linux_modern/vfrt`, 1.6 ms round trip per Opus packet; any failure falls back to the
  decoders here, `VFRT_AUDIO=0` forces that); PCM and the fallback decode in lxrx's audio thread,
  resampled to 48 kHz stereo if needed, written straight to snd-vf320 (vf-play's ALSA set-up and
  AC6955F routing, 21 ms ring, system volume untouched). `LXRX_NULL_AUDIO=1` (environment of
  luxcastd): no ALSA at all, a real-time sink (silent tests).
- Timestamps: microseconds in the sender's clock, audio and video in the same clock (MPEG-TS PTS
  x 100 / 9 is fine). Playback time = pts + base + latency; base = smallest (arrival - pts) of the
  last 4 s, latency = 90th percentile of the last 2 s of arrival jitter (+4 ms video; audio at least
  30 ms), the larger of the two streams when `sync` is on. Late frames are shown late, or skipped
  when a newer one is already due; late audio is skipped, early audio waits; small drifts are
  corrected by +-0.8 % resampling.
- Events (from lxrx's threads; keep them short): `LXRX_EV_SHOWN` (pts, time the engine latched it),
  `LXRX_EV_DECODE_ERROR` (ask the sender for an IDR), `LXRX_EV_KEY` (remote; `KEY_STOP` = BACK held
  1 s: end the session), `LXRX_EV_DROPPED`.
- Memory: physical 0x057FF000-0x08000000 (luxplay's window, so one user at a time; it refuses to
  start while luxplay or luxcast-rx runs). MJPEG frames live in the framebuffer memory (graphics
  layer off while MJPEG plays). Threads: decoder, presenter (one flip per refresh), audio (SCHED_FIFO
  20), input/overlay.
- Build: `lxrx.c lxscreen.c lxui.c ../luxterm/qrcodegen.c vfh264.c` with `-DHAVE_AAC -DHAVE_OPUS
  -DHAVE_JPEG` and faad2 (fixed), libopus 1.5.2 (fixed point, `scratchpad/third_party/dl-opus`),
  libjpeg-turbo; see the Makefile. `-DLXRX_SIM` builds a host version (no hardware) for tests.

### H.264 orientation changes

Run `sh test/rotation.sh` from this directory to exercise one continuous Annex-B stream through
720×1280 → 1280×720 → 720×1280. The regression checks decoded pictures, buffer addresses and
simulated scanout geometry across both changes, including parameter sets delivered separately from
the final orientation's IDR.

A headless VF320 board run on 2026-11-26 fed synthetic H.264 through the hardware decoder.
The first portrait sample at roughly one second already recorded one decode error and 23 frames
shown. The error count stayed at one throughout landscape and the return to portrait. Final
counters were 132 submitted, 127 shown, four dropped and one decode error. The failing picture's
macroblock counter read 0 of 3600. On this error `lxrx` resets the video engine, flags the
picture so the presenter skips it, and continues with subsequent access units. The cause of the
initial failure is undetermined. Headless counters measure presentation progress in the receiver.
[Board log](../../../scratchpad/release-followup-20261126/display-rotation/board-render.log)

## Menu integration (`/run/luxcast.state`, `/run/luxcast.ui`)

luxcastd rewrites `/run/luxcast.state` (key=value lines, atomic rename) on every change and once a
second while something happens:

| key | meaning |
|---|---|
| `state` | `waiting` · `pairing` (a PIN is up) · `code` (a phone-browser code is up) · `casting` |
| `name`, `ip`, `port`, `web` | projector name, address, LXC2 port, the phone page URL |
| `qr` | one-time link for the phone page (`http://IP:7380/c/TOKEN`; renewed after use and every 10 min) |
| `pairing`, `paired` | policy (`idle`/`always`/`off`), number of paired devices |
| `pin`, `pin_for`, `pin_ip`, `pin_left` | while pairing: the PIN, who asks, seconds left |
| `code`, `code_ip`, `code_left` | while a browser code is up |
| `client`, `client_ip`, `kind`, `since` | while casting: device name, address, `laptop`/`phone`/`screenstream`, start (unix time) |
| `fps`, `latency_ms`, `jitter_ms`, `kbps`, `video`, `shown`, `dropped`, `errors`, `audio_ms` | live statistics while casting |
| `error` | the last refusal or failure, for 30 s (e.g. `cast from x refused: doom2 is open on the projector`) |

Menu side (suggested for the Cast screen; the menu is a separate program):
- **waiting:** "Ready" with the name; "Laptop: run `luxcast`" and the address; a QR card of `qr`
  ("Phone with ScreenStream: scan, or open `web`"), paired count, the last `error` if any.
- **pairing / code:** the 6 digits big (grouped 3+3), `pin_for` / `code_ip`, a countdown from
  `pin_left` / `code_left`, "BACK refuses". While the Cast screen shows them, the menu should write
  its pid to `/run/luxcast.ui` and touch it every second: luxcastd then does not take the screen
  for its own PIN screen (it still does whenever the menu is elsewhere or not running).
  BACK on the remote in the menu should refuse: there is no command for that yet; until then the
  menu can just go back (the PIN expires after 2 minutes).
- **casting:** luxcastd owns the screen (own VT; the menu gets its release signal as with any app)
  and shows the picture with its own info line. When the cast ends the menu gets the screen back;
  the Cast screen can show "Last: `client`, `fps` fps, `latency_ms` ms" from the final state.
- Home's Cast tile can show a small dot while `state=casting`.

## Native Android sender

The [LuxCast companion](../../android/luxcast/) uses Android 13+ MediaProjection and MediaCodec to send H.264 with stereo playback-capture PCM at 48 kHz. Android's capture consent and the source app's playback-capture policy apply. The [Java transport](../../android/luxcast/src/org/luxmips/cast/Lxc2Client.java) implements the same LXC2 wire format as the laptop. It requests the receiver’s advertised IPv4 address over UDP, accepts addresses on a directly attached subnet, and pairs using the PIN shown on the projector. When an older receiver answers, the companion also queries the `luxmips.local` mDNS A record and confirms the receiver ID by sending LXC2 discovery directly to that address. This supports Wi-Fi gateways that rewrite the source address of broadcast replies. Subsequent sessions authenticate the saved receiver ID. It uses the platform XDH, HMAC-SHA256 and ChaCha20-Poly1305 providers.

The [wire test](../../android/luxcast/test/wire.sh) runs a Java sender against the existing C receiver in a private Linux network namespace. It checks discovery, the selected receiver identity, refusal of an incorrect PIN, pairing, reconnection through a different hostname, presentation feedback from 720p H.264 frames and a positive receiver PCM queue. The simulated display and audio sink run on the host. Capture consent and optical/audio output are separate device checks.

## Older path: MJPEG file casting (2026-11-16)

Still works, unchanged, but has no authentication: laptop `scripts/luxcast-mjpeg HOST file-or-url [--hq] [--raw] [--no-audio]`
(ffmpeg + numpy), projector `luxcastd-mjpeg &` (shell wrapper around `nc`, `luxcast-rx`, `vf-play`). Build of
`luxcast-rx`: `make luxcast-rx`.

| Port | Payload | Receiver |
|---|---|---|
| 7322 | `LXC1` header, then `u32 length + JPEG` per frame | `luxcast-rx` (libjpeg-turbo, straight to RGB565) |
| 7320 | gzip stream of `LXC1` header + XOR-delta RGB565 frames | `gzip -dc | luxcast-rx` |
| 7321 | raw PCM, 48 kHz stereo S16 | `vf-play -v $LUXCAST_VOLUME -` (default 30) |

How the picture gets to the panel: the receiver switches `/dev/fb0` to the stream's own
size in RGB565 (`FBIOPUT_VSCREENINFO`) and sets the graphics layer's hardware scaler to
stretch it to 1280x720 (`HCFBIOSET_SCALE`, ioctl base 13). Rows are stored bottom-up
(panel is mounted upside down). On exit the 1280x720x32 console mode is restored.

Measured 2026-11-16 on a ~1.2 MB/s Wi-Fi link (raw TCP to the projector), worst-case clip
(Mandelbrot zoom), projector CPU = one 1 GHz 74Kc:

| Mode | Result |
|---|---|
| first version: 320x180 raw, software 4x upscale into the 32-bit framebuffer | 7.7 fps (framebuffer writes ~45 MB/s were the limit) |
| raw delta + hardware scaler, 320x180 | 12 fps, network-bound (0.8 MB/s) |
| MJPEG 640x360 q5 | 24.6 fps, 0.69 MB/s, ~60 % CPU |
| MJPEG 854x480 q6 | 24.7 fps, 0.88 MB/s, CPU saturated |
| MJPEG 1280x720 q9 | 15.6 fps, CPU-bound |

## Video plane path (2026-11-16 night) — current

MJPEG frames no longer go through the graphics layer. `luxcast-rx` decodes each JPEG only to its
YCbCr 4:2:0 planes (`jpeg_read_raw_data`) and writes them in the display engine's tiled layout
into two buffers inside the framebuffer memory; the engine's **video plane** scales them and
converts the colours in hardware, page-flipped at vsync (`vplane.h`, register map from
`docs/linux/reverse/DE_VIDEO_PLANE.md`). The graphics layer is switched off during a cast and
restored afterwards. Confirmed by eye: 720p test pattern correct, right way up, smooth.

Measured at 1188 MHz, 60 fps source, picture only (frames shown by the receiver):

| Size | fps | decode+tiling per frame |
|---|---|---|
| 1280x720 | 30.3 | 26.8 ms |
| 1152x648 | 31.1 | 22 ms |
| 1024x576 | 34 | 16.7 ms |
| 960x544 | 41 | 16 ms |

With sound: `--hd` (1280x720@30) 348 of 360 frames, `--hd30` (1024x576@30) 360 of 360 at JPEG
quality 80. Before the plane path 720p was ~23 fps.

What made the difference (keep these): no CPU colour conversion at all; `pref 30`
(PrepareForStore) on every destination cache line so writes do not read DRAM first; four picture
rows per pass so both halves of a 32-byte line are written together (tiles are 512 bytes apart,
a single row maps to only 16 cache sets and the half-written lines were evicted: 720p took
32.7 ms instead of 16.7 ms like 1024x576); `pref 30` on libjpeg's row buffers too.
Requirements: width a multiple of 16 (height a multiple of 8 for the fast writers), 4:2:0 JPEG;
anything else falls back to the RGB565 path (`LUXCAST_RGB565=1` forces it).

Note for tests: ffmpeg `drawtext` pins the top of the glyph ink, so a `%{n}` counter jumps 2-4 px
depending on its digits — that is the test pattern, not the projector.

## Before the video plane: graphics-layer path (measured 2026-11-16 evening)

The link is not the limit any more (raw TCP to the projector 6.8 MB/s that evening); the
projector's CPU is. End to end, 60 fps source, picture only, sender dropping what the
receiver cannot take:

| Sent size (always stretched to the full 1280x720 screen) | Max fps | ms per frame, decode only |
|---|---|---|
| 640x360 | 57 (source-limited at 60) | 10.8 |
| 854x480 (`--hq`) | 42 | 19 |
| 960x540 (`--hd30`) | 34 | 24 |
| 1024x576 | 30 | ~27 |
| 1280x720 (`--hd`) | 20-22 | 42 |

Those numbers are for the CPU at 1008 MHz. Since the same evening the default is **1188 MHz**
(`docs/linux/OVERCLOCK_2026-11-16.md`): 854x480 47 fps, 960x540 40, 1024x576 35.5, 1152x648 28,
1280x720 23.4. `--hd30` is therefore 1024x576 at 30 fps: with sound 358 of 360 frames at JPEG
quality 70 (at 1008 MHz it was on the edge: 342 of 360, quality 49; 960x540 was the safe size).

The first connection to an idle projector takes up to ~5.5 s (measured after 45 s of silence;
cause not established, Wi-Fi power saving on the projector is the suspect). The sender now
connects before it starts reading the video; earlier that delay silently ate the beginning of
the clip and looked like a cast that "ended early", and with a 5 s timeout it failed outright.
Checked by eye: the hardware-scaler modes show a picture (1024x576 and 1280x720).

Why 1280x720 stops at ~21 fps, and what does not help (do not repeat these):

- Per 720p frame: entropy decode + IDCT ~18 ms, colour conversion to RGB565 ~24 ms, network
  and pipe ~4 ms. Cost is strictly proportional to pixel count (a 160-pixel-wide tile costs
  exactly 1/8 of a full frame), so it is compute, not memory: cache hints
  (`pref 30` on output and on the decoder's row buffers) changed nothing.
- A hand-written DSP ASE r2 converter (four loads and four stores per 2x4 pixels, no lookup
  tables; `scratchpad/third_party/yuv565_dspr2.h`, verified against reference maths under
  `qemu-mipsel -cpu 74Kf`) ran at 41.2 ms versus the library's 41.7 ms: no gain.
- libjpeg-turbo's DSPr2 32-bit output is slower than its RGB565 output (42.6 vs 38.4 ms).
- JPEG quality hardly matters for speed (q30 -> q60: +1 ms).
- The graphics layer has no YUV format (`gma_mode` is 4 bits, RGB and palette modes only).
- The 74Kc simply delivers about 0.5-0.8 instructions per cycle on this kind of code
  (three chained table lookups and a store: 21 ns per pixel).

So true 1280x720 at 30+ needs more than this core: either the second CPU taking part of each
frame (frames split into independent JPEG strips; estimate ~32-35 fps, blocked on the unreliable
SCPU start, see `clean_dev/linux_modern/vfrt/README.md`) or the SoC's video plane / hardware
decoder, for which the vendor SDK ships no driver source (`dis`, `viddec` are binary only).

Benchmarks: `scratchpad/third_party/{jbench2,jbench3,ubench}.c` (stage breakdown, converter
variants, primitive loops).

Build of the receiver: libjpeg-turbo 3.0.4 (static, `-DWITH_SIMD=0 -DWITH_TURBOJPEG=0`) lives in
`scratchpad/third_party/` (source tarball sha256 `99130559…5b76b`);
`mipsel-linux-gcc -O2 -static -I<src>/src -I<build> luxcast-rx.c <build>/libjpeg.a`.

Limits: no authentication (do not leave `luxcastd` running on a shared network), no A/V sync
beyond a fixed `--av-offset`, intra-only video. The real fix is the SoC's hardware H.264 decoder.
