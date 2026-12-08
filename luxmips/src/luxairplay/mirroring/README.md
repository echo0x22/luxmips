# Live iPhone Screen Mirroring for the LuxMIPS Cast view

The foreground Cast view launches `/usr/local/lib/luxairplay/luxairmirror` as a supervised child. The receiver advertises **LuxMIPS Screen Mirroring** on the current LAN. Use Control Center → Screen Mirroring on an iPhone. The receiver handles H.264 screen video and the accompanying 44.1 kHz stereo AAC-ELD stream. UxPlay documents that protected video is unavailable. The app needs no separate launcher or menu entry.

## Cast integration

For one PIN throughout a Cast opening, the group chooses four cryptographically random decimal digits, including leading zeros. For each child spawn it passes a fresh, inherited read-only pipe on fd 3 and sets `LUXAIR_PIN_FD=3`. Write the four ASCII digits followed by LF and close the writer. The receiver consumes the pipe before opening network sockets and uses UxPlay's fixed-PIN-per-run mode. Pass the same digits to every mirror restart during that Cast opening. A new opening gets a new code. With the variable unset, UxPlay generates its ordinary per-challenge random PIN. An invalid supplied pipe or code causes startup to fail.

Read `/run/luxairmirror.state` on startup and after each atomic replacement. The file mode is 0600. Each line has one key and value, split on the first equals sign. Escape the values as text when displaying them. Fields are `state`, `pin`, and `peer`.

- `waiting` means the server is listening and has registered its service. Show the discovery name and, in group mode, the four digits supplied by the group. In standalone mode the idle PIN is empty.
- `asking` with four digits in `pin` means UxPlay requested the PIN prompt. Preserve leading zeros. Display only the current PIN. The peer name can be empty until the client identifies itself. Clear the prompt when the value becomes empty.
- On each transition to `starting`, release the display, then send **SIGUSR1 to this supervisor's PID**. It holds the first compressed frame for up to ten seconds. A timeout ends the receiver. The launcher must own the child and this signal. The private renderer acquires the normal lxrx lock and VT after the ACK.
- `playing` is emitted when lxrx reports its first frame shown. On session end the renderer closes the video plane, releases the VT and returns ownership before the supervisor publishes `waiting`.
- On leaving Cast send SIGTERM, wait for exit and reclaim the view. The supervisor removes its state file. An exclusive lock prevents a second instance from changing the first one's state. If the process exits before discovery, report the feature unavailable.

## Discovery and trust

On UDP multicast port 5353 UxPlay publishes a matching `_airplay._tcp` and `_raop._tcp` pair. Both resolve to **TCP 7100** with the same service host, receiver identity and public pairing key. The companion name begins with the mirror receiver's six-byte ID. The control port must be available at startup. Media and timing ports are negotiated by UxPlay. The default source interface is `wlan0`. The mirror ID is a stable locally administered unicast address derived from that interface's MAC and a mirror-specific label. Shairport and classic video can have independent identities on the same network interface. Mirroring advertises H.264 and audio. Both service records advertise feature bit 21 for 44.1 kHz stereo AAC-ELD. Senders can use this bit to select screen audio. The RAOP TXT record specifies `cn=3`. The authenticated `/info` reply lists main playback format `0x1000000` and initial volume 0 dB. Audio SETUP accepts `ct=8`, `spf=480`, `usingScreen=true`, and `audioFormat=0x1000000`. The renderer decodes raw AAC-ELD access units and passes stereo PCM with sender timestamps to lxrx for 48 kHz output at the projector’s system level.

The private directory `/var/lib/luxmips/airmirror` holds the generated receiver identity and the `clients` register. Preserve this directory across updates. With a valid PIN proof and authenticated third setup message, the receiver atomically enrolls the client public key before replying success. The next control connection can verify its own signature with that registered key, even if the pairing socket is still open. A returning client must pass signature verification again on its media-setup connection. Unknown keys and incorrect PINs are rejected. The media slot is reserved independently of discovery and pairing sockets.

## Phase diagnostics

The mode-0600 file `/run/luxairmirror.diag` is replaced atomically. It contains fixed labels and counts, without PINs, peer names, addresses, IDs, keys, or packet data. Counts restart with the process and survive its clean exit with `running=0`. The UI state file is removed on exit. Use the counters even when `last=closed`, since a socket closure can be the final event of a successful exchange.

When video returns to the PIN screen, read `/run/luxairmirror.last-end`. The first terminating
callback for a session writes this mode-0600 receipt atomically. The file survives later cleanup,
new PIN prompts and receiver restarts until another projected session ends. Its mtime identifies
the run. The live `luxairmirror.diag` has `media_session` (increments on first video AU),
`ended_session`, `end_callback`, `end_cause`, and current transport observations. The session
numbers start over with the receiver process.

| Field | Meaning |
| --- | --- |
| `end_callback` | The action that started draining or exited the receiver. Examples include `video_flush_owner`, `reset_rtp_shutdown`, `conn_reset_mirror` and `receiver_exit`. |
| `end_cause` | Cause observed on the terminating callback's thread, such as `teardown_110`, `teardown_full`, `control_peer_fin`, `control_peer_reset`, `control_idle_timeout`, `control_parse` or `mirror_tcp_reset`. A reset without an upstream cause carries its own reset type. Locally observed receiver signal, renderer pipe/feedback closure and screen-release timeout have distinct labels. |
| `owner_close`, `other_close` | Most recent control close of the mirror-owning or another socket. `other_close` is live only. A pairing or feedback connection can close while video continues. |
| `teardown` | Most recent request carrying streams 96, 110, both, or a full teardown. A 96-only request stops audio and video can continue. |
| `mirror_io` | Most recent mirror data transport observation. A header FIN returns UxPlay to accept; a payload FIN exits its read loop. The end receipt identifies which subsequent callback actually ended the projection. |

After a normal build, run `sh ../test-net.sh python3 test_lifecycle.py /absolute/mirror-build`
with `LUXMIRROR_RENDERER` pointing to an LXRX_SIM renderer. The test feeds generated H.264 through
the first-frame gate, exercises the pinned control handlers and mirror TCP reader, and checks the
receipt after subsequent callbacks. The separate `test_pairing.py --group` regression uses
authenticated pyatv control connections.


| Counter | Event |
| --- | --- |
| `pin_start`, `pin_challenge` | PIN requested, then SRP challenge created |
| `pin_proof_ok`, `pin_setup_ok`, `pin_failed` | Correct SRP proof, completed authenticated enrollment, failed setup |
| `trust_hit`, `trust_miss`, `verify_ok`, `verify_failed` | Registration lookup and signed verification outcome |
| `setup_request`, `setup_denied`, `setup_reply` | RTSP SETUP received, refused on a connection lacking verification, or plist reply produced |
| `timing_setup`, `mirror_listening`, `record` | Timing setup reached, mirror data port supplied, RECORD received |
| `busy`, `closed`, `other_pair_transport` | Occupied media connection, socket closure, pairing request on another protocol |
| `aac_eld_44100_stereo`, `audio_format_rejected` | Accepted mirror audio SETUPs and rejected format selections |

The renderer writes a separate mode-0600 `luxairmirror.audio` under the same run directory. `eld_packets` counts access units received by the renderer. `decoded_frames` and `queued_frames` count stereo frames at 44.1 kHz. `queued_non_silent_packets` counts decoded blocks containing nonzero PCM after sender volume was applied and the playback queue accepted them. `alsa_frames_written` counts 48 kHz frames accepted by real ALSA write calls, including silence. `alsa_non_silent_writes` counts successful hardware writes whose accepted samples contain a nonzero value in either channel. Both ALSA counters stay zero for the simulated sink. Counts describe the current or last video session. `active=0` is the closed audio path.

During projection the owner and a second signed control connection can both send `POST /feedback`. A second connection requesting the occupied media slot receives 409. A stream-specific audio stop (type 96) keeps the video control connection open. A full or video teardown still ends projection.

The renderer writes frame dimensions, presentation and decode counts to `/run/luxairmirror.video` and audio packet, decoded sample and ALSA write counts to `/run/luxairmirror.audio`. Both are private. On 26 November the projector processed 132 synthetic video frames through portrait, landscape and portrait, queued 254,400 decoded stereo audio frames and wrote to its real ALSA device. This run used silent output and left the menu visible.

## Build and provenance

Run `make install DESTDIR=/absolute/path/to/staging`. Optional `OUT=/absolute/path` chooses the build tree and `MIRROR_CACHE=/absolute/path` supplies predownloaded archives. The compiler defaults to the project Bootlin MIPS32r2 glibc toolchain, overridable by `TC=/absolute/prefix/mipsel-linux-`. Host tools include CMake, Autoconf, Automake, Libtool, pkg-config, GNU make, bsdtar, curl and archive tools. Both installed executables are static. The UI supervisor and matching renderer must come from the same build. Video and audio pass through an anonymous pipe with sender timestamps. Untagged records carry H.264 and the original zero-length end marker. Tagged records carry raw AAC-ELD and an audio-only flush.

The supervisor builds the normal upstream CMake library targets from [FDH2/UxPlay](https://github.com/FDH2/UxPlay/tree/566f3460e3cbb16c2c33a7ac607d3d2d0dd09b14). This pinned development snapshot is labeled 1.74 Experimental and includes upstream's internal mDNS responder. The latest tagged build checked for this integration was 1.73.7 and used the external DNS-SD provider. The build applies the versioned `upstream-pin-session.patch` to the pinned source. The patch connects authenticated enrollment, signature verification, socket ownership and phase reporting to the Cast supervisor. The upstream SRP, key confirmation and signature algorithms are retained. UxPlay and PlayFair use GPLv3, protocol library files carry their original LGPL notices, and llhttp uses MIT. The build uses public libplist 2.2.0 and Debian OpenSSL 3.0.20, with pinned hashes in the build script. The independent GPL-2.0-only renderer uses LuxMIPS lxrx/vfh264, Inter glyphs, the existing QR code library, and FFmpeg 8.1.3’s native `aac` decoder. FFmpeg and the entire renderer use the project games’ musl soft-float toolchain, overridable by `SOFT_TC`. The glibc supervisor communicates with it only by pipe. The build also applies `upstream-mirror-audio.patch` for audio capability declarations and format rejection. Installed notices are in `/usr/local/share/doc/luxairmirror`. Upstream source archives and build/link inputs remain in the build tree.

The regression `test_pairing.py` runs with pyatv 0.18.0, srptools 1.0.1, six, and zeroconf on Python 3.12. Use the project's `luxairplay/test-net.sh` through `sh` for its isolated network namespace. Set `LUXMIRROR_RENDERER` to the staged renderer, then pass `qemu-mipsel -cpu 74Kf /absolute/path/to/luxairmirror` as the test command. Add `--group` before the command to exercise the leading-zero inherited PIN. Both modes cover negative PIN and unknown-key checks, multiple overlapping sockets, signed verify after process restart, matched DNS records, and a verified SETUP/RECORD/TEARDOWN exchange requesting an empty set of streams. The separate media-boundary fixture covers H.264 callbacks and simulated lxrx presentation. On 26 November 2026 a physical iPhone completed verification and the projector presented its first mirrored frame. The MIPS build uses the 64 fixed RFC 1321 constants; the prior runtime sine calculation crashed during this session.

Run `make test-audio OUT=/absolute/mirror-build` for the encrypted mirror RTP media fixture. It needs QEMU user mode, host FFmpeg with libx264, a C compiler, libfdk-aac development headers for the test encoder, and Python with NumPy and cryptography. It uses two synthetic tones and checks both channels, attenuation and mute at the simulated PCM sink. The fixture provisions its own media key at the RTP boundary. The pairing fixture covers the separate authenticated control path.
