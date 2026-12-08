# luxmiracast — Miracast (Wi-Fi Display) sink for LuxMIPS (2026-11-17)

The projector as a wireless display for a laptop's own "Cast / Project" function:
Windows Win+K, GNOME Network Displays, other Linux WFD senders. No vendor code.

```
source (laptop)                                   projector
  Wi-Fi Direct  --- P2P PBC / PIN, group ------>  wpa_supplicant #2 on p2p0  (--p2p)
  or MS-MICE    --- mDNS _display._tcp, TCP 7250  luxmiracast (default on)
  RTSP server   <-- sink connects, M1..M7 ------  luxmiracast (RTSP client)
  RTP/MPEG-TS   --- UDP 1028 ------------------>  media.c: reorder -> TS demux
                                                     H.264 -> vfh264 (SoC decoder) -> video plane
                                                     LPCM / AAC (faad2) -> vf-play
```

## Files

| File | Purpose |
|---|---|
| `luxmiracast.c` | main loop: RTSP sink state machine, MICE (TCP 7250), mDNS responder, Wi-Fi Direct control over wpa_supplicant's control socket, DHCP server for the group, screen text (shared `luxcast/lxscreen.c` + `lxui.c`), remote, status file |
| `media.c`, `media.h` | RTP reorder buffer, TS demux (PAT/PMT), PES → access units, vfh264 on the decoder, display ring, IDR requests, audio thread |
| `p2p-guard.sh` | safety net for Wi-Fi Direct experiments (see below) |
| `tools/wfd_source.py` | laptop: minimal WFD *source* (GStreamer, configured like GNOME Network Displays), RTSP M1–M7, MICE start, IDR on request, TEARDOWN trigger, per-frame send log; `--video portal --audio desktop` casts the Wayland desktop (ScreenCast portal picker) with its sound |
| `tools/p2p_peers.py` | laptop: NetworkManager P2P search, prints peers with their WFD device info |
| `tools/p2p_test.py` | laptop: the step-by-step Wi-Fi Direct bring-up on the projector, guard armed |

Build: `make` → `build/luxmiracast` (static mipsel, needs `scratchpad/third_party/dl-faad2`
like luxplay). `make build/luxmiracast-host` builds a laptop binary with memory instead of the
hardware (decoder "finishes" at once) for protocol tests.

## Use

Install `build/luxmiracast` as `/usr/local/bin/luxmiracast`, `miracast.app` as
`/usr/share/luxmips/apps/miracast.app` and `lang/*.lang` into `/usr/share/luxmips/lang/luxmiracast/`
(`make install DESTDIR=...` does all three; the screen texts follow the system language). In LuxMenu choose **Apps → Phone & sound → Miracast**.
In GNOME Network Displays choose **VF320 LuxMIPS**, then press **OK** on the projector.
The menu entry uses the existing Wi-Fi connection. An audio-capable sender plays through
the projector speaker at the current LuxVol level and mute setting. BACK stops the session.
Press BACK again to leave. Wi-Fi Direct discovery is on by default since 29 November;
`--no-p2p` turns it off.
Windows Win+K discovery uses Wi-Fi Direct beacons even when the video later travels over
the LAN. [Microsoft protocol details](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-mice/940d808c-97f8-418e-a8a9-c471dc0d21bb)

Google Cast requires a separate Cast receiver. Chromium's Open Screen test receiver pairs
with a sender explicitly configured to trust its developer certificate. The Android TV
Cast Connect library requires the Cast infrastructure of an Android TV device.
[Open Screen receiver guide](https://chromium.googlesource.com/openscreen.git/+/refs/heads/chromium/8032/cast/docs/USING.md),
[Android TV receiver overview](https://developers.google.com/cast/docs/android_tv_receiver)

```
luxmiracast [--p2p | --no-p2p] [--no-mice] [--name NAME] [--native 720p60|720p30]
            [--video-only | --no-sound] [--volume N] [--connect IP[:PORT]] [--auto-accept] [--log-frames] [-v]
```

It is an app (like luxplay: own screen while it runs, remote not grabbed). Idle screen: device
name, how to connect, address. A source's request shows its name and "OK = allow, BACK = deny"
(30 s timeout = deny); a Wi-Fi Direct source that asks for a PIN gets the PIN on the screen
instead. While casting the graphics layer is transparent over the video plane; BACK stops
(RTSP TEARDOWN). BACK on the idle screen leaves. State for the menu: `/run/luxmiracast.status`
(`state=idle|asking|connecting|playing`, `name=`, `p2p=`, `mice=`, `peer=`, `video=`, `fps=`,
`latency_ms=`, `audio=`, `pcm_frames=`). The PCM counter reports stereo frames written into
the player pipe. The speaker driver reports its separate DMA consumption in
`/proc/asound/card0/vf320`.

## What is advertised (M3 reply)

- `wfd_video_formats`: native **1280x720p60** (the panel); CBP and CHP, level 3.2; CEA 640x480p60,
  720x480p60, 720x576p50, 1280x720p24/25/30/50/60; no VESA / handheld modes, nothing above 720p
  (a larger stream only costs air time, the panel is 1280x720). Sources that ignore this still
  work: GNOME Network Displays always sends 1920x1080p30 (its code falls back to "FullHD" whatever
  the sink says); the decoder does 1080p in ~10 ms and the display copies fit 1920x1088.
- `wfd_audio_codecs: LPCM 00000002 00, AAC 00000001 00` (48 kHz stereo; GNOME sends only AAC).
- `wfd_client_rtp_ports: RTP/AVP/UDP;unicast 1028 0 mode=play`, `wfd_content_protection: none`
  (no HDCP), `wfd_idr_request_capability: 1`; any other WFD R1 / `microsoft_*` query → `none`;
  `wfd2_*` and `intel_*` are left out (R1 sink).
- WFD IE (Wi-Fi Direct): device information 0x0011 (primary sink, session available), RTSP 7236,
  50 Mbit/s.
- MS-MICE for Windows (spec [MS-MICE] v6.0, 2024): Windows does not browse mDNS; it reads a WSC
  vendor extension (0x1049, OUI 00:01:37) in the sink's **Wi-Fi Direct** probe responses /
  beacons: Capability 0x2001 = 0x05 (MICE supported, version 1, no stream encryption, no PIN),
  Host Name 0x2002 (`luxmips`, no dots allowed), IP Address 0x2005 (ASCII, lets the source skip
  name resolution). luxmiracast adds it with `VENDOR_ELEM_ADD` (frames 1–3) when `--p2p` runs, then
  Windows connects to TCP 7250 and sends SOURCE_READY (friendly name UTF-16LE, RTSP port, source
  ID); we connect back to its RTSP port. GNOME Network Displays instead browses `_display._tcp`.
  So Win+K over the LAN still needs Wi-Fi Direct listening for discovery.

## Media path

- RTP reorder buffer: 96 packets, a gap is given up after 45 ms. Loss (sequence gap or TS
  continuity error inside a video PES) drops that frame and every following one until the next IDR
  and sends `SET_PARAMETER wfd_idr_request` (at most every 500 ms while waiting).
- A video PES is one access unit. It is decoded as soon as its last TS packet arrives: the packet
  whose adaptation field carries stuffing (muxers pad only the end of a PES), or the PES length,
  or the next PES start (`--no-early-au`).
- Frames are shown when decoded (WFD CBP/CHP have no B frames, decoding order = display order).
  vfh264's own output queue (which, like the vendor driver, waits for a full DPB = 4–5 frames of
  latency) is only drained. The decoder's scaler writes the flipped copy into a ring of three
  display buffers, so a buffer is never rewritten while the engine scans it out.
- Memory: luxplay's windows (only one of them runs at a time): coefficients 0x057FF000, bitstream
  0x05800000, decoder work 0x05A00000–0x06B00000, display copies 0x06B00000–0x07000000 (Linux owns
  0x07000000–0x08000000 since the 28 November memory layout).
- Audio: LPCM (WFD private stream 1, 4-byte header, big endian) byte-swapped; AAC ADTS through
  faad2 (fixed point) with the luxplay resampler if not 48 kHz; `vf-play -` on an 8 KiB pipe
  (~43 ms). Audio backpressure stays on the audio thread. Session teardown interrupts a
  full speaker pipe and gives the player time to release the companion and PCM.
  `--no-sound` decodes and discards. `--video-only` ignores audio packets.

## Wi-Fi Direct and the RTL8733BU driver

- The ported vendor driver already has P2P and WFD: it registers two wiphys, `phy0`/`wlan0`
  without P2P and `phy1`/`p2p0` with P2P GO/client (`CONFIG_SEL_P2P_IFACE=1`, single-wiphy off
  because `CONFIG_RTW_ANDROID=0`), one channel at a time (`num_different_channels = 1`, no MCC).
  The installed wpa_supplicant 2.9 is built with P2P and Wi-Fi Display. No rebuild needed.
- So luxmiracast starts a **second** wpa_supplicant on `p2p0` only (`/run/luxmiracast/p2p.conf`,
  `p2p_no_group_iface=1`); wlan0's supplicant and config are never touched.
- Listening: `P2P_EXT_LISTEN 250 1500` (250 ms on social channel 6 every 1.5 s) instead of a
  plain listen, which would hold the radio away from wlan0's channel for seconds.
- We become group owner (`go_intent=15`, `freq=` = wlan0's frequency; DFS channels → client only)
  so the group shares wlan0's channel; the source gets 192.168.173.10 from our DHCP server
  (or from wpa_supplicant's EAPOL address assignment); we are 192.168.173.1.
- `p2p-guard.sh [SECONDS] [TARGET]`: ends Wi-Fi Direct when its confirmation file is not touched
  for SECONDS or the gateway does not answer for 20 s; if the link is still down 10 s later it
  restarts wlan0's wpa_supplicant + udhcpc exactly like `/etc/lux.d/20-net.sh`.

## Results (2026-11-17 night, on the projector, shared Wi-Fi, CPU 1188 MHz, `--no-sound`)

Source: `tools/wfd_source.py` on the laptop (GStreamer x264enc zerolatency, mpegtsmux
alignment=7, rtpmp2tpay = the GNOME Network Displays pipeline), test pattern + AAC ticks.
Latency columns from `tools/latency.py` (clock offset from the fastest frame, ping RTT 4.3 ms).

| Run | Result |
|---|---|
| `--connect`, 1280x720p30 CBP 4 Mbit/s + AAC, 25 s | 749 of 749 frames shown, 0 lost, 30.0 fps; decode 4.4 ms; first packet sent → plane flipped median 32.8 ms (p90 50, max 58) |
| `--connect`, **1280x720p60** CBP 8 Mbit/s + AAC, 25 s (native mode since 03:00) | **1496 of 1498 shown, 0 lost, 60.0 fps**; decode 4.9 ms (p90 9.2); sent → flipped median 25.5 ms (p90 29.8, max 38.4); luxmiracast CPU 15.4 % of one core (decoder polled with 200 µs sleeps instead of spinning) |
| MICE `SOURCE_READY`, 1920x1080p30 **High** 8 Mbit/s + AAC, 20 s | 598 of 599 shown, 0 lost, 30.0 fps; decode 10.0 ms; sent → flipped median 38.8 ms (p90 56, max 66); STOP_PROJECTION ends it |
| 2026-12-05, Wi-Fi Direct from a laptop (MT7925 with the wireless-next scan fix, NetworkManager P2P, `tools/wfd_source.py` 1280x720p30 + AAC, 30 s); projector with the 8733bu P2P patch | discovered in ~15 s, OK on the screen, group up in ~6 s; 898 frames sent, 30 fps, 0 lost, latency 27–33 ms, clean TEARDOWN |
| 2026-12-05, Wi-Fi Direct, the laptop screen through the KDE ScreenCast portal (3840x2400 scaled to 1280x720p30) + the desktop's sound (`--video portal --audio desktop`), 60 s | 1797 frames sent, 30 fps, AAC, latency 24–33 ms; 12 packets lost once at the start |
| same, tuned for a desktop: `--fps 60 --bitrate 14000 --gop 600 --profile high --preset veryfast --threads 4 --vbv-ms 120` (an IDR every second made the picture pulse) | 3594 frames / 60 s, 60 fps, 0 lost, latency 19–27 ms |
| MICE without `--auto-accept`, nobody presses OK | question on the screen, denied after 30 s, the source never gets an RTSP connection |
| mDNS | `avahi-browse -r _display._tcp` on the laptop: `VF320 LuxMIPS` → `luxmips.local:7250`, with the projector’s DHCP address and its Wi-Fi Direct MAC in `p2pMAC` |

Where the time goes (720p): network ~3.5 ms; waiting for the frame's last packet median 24 ms
(p90 41) — that is the **sender**: GStreamer's mpegtsmux holds the tail of each frame until the
next data arrives (also with `alignment=0`, also on localhost); decode 4.4 ms (1080p 10 ms); flip
at once, then up to one vsync (16.7 ms). The sink's own share is ~5 ms (720p) / ~10 ms (1080p).
Glass-to-glass (capture + encode on the laptop, panel) was not measured: no camera.

Host build (`luxmiracast-host`) against the same source: RTSP M1–M7, keep-alive, IDR requests
(decoder errors → `wfd_idr_request` every 500 ms → source forces a key frame), TEARDOWN trigger,
MICE start/stop — all as above.

GNOME Network Displays 0.99.0, MICE path (03:26): discovered "VF320 LuxMIPS" over mDNS, SOURCE_READY,
our RTSP M1–M5 against its gst-rtsp-server, it chose 1920x1080p30 ("No resolution found, falling
back to standard FullHD") — then GND itself crashed (SIGSEGV in its portal stream code: the
screen-share portal had returned no stream). The flatpak build crashes even earlier, in its
PulseAudio setup (`Assertion 'c->callback' failed`), so the chaotic-aur build was run unpacked from
the scratchpad. **GND testing is stopped** after a blind keyboard selection in its list chose a
neighbour's Chromecast instead; GND has no option to hide Chromecast /
other sinks. If resumed: its headless daemon's D-Bus `StartStream(uuid)` on the "VF320 LuxMIPS"
MICE entry, with a test-pattern window as the only shared source.

Wi-Fi Direct, step 1 (02:18): a second wpa_supplicant on p2p0 came up and reported P2P_CAPABLE; no
listening yet. About 30 s later traffic **into** the projector stopped for ~90 s (laptop ping/SSH,
the phone remote) while the projector itself still reached the gateway (DHCP renew
02:19:11, guard pings fine), then it came back by itself with the p2p0 supplicant still running.
The guard did not fire because its gateway ping is outbound: it now also requires the laptop's
SSH confirmation every 10 s and ends Wi-Fi Direct after 45 s without it. Cause not known yet
(driver power save / RX with p2p0 up is the suspect).

## Reproducing the Miracast audio check

From this directory, `make check-audio` runs four MS-MICE sessions on an isolated loopback
with a GStreamer test pattern and a 587 Hz stereo AAC tone. The receiver runs with `--no-p2p`
(there is no Wi-Fi Direct interface in the test namespace). It needs Bubblewrap,
Python GObject, GStreamer x264 and libav, and host libfaad. A PCM recorder occupies the
usual vf-play path inside the test namespace. The first and third sessions play to that
recorder. Between them a player stops reading and ignores TERM. The check requires video
during that stall, a return to idle, and working sound on the next connection to the same
receiver. A separate picture-only run verifies the player stays closed. The host and
emulated MIPS 74Kf runs measured 586.5 Hz on both channels. The MIPS run used fixed-point
FAAD2 and simulated video registers.

On the projector, open Miracast from Apps. On the sender run
`python3 tools/wfd_source.py --mice luxmips.local --name VF320-test --duration 10 --tone-hz 587`.
Press OK on the receiver. Check picture, speaker and return to the waiting screen when the
source ends. The generated pattern and tone require no access to the sender's screen or
microphone.

## Installed receiver on 20 November 2026

Both the temporary native executable and the installed Apps → Miracast entry received a
ten-second H.264 1280×720p30 pattern and stereo AAC over infrastructure Wi-Fi. After the
on-screen request received OK, the installed receiver reported 30.9 fps in one sample.
Speaker DMA consumption advanced from 36,224 to 94,880 frames while the source played.
After RTSP teardown the PCM closed, the receiver reached idle and the controller returned
to Home. SHA-256 readback matched the executable and app manifest. The previous pair is
on the active root under `/root/vf320-backups/miracast-audio-20261120/run-2956f510c0d7/`.
[Native and installed receipts](../../../scratchpad/cast-senders-20261120/mira-board2.log) ·
[Sender negotiation and teardown](../../../scratchpad/cast-senders-20261120/mira-2956f510c0d7-install-source.log)

## Not done yet

- **Wi-Fi Direct**: step 1 to be repeated (only while nobody uses the projector), then the listen
  step and a session. Without GND, a session can be driven with NetworkManager's own P2P
  (`nmcli` wifi-p2p connection, `save no`) plus `tools/wfd_source.py` on the group link.
- Stock Windows Win+K and stock Android Miracast casting still need tests. The infrastructure
  check used the project's GStreamer sender. WFD LPCM from a real sender also remains untested.
- The installed AAC trial confirmed progress through speaker DMA. A listening check on this
  Miracast path is still open.
- 1080p: the 8 padding rows of a 1088-line stream end up at the top of the flipped copy (shown,
  and 8 picture rows cut) — same open point as luxplay; a plane start offset is needed.
- No A/V sync beyond "both as soon as possible"; no HDCP, no UIBC; Cyrillic screen text needs
  another font.

## LuxLink as the source (27 November 2026)

The Android companion's protocol code ([LuxLink](../luxlink-android/README.md), run on the laptop
JVM with a synthetic stream) drove the installed receiver: 720p60 Constrained High + AAC over
MS-MICE showed 2400 of 2400 frames, 0 lost, 60.0 fps, `latency_ms` 6–7 (each PES ends its own RTP
datagram and carries its length, so no frame waits for the next one). **WFD LPCM from a real
sender works**: 2400 of 2400 frames with PCM advancing at 48 kHz. The phone's remote can open this
app and press OK for the source (PLAY 1.7 s after the tap). Once tonight the access point rewrote
the source address (MICE came from 10.20.88.1) and the RTSP connect-back failed; a proposed fix
(not installed) is `../luxlink-android/server-patches/luxmiracast-source-ipv4.patch`.
Logs: `scratchpad/luxlink-20261127/`.
