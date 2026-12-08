# LuxMIPS — board-exact OS stack for the VF320 (HiChip D3100)

The working tree for the LuxMIPS effort: benchmarks, performance profiles,
hardware probes, and the Prism package manager. Architecture and plans live
in [analysis/luxmips/](../analysis/luxmips) — start with
`luxmips-architecture-v0.md`. Kernel base = **mainline linux-next 7.2**
(`clean_dev/linux_modern/`, branch `hc16xx-port`); the vendor 4.4 tree is
register-evidence only.

## Layout
```
host/lux            orchestrator: ip|ssh|deploy|bench|hwdump|backup|fetch
host/lux-clkdecode  decode CPU-PLL/mux/gates from a hwdump capture
device/             files deployed 1:1 onto the device rootfs (lux deploy)
  usr/local/bin/    luxbench, vf-mode, lux-hwdump, membw, memlat
  etc/luxmips/hwregs.d/  curated SAFE MMIO dump map (read the warning inside!)
  etc/init.d/luxmips     boot-time vf-mode ultra
src/                membw.c, memlat.c (static mipsel; build cmd in headers)
prism/              package manager: device/ + host/ + repo/ (see spec in
                    analysis/luxmips/prism-package-manager-spec-v0.md)
```

## Quick use
```sh
luxmips/host/lux deploy          # push device tree
luxmips/host/lux bench all       # detached run, logs -> analysis/luxmips/bench/
luxmips/host/lux hwdump          # read-only MMIO snapshot -> analysis/luxmips/hw/
luxmips/host/lux backup          # sda1 boot artifacts -> backups/luxmips-artifacts/
luxmips/prism/host/prism-build luxmips/device --name luxtools --version 0.1.0 \
    -o luxmips/prism/repo/testing/packages && luxmips/prism/host/prism-index luxmips/prism/repo/testing
luxmips/prism/host/prism-serve   # prints channel URLs for this computer
```

On the projector, put the serving computer’s reachable `/testing` URL in
`/etc/prism/repo.url`, then run `prism sync`. A stable DNS name for that
computer can be supplied with `PRISM_ADVERTISE_HOST` when starting the server.

## Hard-won safety rules
- **Never devmem-read a clock-gated block** — it stalls the bus fabric and
  only a power-cycle recovers (GE 0x18806000, 2026-07-06). Gate registers:
  0x18800060/0x18800064/0x1880008c, bit set = gated.
- Heavy on-device work drops the WiFi SSH session — `lux bench` already runs
  detached; do the same for anything you add.
- Megabytes of 0x00 from the UART = the FT232R dongle is insane, not the
  device: `sudo usbreset 0403:6001`.

## Startup checks

The authored init files live in `distro/profile/`; `build-rootfs.sh` copies
them into `distro/rootfs/`. DHCP acquisition and the route-dependent clock
worker now release the ordered boot chain immediately. The two corrections
are host-tested; projector timing remains unmeasured on the new unit.
See [the startup regression notes](distro/tests/README.md) for commands and
the source evidence behind the change.

### Local credentials and personal images

The host reads private VF320 files from `~/.config/vf320/`. The usual
`XDG_CONFIG_HOME` convention and a `VF320_CONFIG_DIR` override are supported.
Use mode 0700 for the directory and 0600 for its files.

| File | Used by |
|---|---|
| `identity`, `identity.pub` | `host/lux` and SSH provisioning |
| `root.password` | Personal root login and older password-based deploy tools |
| `sudo.password` | Local `scratchpad/askpass.sh` for administrator operations |
| `wifi.conf` | Personal wpa_supplicant profile |
| `debian-host-keys/` | Optional OpenSSH host identity to preserve on a personal Debian USB reinstall |
| `wifi.mac` | Optional identification of the device for `scripts/vf320sh.py --discover` |

`distro/build-rootfs.sh` creates a generic image with locked root password,
empty network configuration and no personal SSH key. For your own unit,
`VF320_PRIVATE_IMAGE=1 distro/build-rootfs.sh` reads the separate credential
files and places the personalized image in the private directory under `images/`.
