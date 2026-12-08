<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/media/logo-dark.svg">
  <img src="docs/media/logo-light.svg" alt="luxmips" width="420">
</picture>

### Linux for the VF320 projector

Mainline **Linux 7.4** and a hand-written userland for a budget HiChip D3100 projector —<br>
a 60 Hz menu, wireless casting, games and a phone remote, booted from a USB stick.

<picture><source media="(prefers-color-scheme: dark)" srcset="docs/media/specs-dark.svg"><img src="docs/media/specs-light.svg" alt="Linux 7.4-rc5 · MIPS32 74Kc ~1 GHz · 128 MiB RAM · no GPU · 26 languages · GPL-2.0"></picture>

<img src="docs/media/hero.webp" width="880" alt="LuxMenu: the home screen's light rays, Settings → Sound with the speaker curve, the Games launcher and the ambient clock">

<sub>LuxMenu's own code, run in the laptop simulator: the same pixels the projector draws, at 25 frames a second.</sub>

**[Install](INSTALL.md)** · **[Recovery](RECOVERY.md)** · **[Bootloader (OmniBoot)](https://github.com/echo0x22/omniboot)** · **[Build](#building)** · **[Status](#status)**

</div>

---

## What it is

The VF320 is a budget LED projector built around the HiChip D3100 (`HC16D3100V10`): a ~1 GHz MIPS32 74Kc
main core, a second 24KE core, 128 MiB of DDR3, 16 MiB of SPI NOR, a 1280×720 LVDS panel, a soldered
RTL8733BU Wi-Fi adapter, HDMI input, an IR receiver and one small speaker. Out of the box it runs a
locked-down vendor RTOS.

**LuxMIPS** replaces that RTOS from a plain USB stick and leaves the flash firmware in place as a way back.
There is no GPU and no FPU, and Linux gets 71–87 MiB of RAM, so everything on screen is plain C written for
this one chip.

<table>
<tr>
<td width="50%" valign="top"><img src="docs/media/icon-menu.svg" width="50" height="40" align="left" alt=""><b>A 60 Hz home menu</b><br>In 26 languages: picture, keystone, sound and Wi-Fi settings, a file manager with phone (MTP) browsing and background copy, photos with 1×–8× zoom, music with a 3D visualizer.</td>
<td width="50%" valign="top"><img src="docs/media/icon-cast.svg" width="50" height="40" align="left" alt=""><b>Wireless casting</b><br>Screen mirroring and audio from iPhone, iPad and Mac; Wireless Display over the LAN and Wi-Fi Direct (with the LuxLink Android app); video from apps over DLNA/UPnP; a laptop sender.</td>
</tr>
<tr>
<td width="50%" valign="top"><img src="docs/media/icon-video.svg" width="50" height="40" align="left" alt=""><b>Hardware video</b><br>H.264 up to 1080p on the chip’s decoder, 0.5×–2× playback with the pitch kept, HDMI input at 720p60 and 1080p60.</td>
<td width="50%" valign="top"><img src="docs/media/icon-sound.svg" width="50" height="40" align="left" alt=""><b>A sound stage for one small speaker</b><br>Measured on the projector: virtual bass, speaker EQ, levelling and a Night mode, in every player.</td>
</tr>
<tr>
<td width="50%" valign="top"><img src="docs/media/icon-phone.svg" width="50" height="40" align="left" alt=""><b>A phone remote</b><br>In the browser, no app: D-pad, live typing, touchpad, gyro pointer, and sending videos and photos to the wall.</td>
<td width="50%" valign="top"><img src="docs/media/icon-games.svg" width="50" height="40" align="left" alt=""><b>Games and emulators</b><br>Native games, DOOM, Luanti and five consoles, with USB gamepads and the IR remote (<a href="#games--speed">speed</a>).</td>
</tr>
<tr>
<td width="50%" valign="top"><img src="docs/media/icon-terminal.svg" width="50" height="40" align="left" alt=""><b>A terminal and a browser</b><br>A shell on the wall, typed from the phone; a lightweight no-JavaScript browser.</td>
<td width="50%" valign="top"><img src="docs/media/icon-shield.svg" width="50" height="40" align="left" alt=""><b>A stick guard</b><br>Bump or pull the USB stick and the system waits for it instead of crashing.</td>
</tr>
</table>

It was built for one board and published so that nobody else with a VF320 has to reverse-engineer it from
scratch. There is no official support or warranty: read [Safety](#safety) before touching SPI flash.

## A look around

<p align="center">
  <img src="docs/media/home.webp" alt="Home: one ray per section" width="32%">
  <img src="docs/media/sound.webp" alt="Sound, with the measured speaker curve" width="32%">
  <img src="docs/media/games.webp" alt="Native games and emulators in one list" width="32%">
</p>
<p align="center">
  <img src="docs/media/apps.webp" alt="Apps, grouped" width="32%">
  <img src="docs/media/picture.webp" alt="Picture: white balance, keystone" width="32%">
  <img src="docs/media/cast.webp" alt="Cast: one screen for every sender" width="32%">
</p>
<p align="center">
  <img src="docs/media/files.webp" alt="Files: USB stick, phone, media" width="32%">
  <img src="docs/media/languages.webp" alt="26 interface languages" width="32%">
  <img src="docs/media/ambient.webp" alt="Ambient clock when idle" width="32%">
</p>

<p align="center"><img src="docs/media/remote.webp" alt="The phone remote: D-pad, live typing and touchpad" width="720"><br>
<sub>The phone remote: scan a QR code on the wall, no app to install.</sub></p>

## Games & speed

<p align="center">
  <img src="docs/media/chess.webp" alt="Chess" width="24%">
  <img src="docs/media/blocks.webp" alt="Blocks" width="24%">
  <img src="docs/media/mines.webp" alt="Mines" width="24%">
  <img src="docs/media/snake.webp" alt="Snake" width="24%">
</p>

<p align="center"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/media/speed-dark.svg"><img src="docs/media/speed-light.svg" alt="Unpaced frames per second on the VF320: Game Boy 213, SNES 133, GBA 133, Mega Drive 133, DOOM 140, NES 83" width="760"></picture></p>

Everything below runs on the projector itself, on the main CPU, with no GPU. The figures were measured on
the device; emulator figures are how fast a core runs when not held to the console's own rate, so each one
has headroom over the 50/60 Hz it is played at.

| Game | What it is | On the VF320 |
|---|---|---|
| **Blocks · Mines · Snake** | Our own arcade set (`luxarcade`) | instant: a move redraws in 1–11 ms |
| **Chess** | Own engine for levels 1–3, Stockfish 10 for 4–8 (`luxchess`) | ~28 000 positions/s at the top level |
| **DOOM** | doomgeneric with a remote/gamepad layer (`luxdoom`) | full **35 fps**; one frame costs 6.6–7.7 ms (≈130–150 fps of headroom) |
| **NES / Famicom** | FCEUmm via `luxretro` | full **60 fps** (83 fps unpaced) |
| **Super Nintendo** | Snes9x 2005 | full **60 fps** (133 fps unpaced) |
| **Game Boy Advance** | gpSP | full **60 fps** (133 fps unpaced) |
| **Game Boy / Color** | Gambatte | full **60 fps** (213 fps unpaced) |
| **Mega Drive / Master System / Game Gear** | PicoDrive | full **60 fps** (133 fps unpaced) |
| **PlayStation** | PCSX-ReARMed + Lightrec JIT | full speed in 3D games with automatic frame skip (≈45 fps unpaced at 50 Hz in the heavy scenes) |
| **ClassiCube** | Block building, offline (`luxcube`) | 24–30 fps (capped at 30) |
| **Luanti** | Voxel game engine + ContentDB store (`luxanti`, `luxcdb`) | ~30 fps (capped at 30) |
| **Shattered Pixel Dungeon** | Java roguelike compiled to C with TeaVM (`luxspd`) | ~28–30 fps |

<sub>Game files are not included: bring your own WADs, ROMs and disc images, or use free ones such as
Freedoom. The PlayStation frontend is not part of this repository; the other programs above are, with
their build recipes. USB gamepads (DualSense included) and the IR remote work everywhere through one
controller map (`luxpadmap.h`).</sub>

Video and casting run on the hardware decoder: **720p60** H.264 plays at a full 60 fps (Wireless Display
measured 1496 of 1498 frames shown at 60.0 fps), 1080p30 High profile at 30 fps, and screen mirroring was
measured at 60 fps.

## How it fits together

<p align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/media/stack-dark.svg">
  <img src="docs/media/stack-light.svg" alt="LuxMIPS on Linux 7.4 on OmniBoot on the VF320">
</picture>
</p>

OmniBoot, the open bootloader, sits in SPI flash and boots LuxMIPS from the USB stick; if the stick or a new
kernel fails, the projector falls back to the flash firmware ([Boot chain](#boot-chain)).

## Quick start

1. **Get the images** from the releases page (kernel, device tree, kernel bundle, root filesystem, SHA-256
   sums), or [build them](#building).
2. **Write a USB stick** with the three partitions the installer expects ([INSTALL.md](INSTALL.md)).
3. **Flash OmniBoot once** — built from your own flash dump, see [OmniBoot](https://github.com/echo0x22/omniboot) —
   plug in the stick and power on. Keep [RECOVERY.md](RECOVERY.md) at hand.

## Status

**On hardware** means verified on a real VF320. **Host / QEMU** means tested natively or under `qemu-mipsel` /
`qemu-mipsel-static` on a laptop.

<details>
<summary><b>Component status table</b></summary>

| Component | Status | Reference |
|---|---|---|
| **Linux 7.4.0-rc5 (`rc1134`)** | On hardware: USB root, DDR3-1066, 1188 MHz / 87 MiB (`vf320-1188-mem87.dts`). Wi-Fi, audio, HDMI-in, IR and casting verified. Default build uses the conservative 1008 MHz / 71 MiB tree (`vf320.dts`). | [docs/kernel/README.md](docs/kernel/README.md) |
| **Stick guard (`luxstick`)** | On hardware: device-mapper multipath (`/dev/lux/boot`, `/dev/lux/swap`, `/dev/lux/root`) with a memory-locked guard in RAM pauses I/O if the system stick drops or is unplugged and reattaches it on return. `build-kernel.sh` packs `luxstick` and the three `dm-*` modules into the initramfs, as in the installed kernel; `lux.stickguard=0` on the kernel command line (or a kernel built with `STICKGUARD=0`) uses the plain `/dev/sdX` partitions. | [luxmips/src/luxstick/README.md](luxmips/src/luxstick/README.md) |
| **PLL clock switch** | Uses the vendor PLL sequence guarded by a bounded watchdog. | [kernel/arch/mips/hc16xx/init.c](kernel/arch/mips/hc16xx/init.c) |
| **Framebuffer `hc16xx_fb` & video plane** | On hardware: 1280×720 + hardware scaler; video-plane users load sharper Catmull-Rom / Lanczos-4 / Kaiser-sinc scaler tables (`vplane_coef_sharp.h`), with a switch in `/etc/luxmips/scaler` to fall back to vendor tables. | [clean_dev/linux_modern/port-kit/PROGRESS.md](clean_dev/linux_modern/port-kit/PROGRESS.md) |
| **KMS driver `hc16xx-drm`** | Loaded on hardware (60 Hz timer vblank, ~15 full-frame flips/s); experimental, not used by userland. | [clean_dev/linux_modern/port-kit/PROGRESS.md](clean_dev/linux_modern/port-kit/PROGRESS.md) |
| **Wi-Fi (`8733bu`)** | On hardware, with our mainline + Wi-Fi Direct/P2P patches and USB1 PIO isolation. | [ports/rtl8733bu/README.md](ports/rtl8733bu/README.md) |
| **Audio (`snd-vf320`), IR (`hc16xx-ir`), `uinput`** | On hardware: built-in speaker via ALSA, IR remote, virtual input for web remote & gamepads, and the integer speaker-measured sound stage (`luxsound.h`: virtual bass, speaker EQ, peak/volume ceiling, optional loudness levelling, Night dialogue/compression) shared across all players and controlled live via **Settings → Sound → Enhanced sound** (**Off** / **On** / **Night**). | [clean_dev/linux_modern/audio-port/README.md](clean_dev/linux_modern/audio-port/README.md) |
| **HDMI input (`hc16xx-hdmirx`, `luxhdmi`)** | On hardware: 720p60 and 1080p60 capture + stereo 48 kHz PCM with `luxsound.h` and sharper scaler tables. | [clean_dev/linux_modern/hdmi-rx/README.md](clean_dev/linux_modern/hdmi-rx/README.md) |
| **Second-core firmware (`vfrt`)** | On hardware (audio decoding, menu & game offload). | [clean_dev/linux_modern/vfrt/README.md](clean_dev/linux_modern/vfrt/README.md) |
| **Hardware H.264 decoder (`vfh264`)** | On hardware; feeds `luxcast`, `luxplay`, `luxmiracast`, `luxdlna`, `luxairplay` (with 1080p downscaled output in `luxplay`/`lxrx`). | [clean_dev/linux_modern/vfh264/README.md](clean_dev/linux_modern/vfh264/README.md) |
| **Home menu (`luxmenu`)** | On hardware: 60 Hz UI, Wi-Fi manager, picture/sound/keystone controls, **Settings → Sound → Enhanced sound**, **Files** manager with background copy (`luxcopy`) and phone MTP (`luxmtp`), photo viewer (`luximg`) with `1×–8×` zoom & pan, 3D perspective music visualizer (`viz.c`), 26 languages, host/QEMU checks. | [luxmips/src/luxmenu/README.md](luxmips/src/luxmenu/README.md) |
| **Phone remote (`luxremote`)** | On hardware: QR pairing, touchpad, keyboard, media upload, gyro laser/pointer (phone-sensor spot check still open). | [luxmips/src/luxremote/README.md](luxmips/src/luxremote/README.md) |
| **Casting receivers** | On hardware: laptop `luxcast`, ScreenStream/HTTP/RTSP, network players (DLNA/UPnP), Control Center mirroring/audio/MP4 (AirPlay), and Wireless Display over LAN & Wi-Fi Direct (verified with LuxLink and `wfd_source.py`; stock Windows/Android senders and Google Cast unconfirmed). | [luxmips/src/luxcast/README.md](luxmips/src/luxcast/README.md), [luxmips/src/luxmiracast/README.md](luxmips/src/luxmiracast/README.md), [luxmips/src/luxairplay/README.md](luxmips/src/luxairplay/README.md), [luxmips/src/luxdlna/README.md](luxmips/src/luxdlna/README.md) |
| **Players & utilities** | On hardware: video player (`luxplay`: 0.5×–2× speed with pitch kept via `luxtempo.h`, open-GOP seek/speed resync), music player (`luxaud`: 0.5×–2× speed, FFT visualizer state), Terminal (`luxterm`: local shell + SSH wall, damage-tracked docked keyboard and low-latency typed echo), lightweight no-JS browser (`luxsurf`), OSD volume (`luxvol`), mDNS (`luxmips.local`), `luximg`, `luxmtp`, `luxcopy`. | [luxmips/src/luxplay/README.md](luxmips/src/luxplay/README.md), [luxmips/src/luxterm/README.md](luxmips/src/luxterm/README.md), [luxmips/src/luxsurf/README.md](luxmips/src/luxsurf/README.md), [luxmips/src/luxvol/README.md](luxmips/src/luxvol/README.md) |
| **Games & controllers** | On hardware: DOOM (`luxdoom`), ClassiCube (`luxcube`), Shattered Pixel Dungeon (`luxspd`), Chess + Stockfish 10 (`luxchess`), Arcade pack (`luxarcade`), libretro frontend (`luxretro`), PlayStation 1 (`luxpsx`, excluded from the public source repo), DualSense HID driver + unified `luxpadmap.h`. Recent render/CPU speedups are installed across DOOM, PS1, libretro, ClassiCube, SPD, Chess, and Arcade (measured in host/QEMU instruction and cache-miss checks; per-game device fps re-measurement open). Luanti (`luxanti`) + ContentDB (`luxcdb`) stay in the release, with no further optimisation planned for Luanti. | [docs/linux/HID_PLAYSTATION_2026-11-23.md](docs/linux/HID_PLAYSTATION_2026-11-23.md), [luxmips/src/luxdoom/README.md](luxmips/src/luxdoom/README.md), [luxmips/src/luxcube/README.md](luxmips/src/luxcube/README.md), [luxmips/src/luxspd/README.md](luxmips/src/luxspd/README.md), [luxmips/src/luxchess/README.md](luxmips/src/luxchess/README.md), [luxmips/src/luxarcade/README.md](luxmips/src/luxarcade/README.md), [luxmips/src/luxretro/README.md](luxmips/src/luxretro/README.md), [luxmips/src/luxanti/README.md](luxmips/src/luxanti/README.md) |
| **Safe Mode (SPI recovery OS)** | On hardware (R18): standalone Linux 7.4 recovery kernel + RAM filesystem in the SPI flash firmware slot, with Wi-Fi/SSH, USB recovery (`vf-boot repair-primary`), HDMI capture, and HDMI sound (speaker amp enabled). | [RECOVERY.md](RECOVERY.md) |
| **Missing** | Bluetooth audio/HID, suspend/standby, hardware power button, SPI NOR access from Linux. | — |

</details>

Before connecting the projector to an untrusted network, read [docs/linux/REVIEW_2026-11-23.md](docs/linux/REVIEW_2026-11-23.md): web-remote commands are authenticated rather than TLS-encrypted, and a paired phone can type into a root shell.

<details>
<summary><b>Sound and scaler switches</b></summary>

- **Enhanced sound (`luxsound.h`):** In the menu under **Settings → Sound → Enhanced sound** choose **Off** (raw passthrough with driver tone shelves), **On** (virtual bass, speaker-measured EQ, peak/volume-aware ceiling, and music loudness levelling), or **Night** (dialogue presence, compressor, and `-3 dBFS` ceiling). While **On** or **Night** is active, the driver's own shelves stay flat and the **Bass** / **Treble** / **Voice** settings pass to `luxsound.h` via `/etc/luxaud.conf` (`dsp=0|1|2`), picked up live within 0.5 s by `luxaud`, `lxrx` (`luxplay` and casting), `vf-play`, and `luxhdmi`. Per-player environment variables (`LUXAUD_*`, `LXRX_*`, `VF_PLAY_*`, `LUXHDMI_*`) override `/etc/luxaud.conf` (for example `LUXAUD_DSP=0` or `LXRX_LEVEL=1`).
- **Video scaler tables:** Write `vendor` to `/etc/luxmips/scaler` to switch back to the stock vendor video-plane scaler coefficients on the next playback or menu session; remove the file to use the sharper tables again.

</details>

<details>
<summary><b>Screen Mirroring and audio receiver (<code>luxairplay</code>)</b></summary>

Open **Cast → Mirror · Control Center** to receive audio, unencrypted MP4 streams, or screen mirroring with sound from iPhone, iPad, or Mac (DRM-protected video is not supported). Screen mirroring, orientation switches, persistent pairing, and 48 kHz ALSA stereo output are verified on the projector; a repeat physical iPhone check covering rotation + speaker output after the latest audio updates is still open.

The receiver integrates independent open-source implementations with local patches and build recipes. Stage all three modes and their notices with:

```sh
make -C luxmips/src/luxairplay install DESTDIR="$PWD/out/airplay-root"
```

For binary redistribution, see [RELINK.md](luxmips/src/luxairplay/RELINK.md), [luxairplay/README.md](luxmips/src/luxairplay/README.md), and [THIRD_PARTY.md](THIRD_PARTY.md#airplay-receiver-distribution).

</details>

## Safety

- **The debug UART can halt the CPU.** Asserting DTR or RTS freezes the SoC, making the board look completely dead. Always use `scripts/vf320sh.py` — it opens raw, clears both lines once, and never touches them again. Avoid `--reset` unless you intend to reboot.
- **Bad loader flashes brick the board.** SPI NOR holds a single copy of the bootloader. Keep a CH341A programmer, a SOIC-8 clip, and a verified 16 MiB dump on hand before touching flash. Never write below `0x96000` from a running OS.
- **VF320 (16 MiB) only.** Other HiChip projectors wire different panels, GPIOs, and DDR timings — do not flash these DTBs onto unknown boards.
- **Respect measured hardware ceilings.** `mem=71M` / 1008 MHz / DDR3-1066 is the conservative rock-solid baseline; 1188 MHz / `mem=87M` is verified with the updated clock switch. DDR3 at 1200/1333 MHz failed under DMA load ([docs/linux/OVERCLOCK_2026-11-16.md](docs/linux/OVERCLOCK_2026-11-16.md)). Legacy `ram*` DTBs corrupted memory on a second unit.
- **Never `devmem`-read a clock-gated peripheral.** It locks the bus fabric hard until power is cut ([luxmips/README.md](luxmips/README.md)).

## Outbound network traffic

The board has no RTC battery and no system TLS store in the base init scripts, so two small boot hooks make plain HTTP requests on startup:

- `/etc/lux.d/40-time.sh` — fetches a single `Date:` header from `google.com` (fallback: `cloudflare.com`, `example.com`) to set the clock.
- `/etc/lux.d/41-timezone.sh` — looks up the timezone by public IP via `ip-api.com` (fallback: `worldtimeapi.org`). Write a zone name to `/etc/lux-tz.manual` to disable it.

ContentDB browsing (`luxcdb`, **Games → Luanti → Get games…**) contacts `content.luanti.org` and `cdn.content.luanti.org` only when you open or refresh the store. Nothing else phones home. On the LAN, the projector advertises `luxmips.local` via mDNS, serves the phone remote on ports 80 and 8320, accepts key-only SSH, and opens casting ports only while the corresponding screen is active.

---

## For developers

<details>
<summary><b>Repository map</b></summary>

Paths match the workspace layout so relative build references work unchanged.

| Path | Contents |
|---|---|
| `kernel/` | Complete Linux 7.4-rc5 tree with the D3100 port applied ([docs/kernel/README.md](docs/kernel/README.md), [docs/kernel/PROVENANCE.md](docs/kernel/PROVENANCE.md)) |
| `build-kernel.sh` | Builds kernel, modules, initramfs BusyBox, and DTB into `out/kernel-<time>/` |
| `clean_dev/linux_modern/port-kit/` | `build-mainline.sh`, initramfs `init`, configs, older DTBs, tests, port log (`PROGRESS.md`) |
| `clean_dev/linux_modern/hdmi-rx/` | Out-of-tree HDMI-RX kernel module, EDID generator, tests |
| `clean_dev/linux_modern/audio-port/` | `snd-vf320` ALSA driver, companion daemon/client, `vf-play`, tests |
| `clean_dev/linux_modern/golden-port/` | IR driver/keymap, DDC, network, and photo helpers ported from stock behaviour |
| `clean_dev/linux_modern/vfrt/` | Second-core (`24KE`) firmware and loader |
| `clean_dev/linux_modern/vfh264/` | Userspace wrapper for the hardware H.264 decoder |
| `clean_dev/linux_modern/scpu-probe/`, `vdec-probe/` | Early bring-up probes for SCPU and VDEC |
| `ports/rtl8733bu/` | The Realtek RTL8733BU Wi-Fi driver (`driver/`, GPL-2.0, our patches applied) and the patches |
| `luxmips/src/` | Userland programs (one directory per program) |
| `luxmips/tools/` | Shared generators and tests (`vplane_coefs.py`, `luxi18n.py`, `gen-splash.py`, the menu design mock `design/luxmenu_mock.py`) |
| `luxmips/distro/` | Rootfs builder (`build-rootfs.sh`, `stage-userland.sh`), init scripts (`profile/`), boot splash and intro generators (`splash/`), boot tests |
| `luxmips/device/`, `luxmips/host/` | On-device tools (`vf-boot`, `vf-mode`, `lux-usb-mount`, `lux-usb-power`) and host orchestrator (`lux`) |
| `luxmips/prism/` | Minimal package manager for updates |
| `luxmips/android/luxcast/` | Android LuxCast sender |
| `scripts/` | Host tools: `vf320sh.py`, `luxcast`, `luxhdmi-audio`, `vf320-clock`, `ultraupgrade.py`, USB installers, tests |
| `scratchpad/` | Not in Git: the builds' download and build cache (`scratchpad/third_party/`) |
| `docs/` | Hardware notes, register reverse-engineering (`docs/linux/reverse/`), kernel docs (`docs/kernel/`), status docs, upgrade guides |
| `licenses/`, `FONTS.md`, `THIRD_PARTY.md` | Font licences and third-party provenance |

Some older docs mention private paths (`analysis/`, `images/`, raw `scratchpad/` logs) that stay outside the public tree. Loader packaging tools (`hcfota_tool.py` and friends) live in the [OmniBoot](https://github.com/echo0x22/omniboot) repository.

</details>

<details>
<summary><b>Release images and build prerequisites</b></summary>

This Git repository contains **sources only** — no prebuilt kernels, binaries, fonts, or game assets.

If you do not want to compile everything yourself, **prebuilt release images** will be published alongside the repository releases: a kernel image (`vmlinux.uImage`), a device tree (`dtb.bin`), the kernel bundle the USB installer takes (kernel, device tree and all modules), and a root filesystem archive, together with SHA-256 checksums so every download can be verified before writing it to a USB stick. See [INSTALL.md](INSTALL.md) for how to write them. OmniBoot is not among them: its update package needs the boot header from your own flash dump, so you build it yourself ([OmniBoot](https://github.com/echo0x22/omniboot)).

To build from source, you will need:

| Prerequisite | Used for | Where to get it |
|---|---|---|
| Cross toolchain | Kernel, modules, glibc userland | Bootlin `mips32el--glibc--stable-2025.08-1` (`toolchains.bootlin.com`), symlinked as `clean_dev/linux_modern/toolchain-7x` |
| Static mipsel BusyBox | Initramfs & rootfs | Initramfs: `clean_dev/linux_modern/port-kit/initramfs/build-busybox.sh` (1.36.1); rootfs: built by `luxmips/distro/build-rootfs.sh` from the pinned tarball with `luxmips/distro/third-party/busybox-1.36.1.config` |
| RTL8733BU driver | Wi-Fi | In the tree: `ports/rtl8733bu/driver` ([ports/rtl8733bu/README.md](ports/rtl8733bu/README.md)); `build-kernel.sh` builds it |
| LVGL 8.3.2 | Menu PNG/JPEG decoders, `golden-port` | `git clone --depth 1 -b v8.3.2 https://github.com/lvgl/lvgl`, pass `LVGL=DIR` or `-DVF_LVGL=DIR` |
| `mipsel-linux-muslsf-cross` | `luxcube`, `luxanti`, `luxcdb`, `luxspd`, `luxretro` (and its five cores), `luxaud`, `luximg`, `luxstick`, `luxarcade`, `luxchess`, `luxsurf`, `luxairplay` (mirroring) | `make fetch` in `luxmips/src/luxcube` (or `luxsurf/build.sh fetch`) |
| Engines & media libs | Games, casting, AirPlay, DLNA, browser, audio/photo | Auto-fetched at pinned commits by each program's Makefile / `build.sh`; the libretro cores by `luxretro/build-cores.sh` ([THIRD_PARTY.md](THIRD_PARTY.md)) |
| Dropbear | Rootfs | Built by `luxmips/distro/build-rootfs.sh` from the pinned 2024.86 tarball with `luxmips/distro/third-party/dropbear-2024.86-localoptions.h` |
| bash, wpa_supplicant, tzdata | Rootfs | A Debian 11 (bullseye) mipsel root (`DONOR=`, see the header of `build-rootfs.sh`) and [THIRD_PARTY.md](THIRD_PARTY.md) |
| Host fonts | Generated glyph packs & assets | [FONTS.md](FONTS.md) |
| Game data / ROMs / WADs | Games | Bring your own |

Intentionally excluded: HiChip SDK, vendor firmware/dumps, `luxpsx`, the optional YouTube receiver (`luxyoutube`), Bluetooth voice prompts, and board photos.

</details>

<details>
<summary><b>Generated assets</b></summary>

Build scripts regenerate these inputs locally; they are not committed to Git.

| Asset | Command | Host requirements |
|---|---|---|
| `luxmips/src/luxmenu/luxmenu.dat` (+ `egg.wav`) | `make -C luxmips/src/luxmenu assets` | Python (Pillow + raqm, numpy, scipy, lz4), Inter & Adwaita Mono |
| `luxmips/src/luxmenu/lang/*.lxf` | `make -C luxmips/src/luxmenu langs` | Inter + Noto Sans (CJK, Arabic, Thai) |
| `luxmips/src/luxmenu/sounds/*.wav` | `make -C luxmips/src/luxmenu sounds` | numpy |
| `luxmips/src/luxcast/lxfont.h` | `make -C luxmips/src/luxcast fonts` | Pillow, Inter + Noto Sans (CJK, Arabic, Thai) |
| `luxmips/src/luxremote/web.h` | `make -C luxmips/src/luxremote` (needs `web/nosleep.mp4` first) | Pillow, numpy, fontTools, brotli, Inter, ffmpeg |
| `luxmips/src/luxterm/luxterm.dat` | `make -C luxmips/src/luxterm assets` | Pillow + raqm, numpy, scipy, fontTools, Inter & Adwaita Mono + Noto Sans |
| `luxmips/src/luxarcade/font.c` | `make -C luxmips/src/luxarcade font.c` | Pillow, Inter |
| `luxmips/src/luxchess/assets.c`, `lang/*.lcf` | `make -C luxmips/src/luxchess assets.c` | Pillow, fontTools, rsvg-convert, Inter + Noto Sans |
| `luxmips/src/luxpad/luxpad.dat` | `python3 mkassets.py` in `luxmips/src/luxpad/` | Pillow, DejaVu Sans Bold + Noto Sans |
| `luxmips/distro/profile/usr/share/consolefonts/luxmips-16x32.psf` | `zcat /usr/share/kbd/consolefonts/latarcyrheb-sun32.psfu.gz > …` | `kbd` package |

Generate the 2-second keep-awake clip for `luxremote`:

```sh
ffmpeg -f lavfi -i color=black:s=16x16:r=10 -f lavfi -i anullsrc=r=44100:cl=mono -t 2 \
       -c:v libx264 -profile:v baseline -pix_fmt yuv420p -c:a aac -b:a 8k \
       -movflags +faststart luxmips/src/luxremote/web/nosleep.mp4
```

`intro-boot.wav` is the chime from `luxmips/distro/splash/make_intro.py` attenuated by 6 dB. Any binary or data pack embedding font glyphs must ship `licenses/` ([FONTS.md](FONTS.md)).

</details>

### Building

Build on a Linux host with GNU `make`:

1. **Toolchain.** Unpack the Bootlin mipsel toolchain and link it at `clean_dev/linux_modern/toolchain-7x`.
2. **Kernel.** Run `make fetch` in `luxmips/src/luxcube` first (the musl toolchain for `luxstick`), then `./build-kernel.sh` — builds initramfs BusyBox if absent, configures `vf320_defconfig`, packs the stick guard into the initramfs, builds the Wi-Fi driver, and writes `vmlinux.uImage`, `dtb.bin`, and modules (`8733bu.ko` in `extra/`) to `out/kernel-<time>/` ([docs/kernel/README.md](docs/kernel/README.md)).
3. **Out-of-tree modules** (`K=$PWD/kernel`, `ARCH=mips CROSS_COMPILE=mipsel-linux-`, toolchain in `PATH`):
   - `KDIR=$K clean_dev/linux_modern/hdmi-rx/build.sh` (`luxhdmi`'s `make install` also wants `KERNEL_TREE=$K`)
   - `make -C $K M=$PWD/clean_dev/linux_modern/audio-port/kernel modules`
   - `make -C $K M=$PWD/clean_dev/linux_modern/golden-port/kernel modules`
   - `make -C luxmips/src/luxremote KSRC=$K kmod`
   - Wi-Fi: built by step 2 (`out/kernel-<time>/rootfs/lib/modules/*/extra/8733bu.ko`, [ports/rtl8733bu/README.md](ports/rtl8733bu/README.md))
4. **Second-CPU firmware.** `make -C clean_dev/linux_modern/vfrt` (audio jobs link faad2 and Opus built by `build-audio-libs.sh`).
5. **Userland.** Run `make` inside each `luxmips/src/<name>/` directory. Programs wrapping upstream trees provide `make fetch` or `build-*.sh` targeting `scratchpad/third_party/` (see each program's README). Order matters in a few places:
   - Run `make fetch` in `luxcube` first: it downloads the `mipsel-linux-muslsf` toolchain that the games, `luxaud`, `luximg`, `luxstick` and `luxsurf` use.
   - `luxsurf/build.sh all` before `luximg`, which links its libraries.
   - `make fetch` + `make` + `make dist` in `luxcube`, `luxanti` (with `luxcdb`) and `luxspd` (`make fetch patched java` first: JDK 17).
   - `make vf-play-mips` in `clean_dev/linux_modern/audio-port`, and `luxretro/build-cores.sh` for the five libretro cores.
   - The Android app `luxlink-android` builds separately with Gradle (`./build-release.sh`).
6. **Rootfs.** `luxmips/distro/stage-userland.sh DIR` installs everything built in step 5 into `DIR`; then
   `KBUNDLE=out/kernel-<time> WIFI_KO=…/8733bu.ko STAGE=DIR luxmips/distro/build-rootfs.sh` builds the image (locked root, empty Wi-Fi, no SSH keys, host keys made on first boot) and `luxmips/distro/luxmips-rootfs-0.1.tar.gz`. It needs a Debian 11 mipsel root for bash and wpa_supplicant (`DONOR=`, see the script's header) and `qemu-mipsel-static` for BusyBox's applet links. Single programs can be updated later with `luxmips/host/lux install`.

### Boot chain

OmniBoot scans the first partition of the USB stick (FAT32, label `VFBOOT`), reads `vf320.boot` (managed by `vf-boot` or `scripts/vf320_boot_select.sh`), and loads `vmlinux.uImage` + `dtb.bin`. New kernels boot in one-shot `trial` mode alongside a fallback `previous` pair (`vf-boot previous`, `vf-boot commit`); a failed trial falls straight back to flash firmware on the next power cycle.

The kernel's initramfs (`clean_dev/linux_modern/port-kit/initramfs/init`) waits for the USB stick, starts the `luxstick` device-mapper multipath guard when `/bin/luxstick` and the `dm-*` modules are present in the initramfs (exposing `/dev/lux/boot`, `/dev/lux/swap`, `/dev/lux/root`), mounts partition 3 (`f2fs`), switches root into `/luxmips` when `lux.rootdir=/luxmips` is passed, and leaves partition 2 for swap. `/etc/init.d/rcS` launches `luxmenu` immediately for the boot intro, then brings up display, sound, SCPU, Wi-Fi, and background daemons via `/etc/lux.d/*.sh`.

Because Linux does not drive the SPI NOR directly, loader and Safe Mode firmware packages are staged on the stick with `vf-boot fota` and flashed by OmniBoot on reboot ([docs/upgrade/STICK_FOTA_2026-11-16.md](docs/upgrade/STICK_FOTA_2026-11-16.md)).

<details>
<summary><b>Host tests and simulators</b></summary>

```sh
# Transport, boot policy and installer suites (needs python-prompt_toolkit)
python3 -m unittest discover -s scripts/tests

# LuxMenu simulator & regression checks (build assets first)
make -C luxmips/src/luxmenu LVGL=/path/to/lvgl assets luxmenu-sim
make -C luxmips/src/luxmenu LVGL=/path/to/lvgl check-keyboard check-lamp check-geometry \
     check-picture check-sound check-present check-app-exit check-sys-run \
     check-screen-transition check-hdmi check-pairing check-boot-intro check-app-settings
make -C luxmips/src/luxmenu LVGL=/path/to/lvgl sim

# Phone remote in an isolated network namespace
unshare -rn sh -c 'ip link set lo up; ip link add dummy0 type dummy;
    ip addr add 192.0.2.10/24 dev dummy0; ip link set dummy0 up;
    make -C luxmips/src/luxremote test'

# Unified controller map, audio, sound stage, video tempo, copy, terminal and rootfs init tests
cc -O2 -Wall -Wextra -o /tmp/test_luxpadmap luxmips/src/test_luxpadmap.c && /tmp/test_luxpadmap
make -C clean_dev/linux_modern/audio-port check
make -C luxmips/src/luxaud check
make -C luxmips/src/luxplay check
make -C luxmips/src/luxcopy check
make -C luxmips/src/luxterm host-test
python3 -m unittest discover -s luxmips/distro/tests
```

`*-mips` targets exercise MIPS binaries under `qemu-mipsel-static`. Component READMEs under `hdmi-rx/`, `vfrt/`, `vfh264/`, and `luxmips/src/` document their own host suites.

</details>

The README's pictures are made the same way, with no device and no personal data:
`luxmips/tools/design/readme_media.sh docs/media` (screens and animation from the simulators) and
`luxmips/tools/design/readme_diagram.py docs/media` (logo and diagram).

---

## Trademarks

AirPlay, iPhone, iPad, and Mac are trademarks of Apple Inc. Miracast and Wi-Fi Direct are trademarks of Wi-Fi Alliance. DLNA is a trademark of the Digital Living Network Alliance. Android, YouTube, and Google Cast are trademarks of Google LLC. Windows is a trademark of Microsoft Corporation. LuxMIPS is an independent project with no affiliation or certification from any of them; these names appear solely to state sender compatibility. In the menu itself, the receivers carry plain descriptive titles: **Mirror · Control Center**, **Wireless Display · Direct**, and **Video from Players**.

## Licence

GPL-2.0 ([LICENSE](LICENSE)). `kernel/` carries Linux's `COPYING` and `LICENSES/`. Everything else is GPL-2.0-only unless its SPDX header specifies otherwise (the IR, DDC, and KMS drivers plus the LuxMIPS part of `luxspd` and `luxchess` are GPL-2.0-or-later). See [THIRD_PARTY.md](THIRD_PARTY.md), [docs/kernel/PROVENANCE.md](docs/kernel/PROVENANCE.md), and [FONTS.md](FONTS.md) for full provenance.
