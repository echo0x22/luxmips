# DLNA video renderer

Select **DLNA video** in LuxMenu. A UPnP AV control point on the same multicast-capable LAN will find **LuxMIPS video**. Choose an HTTP video in the controller, press Play, then press OK on the projector remote or Cross on a DualSense. The projector fetches the stream after approval. The first request from each new sender has a 30-second approval window. BACK or Circle closes the renderer, releases the decoder and returns to LuxMenu. Stop leaves the receiver open for another video.

This implements Fable H5 / the video renderer portion of R14. SSDP discovery and departure, the device description, SOAP control and GENA notifications use pupnp. The three device services are AVTransport, ConnectionManager and RenderingControl. AVTransport supports setting the URI, Play, Stop, media and position queries, and state events. A controller that joins after a video was selected receives its title and URI in the first event. Selecting a different video or clearing the source updates every subscribed controller. Position is the presentation time of the last shown frame. Once playback opens a finite HTTP file with container timing, GetPositionInfo and GetMediaInfo return its duration. The renderer sends the same value in AVTransport events, including the first event for a new subscriber. Stop and natural EOF retain the duration for the assigned URI. Setting or clearing the URI resets it to `0:00:00`. A live input or a file whose length cannot be established also reports `0:00:00`. An HLS playlist can declare its end with `EXT-X-ENDLIST`. A completed stream returns to STOPPED. A stream that fails to play reports ERROR_OCCURRED. The native screen owns the decoder lock. The HTTP phone remote and Cast web service run separately.

The shared FFmpeg demuxer selects one H.264 or MJPEG video track over HTTP. The VF320 video engine decodes H.264 and the display engine scales it. MIME types advertised by the renderer cover MP4, MPEG-TS, HLS and multipart MJPEG. An encrypted HLS playlist, an HTTPS media URL or an unsupported codec requires a different source. For a video with mono or stereo AAC or Opus, lxrx decodes the first supported audio track. The native path tries the VFRT coprocessor and can fall back to fixed-point FAAD2 or Opus on the main CPU. Video-only files also play.

The renderer opens at the projector's existing volume and mute settings. After local approval, a controller can change either setting through RenderingControl. It advertises the same 0–30 scale as luxvol. Changing the level preserves the mute setting. Controllers receive LastChange events when the mixer changes, including changes from the projector remote. During playback OK toggles the info overlay with the volume, mute status and audio packet count. This receiver implements UPnP AV media playback. Screen mirroring and Google Cast use other protocols.

On 20 November the installed Apps → DLNA video renderer returned `0:00:08` from both duration queries for the eight-second H.264/AAC clip used by CastLab. Its AVTransport events carried the same timing. Stop and replay preserved the duration, clearing the URI reset it, and the completed session presented all 200 video frames with zero decoder errors or audio underruns. [Installed controller and projector log](../../../scratchpad/cast-senders-20261120/dlna-duration/device-normal.log)

## Build from the repository

The host needs GNU make, CMake, Git, curl, sha256sum, tar, xz and Python 3. Cross-build with the VF320 MIPS32r2/mipsel glibc toolchain used by the LuxMIPS port. The default compiler prefix is `clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-`. For a fresh toolchain download, extract the Bootlin `mips32el--glibc--stable-2025.08-1` archive and pass the absolute prefix. [Bootlin toolchain downloads](https://toolchains.bootlin.com/downloads/releases/toolchains/mips32el/tarballs/)

Run from the repository root. Use an absolute staging directory for the rootfs files.

```sh
stage="$PWD/scratchpad/luxdlna-stage"
make -C luxmips/src/luxdlna -j2
make -C luxmips/src/luxdlna install DESTDIR="$stage"
```

For a toolchain outside the repository, add `TC=/absolute/path/to/bin/mipsel-linux-` to both invocations. The build fetches pinned sources for pupnp, libjpeg-turbo, FFmpeg, FAAD2 and Opus. It compiles static MIPS libraries and generates all three service descriptions from `description.py`. App installation consists of `/usr/local/bin/luxdlna`, `/usr/share/luxmips/apps/dlna.app`, the screen texts in `/usr/share/luxmips/lang/luxdlna/` (26 languages), the three XML files in `/usr/share/luxmips/dlna/`, and third-party notices. No daemon or boot service is installed.

The app binds to `wlan0` by default. To select a different interface, invoke `luxdlna INTERFACE [absolute-service-description-directory]`. The SDK advertises its currently bound interface address and assigned HTTP port. The renderer identity is stable across DHCP address changes on that interface. Reopen the receiver after changing Wi-Fi networks.

## Independent controller test

With DLNA video open on the projector, run `scripts/vf320sh.py --dlna-discover luxmips.local`
from the repository root. It sends a standard multicast search and prints the device description
URL returned by this projector.

On Linux, install the native development packages for libupnp 1.14, libavformat, libavcodec, libavutil, libjpeg, FAAD2 and Opus, plus pkg-config, a C compiler and FFmpeg with libx264, AAC and Opus encoders. Python 3.11+ and async-upnp-client supply the independent DLNA controller. Use an active, multicast-capable IPv4 interface. The host test serves its own synthetic video and sends control commands only to the UDN of its test receiver.

```sh
cd luxmips/src/luxdlna
make host
python3 -m venv build/venv
build/venv/bin/pip install 'async-upnp-client==0.49.0'
build/venv/bin/python test_controller.py "$TEST_INTERFACE"
```

The test performs multicast M-SEARCH, fetches all three SCPDs, subscribes to GENA, rejects an invalid URI, plays H.264 MP4s with low-level AAC and Opus test tones, checks transport and position, issues Stop and runs through EOF. The test also subscribes a fresh controller after a track is selected, checks a title and URI containing XML characters, and stops an HTTP source that sent headers but stalled. The next Play on the same URI receives a video-only MP4. The diagnostic measures decoded PCM frame counts and peak amplitudes before sending samples to its simulated sound device. The controller checks the initial volume, approval gating, setters and LastChange events. The same test runs the cross-built receiver on a Linux laptop with qemu-user.

```sh
make nettest
build/venv/bin/python test_controller.py "$TEST_INTERFACE" --qemu-mips
```

## Projector-side network test while Terminal is open

`make nettest` also builds an optional MIPS test program at `build/luxdlna-nettest`. It has its own UDN and friendly name **LuxMIPS DLNA network test**. Its decoder registers, video plane and frame memory are simulated, and its approval input is stdin. It leaves the physical display, remote input devices, audio and hardware lock available to the foreground application. This executable is excluded from `make install`.

Copy the test binary and the three generated XMLs to a temporary target directory using the regular project transport. Through `scripts/vf320sh.py`, launch the following target command in the background or a separate session. `PEER_IPV4` is the controller laptop's current IPv4 address on the projector LAN. The approval on stdin is consumed only when that peer requests playback. Without an explicit peer, the test accepts transport commands only from the receiver's own address.

```sh
printf 'OK\n' | LUXDLNA_TEST_PEER="$PEER_IPV4" timeout 75 /tmp/luxdlna-nettest wlan0 /tmp/luxdlna-www > /tmp/luxdlna-nettest.log 2>&1
```

Read the test receiver's `uuid:…` from its startup log. On the laptop, run from this component's directory.

```sh
build/venv/bin/python test_controller.py "$TEST_INTERFACE" --remote-udn "$TEST_UDN"
```

The projector log records presented video frames, audio packets and decoded PCM peaks in network-test mode. Native video-plane and remote approval checks require the regular LuxMenu app on the actual projection.

## Sources

The network stack is [pupnp 1.14.31](https://github.com/pupnp/pupnp/releases/tag/release-1.14.31). The video path uses [FFmpeg 8.1.3](https://ffmpeg.org/releases/) and [libjpeg-turbo 3.0.4](https://github.com/libjpeg-turbo/libjpeg-turbo/releases/tag/3.0.4), plus this repository's lxrx and vfh264. The audio fallback uses [FAAD2 2.11.2](https://github.com/knik0/faad2/tree/2.11.2) and [Opus 1.5.2](https://opus-codec.org/release/stable/2024/04/12/libopus-1_5_2.html).
