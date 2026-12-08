# AirPlay

On the projector, open **Cast over Wi-Fi → AirPlay**. The AirPlay entry in Apps opens the same LuxMenu screen. Connect the iPhone or iPad to the same local Wi-Fi network.

| To send | On the iPhone | Receiver in the picker |
| --- | --- | --- |
| The live screen | Control Center → Screen Mirroring | LuxMIPS Screen Mirroring |
| An MP4 from an app that supports classic AirPlay video | Use the app’s AirPlay video button | LuxMIPS Video |
| Music | Use the audio output picker in the media controls | LuxMIPS Audio |

The Cast screen shows one four-digit code for all three receivers as soon as it opens. Closing and reopening AirPlay creates a fresh code. For a classic video request, press OK on the projector to allow playback. Screen Mirroring sends H.264 video and supported app audio to the projector (AAC-ELD stereo at 44.1 kHz). Audio sent through the music picker uses the projector sound system. The receivers start when the AirPlay view opens and stop when you leave it. [Apple’s iPhone instructions](https://support.apple.com/en-us/102661)

## Discovery and playback

| Owner | DNS-SD instance | Listener | Publication lifetime |
| --- | --- | --- | --- |
| `luxairplay` and its Shairport child | `<12 hex>@LuxMIPS Audio._raop._tcp.local.` | RTSP TCP 5000 on IPv4, negotiated RTP/timing/control UDP ports from 6001–6010 | After the RTSP listen succeeds and Wi-Fi is available, through foreground exit |
| Video presenter and its `luxairannounce` child | `LuxMIPS Video._airplay._tcp.local.` | Presenter supplies the video listener's IPv4 address and TCP port (7000) | Presenter starts the publisher on the receiver's READY event and sends SIGTERM when that receiver stops |
| Mirroring supervisor | `LuxMIPS Screen Mirroring._airplay._tcp.local.` and its companion `_raop._tcp.local.` instance | TCP 7100 for both services | While the mirror receiver is ready in the Cast view |

On iOS, select **LuxMIPS Audio** in the media controls' AirPlay output picker. Apple documents live Bonjour discovery on the same subnet and recommends forwarding both service types on networks with Bonjour gateways. Shairport classic supplies the RAOP audio service. Apple's public instructions describe the picker and network setup. A physical iPhone test of the music picker is pending. [Apple audio picker](https://support.apple.com/en-us/105068) · [Apple deployment guide](https://support.apple.com/en-gb/guide/deployment/-dep9151c4ace/web) · [Upstream classic TXT generation](https://github.com/mikebrady/shairport-sync/blob/8870d790b63892dbdb58a5f75f335b0a691d4408/bonjour_strings.c)

In isolated packet tests the old tiny backend answered an ordinary browse and sent unsolicited announcements with IP TTL 1. Its query loop discarded QU questions, matched names case-sensitively, joined the default multicast interface and retained its initial address list. Its static TXT advertised `sf=0x4` even with password protection. A successful browse alone could miss these cases. [Upstream tiny mDNS](https://github.com/mikebrady/shairport-sync/blob/8870d790b63892dbdb58a5f75f335b0a691d4408/tinysvcmdns.c) · [Upstream TXT adapter](https://github.com/mikebrady/shairport-sync/blob/8870d790b63892dbdb58a5f75f335b0a691d4408/mdns_tinysvcmdns.c)

The audio and Classic Video publishers embed the static Avahi core library. Each owns its records, listens for multicast DNS on `wlan0` (224.0.0.251 UDP 5353), probes names, and withdraws its records on orderly shutdown. Audio uses Shairport's classic TXT, including `pw=true`, the password bit in `sf`, `ch=2`, `ss=16`, `sr=44100` and `cn=0,1`. The RAOP prefix uses Shairport's name-and-hardware hash with the MAC of `wlan0`. An older installation that used another interface's MAC can appear under a new prefix once. The SRV target `lux-audio-<prefix>.local.` follows the WLAN IPv4 address. The audio launcher passes the password in a mode-0600 configuration file. The menu's mode-0600 state file also contains the password. Both are removed on orderly exit. [DNS-SD records](https://www.rfc-editor.org/rfc/rfc6763.html#section-12) · [QU and legacy query responses](https://www.rfc-editor.org/rfc/rfc6762.html#section-6)

The video launcher's command is `/usr/local/lib/luxairplay/luxairannounce WIFI_IPV4 DEVICE_MAC PORT`. Pass the MAC used by the video receiver as six colon-separated hex octets. The publisher advertises `deviceid=<uppercase MAC>`, `features=0x1`, `model=LuxMIPS1,1`, `srcvers=130.14`, `flags=0x80` and `pw=true`. Its SRV target is `lux-video-<12 hex>.local.`. It publishes the supplied address and exits if the primary WLAN address or interface index changes. The presenter owns the listener, its authentication and READY gating. It should supervise both children, stop the publisher immediately on listener exit, and wait for publisher exit so the goodbye reaches browsers. A new bind and READY are required after an address change. The audio launcher starts only its RAOP service. [Publisher](luxairannounce.c) · [Shared responder](announcement.c)

For LAN diagnosis, browse `_raop._tcp` and `_airplay._tcp` by multicast from a separate client, resolve the instance to SRV/TXT and the SRV target to A, then check the advertised TCP port. On macOS, `dns-sd -B _raop._tcp local.` browses audio and `dns-sd -L '<instance from browse>' _raop._tcp local.` resolves it. Substitute the video type and name after video READY. Multiple local mDNS responders can share multicast queries. A DNS query sent directly to the board's UDP 5353 can reach just one of those sockets. [RFC 6762 on multiple responders](https://www.rfc-editor.org/rfc/rfc6762.html#section-15)

## Build and staging status

Run build commands from the repository root on Linux. The target is the VF320. Its native players use the projector's video and audio interfaces. The cross-build uses the Bootlin MIPS32r2 glibc toolchain, GNU make, Autoconf, Automake, Libtool, pkg-config, Git, curl and archive tools including bsdtar. Use an absolute compiler prefix for `TC` when overriding the repository default. Generating the shared UI font requires Python 3, NumPy, Pillow with libraqm and `/usr/share/fonts/inter/InterVariable.ttf`. [Repository build prerequisites](../../../README.md) · [Font generator](../luxcast/mkfont.py)

Build all three receivers into a staging directory with the command below. A clean MIPS build from this source tree and cached copies of the pinned dependencies installed eight executables, the LuxMenu app descriptor and the licence notices. [Top-level Makefile](Makefile)

```sh
make -C luxmips/src/luxairplay install DESTDIR="$PWD/stage"
```

| Component | MIPS executables staged | Additional inputs | Host and QEMU playback or lifecycle checks |
| --- | --- | --- | --- |
| Classic MP4 | `luxairvideo`, `luxairvideo-player`, `luxairannounce` | Go 1.23 or later, CMake, pinned fixed-point FAAD2 and Avahi for the Bonjour publisher | Native and QEMU players each matched all 100 frames of the synthetic MP4 using simulated display output. [Classic build and tests](video/Makefile) |
| RAOP audio | `luxairplay`, `shairport-sync` | Pinned Shairport Sync and FFmpeg, plus Debian mipsel development packages for OpenSSL, libconfig, popt and Avahi. Projector playback uses `/usr/local/bin/vf-play`. | An authenticated pyatv sender streamed generated stereo audio to the MIPS receiver under QEMU. The test checked both decoded channels using a recording sink. [Audio build](build-shairport.sh) · [Stream test](test_audio.py) |
| Screen mirroring | `luxairmirror`, `luxairmirror-render` | Pinned UxPlay, libplist and OpenSSL. The FFmpeg renderer also needs a little-endian MIPS soft-float musl toolchain (`SOFT_TC`). | QEMU tests exercised synthetic H.264 with a simulated display and decoded streamed AAC-ELD stereo using a null audio sink. [Mirror build](mirroring/Makefile) · [Mirror tests](mirroring/README.md) |
| Cast view | `luxairgroup` | VF320 toolchain for the supervisor, native C compiler and Python 3 for its host tests | Native and QEMU tests exercised code handoff, child lifetime and exit with fixture receivers. [Supervisor tests](presentation/test_group.py) |

The build requires no user credentials. The checks above used simulated output. Physical projector and iPhone observations are recorded below.

## Public host tests

The supervisor test needs a native C compiler, GNU make and Python 3 on Linux. It exercises the foreground lifecycle, code handoff and child cleanup using fixture processes.

```sh
make -C luxmips/src/luxairplay/presentation host
python3 luxmips/src/luxairplay/presentation/test_group.py luxmips/src/luxairplay/presentation/build/luxairgroup-host
```

To run the audio tests with a separately built target receiver, install Python 3.12, pyatv 0.18.0, iproute2 and util-linux. The pyatv end-to-end test uses an isolated network namespace with a dummy Wi-Fi interface, the real target Shairport binary under qemu-user with MIPS binfmt enabled, a simulated foreground display, and a recording player. The sender discovers the receiver through multicast DNS and logs the SHA-256 of the transmitted WAV. It authenticates, streams, disconnects, and checks both decoded stereo channels separately. The suite also covers a rejected password, a duplicate receiver, two consecutive sessions, leaving during playback and a stalled playback pipe. [Client implementation](send_audio.py) · [Host test](test_audio.py) · [pyatv streaming API](https://pyatv.dev/development/stream/)

```sh
python3.12 -m venv .venv-airplay
P="$PWD/.venv-airplay/bin/python"
"$P" -m pip install 'pyatv==0.18.0'
make -C luxmips/src/luxairplay test PY_CLIENT="$P"
```

The `test-audio` target runs the authentication, captured-PCM and teardown tests independently. The `test-discovery` target runs the real MIPS launcher, Shairport and publisher across two isolated Linux network namespaces. Its client inspects startup and goodbye datagrams, QM/QU and legacy queries, exact TXT, source/target addresses, port conflicts, DHCP changes and simultaneous audio/video discovery. Its video listener is a TCP readiness fixture. Tests use simulated or headless display and a recording sink. [Packet tests](test_discovery.py)

For an optional test on an installed projector, open AirPlay and use a WAV file you supply on the laptop. The client verifies both the selected DNS-SD name and the address resolved for the projector. Enter the password from the projection when prompted. The fixture sets the sender volume to 65%.

```sh
"$P" luxmips/src/luxairplay/send_audio.py --host luxmips.local example.wav
```

## Maintainer hardware observations

- **Public build, 27 November 2026.** The VF320 ran the mirroring supervisor and renderer built from the source export. A paired laptop sender switched orientation four times during 90 seconds of H.264 and AAC-ELD playback. The projector displayed 2,104 frames and dropped 56, with zero decoder errors or repeat PIN requests. Its ALSA driver accepted 4,280,928 stereo frames with zero underruns. Listening and rotation on a physical iPhone still need confirmation on this build.

These measurements came from private VF320 qualification runs. The public host tests above use synthetic media and simulated output.

- **RAOP audio, 20 November 2026.** A pyatv client streamed a three-second stereo tone over Wi-Fi. The native player converted 44.1 to 48 kHz, and the projector's ALSA device entered RUNNING and closed. A second authenticated stream from the installed menu entry also returned to Home. Audibility and the iPhone music picker still need a physical check.
- **Screen Mirroring, 26 November 2026.** An iPhone discovered the receiver in Control Center, verified its saved pairing and showed its first frame on the projector. After rotation and audio fixes, a separate projector fixture decoded three orientations and wrote silent test audio to ALSA. A host fixture checked both non-silent channels in a simulated sink. [Mirroring interface and tests](mirroring/README.md)
- **Classic MP4.** A separate projector run played an MP4 from an independent Classic-compatible sender. Current iPhone app-picker compatibility remains unverified. [Classic Video verification](video/README.md)

The paired release archives include the object files and libraries required to relink locally. [Release and relinking instructions](RELINK.md)
