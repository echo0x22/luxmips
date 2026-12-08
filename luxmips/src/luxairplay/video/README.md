# Classic AirPlay Video for VF320

The sidecar accepts the first-generation AirPlay HTTP video handoff. A sender serves a local H.264 MP4, authenticates with the password on the projection and requests playback. The foreground launcher asks the operator to approve the sender. After approval the sidecar fetches the file and plays it through LuxMIPS's existing MP4 reader, vfh264 decoder and display plane. The independent AirPlay Drop sender and a silent golden clip exercise this path on both host and emulated MIPS.

## iPhone compatibility

Modern iPhone picker visibility for this sidecar is **unverified**. Apple's user guide describes the app-level AirPlay picker and the Photos Share menu for compatible receivers. It gives no eligibility rule for a first-generation, Digest-only receiver. Kodi documents that its classic video receiver works with iOS 8 and earlier, with only audio supported from iOS 9 onward. On that evidence, users should expect to need a classic-compatible sender. A physical test needs to record the iOS version, app, picker visibility, password challenge and actual video separately. [Apple's iPhone video instructions](https://support.apple.com/en-us/102661) · [Kodi's receiver compatibility](https://kodi.wiki/view/AirPlay)

RPiPlay supports iOS 9+ mirroring through a separate paired session and describes its lack of a dedicated remote-video component. UxPlay supports mirroring and documents a separate YouTube HLS mode. Neither provides evidence for native modern-iPhone discovery or playback of this sidecar. Its single feature bit is Classic Video. The firmware's audio receiver has its own RAOP service. [RPiPlay](https://github.com/FD-/RPiPlay#state) · [UxPlay](https://github.com/FDH2/UxPlay/blob/566f3460e3cbb16c2c33a7ac607d3d2d0dd09b14/README.md)

## Build, install and test locally

From the workspace root, use Go 1.23 or later and the existing Bootlin MIPS32r2 toolchain. The target receiver uses pure-Go soft-float and the native player uses fixed-point FAAD2 and the hardware vfh264 path. The build applies a narrow control/clock patch to an output-directory copy of luxplay's existing player loop. Local Media and the rest of LuxMIPS retain their own build inputs. Only these two sidecar binaries and their VIDEO-NOTICES file are installed by the video build.

```sh
make -C luxmips/src/luxairplay/video all
make -C luxmips/src/luxairplay/video install DESTDIR="$PWD/scratchpad/release-followup-20261126/video/stage"
make -C luxmips/src/luxairplay/video check
```

The suite uses Python 3, native libfaad, FFmpeg with libx264 and qemu-mipsel binfmt. It downloads a single hash-checked sender script on first use. For a cached copy add `CLIENT_ARG="--client $PWD/scratchpad/release-followup-20261126/video/airplay-play.py"` to the check command. The MIPS run executes the production HTTP binary and a MIPS player built with the project's simulated VE, framebuffer and null audio. The simulation tees the access units submitted to the decoder. Independent FFmpeg decoding must reproduce all 100 per-frame pixel hashes from the original MP4. The acceptance suite also exercises both play encodings, Digest challenges, sender restriction, local denial, pause, absolute seek, reverse events, stop and active-playback shutdown.

## Sender command for the projector trial

With the launcher accepting video on the same Wi-Fi, run the following from the laptop. It creates a four-second, 320×180 H.264 file with no audio track, prompts for the six-digit display password and waits for local approval. A successful run prints the receiver's duration, presentation position and return to idle. Use `--port PORT` for a different control port and `--pin-stdin` for a local test harness.

```sh
make -C luxmips/src/luxairplay/video build/silent.mp4
python3 luxmips/src/luxairplay/video/tests/sender.py luxmips.local luxmips/src/luxairplay/video/build/silent.mp4
```

The sender serves only the selected clip at a random URL and accepts media requests only from the selected receiver address. The receiver accepts only clear HTTP media URLs on the authenticated sender's literal IPv4 address and an explicit unprivileged TCP port. It disables proxies and redirects. The spool is an unlinked private file on disk, capped at 128 MiB with 16 MiB free space reserved. Playback starts after download. Supported inputs are ordinary non-fragmented, unprotected H.264 MP4 up to 1280×720, with optional AAC. The clip in the acceptance suite is video-only.

## Launcher contract

```text
/usr/local/lib/luxairplay/luxairvideo -listen WIFI_IPV4:7000 -deviceid MAC -spool PRIVATE_DISK_DIRECTORY
```

Keep a pair of private pipes open. Write `PIN 123456` and a newline to stdin using a fresh foreground password. The spool must already exist, be private to its owner and reside on a writable disk filesystem. After stdout emits `READY`, the parent can announce `_airplay._tcp` with `deviceid=MAC`, `features=0x1`, `model=LuxMIPS1,1`, `srcvers=130.14`, `flags=0x80` and `pw=true`. The version field identifies the Classic protocol dialect used for service matching. The project-specific model identifies LuxMIPS.

| Sidecar stdout | Parent action |
| --- | --- |
| `READY` | Announce the service while the foreground receiver is available. |
| `REQUEST <ticket> <IPv4>` | Display the sender and ask for local consent. Send `DENY <ticket>` or release the launcher VT and send `ALLOW <ticket>`. |
| `IDLE` | Reclaim/redraw the waiting screen after a denial, timeout, failure, stop or EOF. |

A consent request expires after 30 seconds. A second play request while a session exists returns HTTP 409. Closing stdin or sending SIGTERM cancels pending consent, download and playback. The player handles the usual local remote keys. The parent owns the launcher, advertisement, VT transitions and UI.

## Protocol and provenance

The receiver implements public `GET /server-info`, authenticated `POST /play` (text parameters or an Apple binary property list), `GET /playback-info`, `GET/POST /scrub`, `POST /rate` (0 or 1), `POST /stop`, and authenticated `POST /reverse` with PTTH events. The C playback loop reports position from the receiver's presentation stats after keyframe preroll, plus the duration from MP4 media metadata. Feature bit 0 and password-required status bit 7 describe this implementation. Unsupported routes return HTTP 404. [AirPlay HTTP exchanges and original iPhone capture](https://openairplay.github.io/airplay-spec/video/http_requests.html) · [Reverse events](https://openairplay.github.io/airplay-spec/video/events.html) · [Digest exchange](https://nto.github.io/AirPlay.html#password-protection) · [Status flags](https://openairplay.github.io/airplay-spec/status_flags.html)

The receiver is original GPL-2.0-only project code with the Go standard library. The player reuses luxplay, lxrx, vfh264, fixed-point FAAD2 and existing LuxMIPS display code. The upstream sender is imported unmodified at a pinned commit for tests and laptop use. It is fetched separately and checked against SHA-256 `a05c00b066c18ebb19b80452b8649272a6d7faef6a7b30cdd5d77604cda56371`. [AirPlay Drop client](https://github.com/djaysan/airplay-drop/blob/e2e024fa135459565210914f8a8d567bfe966ca7/airplay-play.py) · [FAAD2 source](https://github.com/knik0/faad2/tree/673a22a3c7c33e96e2ff7aae7c4d2bc190dfbf92)
