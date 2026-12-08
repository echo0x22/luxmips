# UltraUpgrade release workflow

`scripts/ultraupgrade.py` is the host-side release orchestrator for the VF320. It
uses one signed-off manifest format for factory HCRTOS OTA images, paired Linux
kernel releases, driver modules, and normal Prism packages. It never discovers
or writes USB media.

## Manifest schema 1

```json
{
  "schema": 1,
  "release_id": "2026.10.10-testing.1",
  "channel": "testing",
  "board": "HC16D3100V10",
  "components": [
    {
      "name": "factory-hcrtos",
      "kind": "hcfota",
      "path": "artifacts/HCFOTA.bin",
      "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
      "size": 12345678
    },
    {
      "name": "linux-system",
      "kind": "linux-prism-bundle",
      "path": "artifacts/linux-system.tar",
      "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
      "size": 23456789
    },
    {
      "name": "luxtools",
      "kind": "prism-package",
      "path": "packages/luxtools.prism",
      "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
      "size": 34567
    }
  ]
}
```

`channel` is `stable` or `testing`. `board` is exactly `HC16D3100V10`.
Release IDs and component names are safe slugs. Component paths are relative
POSIX paths below the manifest directory. Names are unique, and every size and
lowercase SHA-256 must match before a plan or apply can continue.

## Hosted rolling releases

Publish `release.json` and its artifacts under one HTTP(S) directory tree. A
channel can expose a stable URL such as `releases/testing/release.json` while
each manifest carries a unique `release_id`.

```sh
scripts/ultraupgrade.py fetch \
  https://repo.example/vf320/releases/testing/release.json \
  --out scratchpad/releases/2026.10.10-testing.1
```

`fetch` downloads the manifest and only its named relative artifacts, enforces
bounded downloads, then performs the same schema, size, hash, HCFOTA, and Prism
validation as `plan`. It builds a sibling temporary directory and atomically
renames it to `--out` only after validation. On failure, neither the final
directory nor a partial staging directory remains.

## Offline plan

```sh
scripts/ultraupgrade.py plan scratchpad/releases/2026.10.10-testing.1/release.json
scripts/ultraupgrade.py plan release.json --component linux-system
```

`plan` is offline. It verifies all components unless one or more `--component`
selectors are supplied, then prints the exact route for each selected item:

- `hcfota` -> HCRTOS HTTP `/upload_submit` or checked Telnet `otapush`
- `linux-prism-bundle` -> `linux:ssh-or-uart`
- `prism-package` -> `linux:ssh-or-uart`

An HCFOTA plan validates both CRCs, both declared lengths, the board, compression
mode, entry-table count, payload extents, and every enabled normal flash entry
against the known 16 MiB VF320 partition map. The plan also reports whether an
enabled bootloader entry targets offset zero. Whole-chip erase flags, version
check/update bypass flags, enabled non-NORMAL entries, and enabled targets other
than SPI NOR are rejected before any device request.

## Factory HCRTOS apply over WiFi

Set `VF320_IP` to the projector's current address in the router's DHCP list or
its network settings. If its MAC is configured locally, the host can obtain it with
`VF320_IP=$(scripts/vf320sh.py --discover --interface wlan0)` (use the LAN interface).
The HTTP route uses the casting UI's web service:

```sh
scripts/ultraupgrade.py apply release.json \
  --component factory-hcrtos --transport http \
  --host "$VF320_IP" --http-port 80
```

Before uploading, the command reads `/setting_get` and requires product
`HC16D3100V10`. It compares the current device version with the HCFOTA version
and requires the release version to be newer. It then performs one raw POST to
`/upload_submit`. There is no automatic retry and no request after the upload
because an accepted image may reboot the projector.

When that HTTP service is unavailable, use the HCRTOS Telnet shell instead:

```sh
scripts/ultraupgrade.py apply release.json \
  --component factory-hcrtos --transport telnet \
  --host "$VF320_IP" --telnet-port 23
```

The Telnet route performs the same manifest, hash, board, HCFOTA structure,
partition, and bootloader-policy checks before connecting. Its preflight runs
HCRTOS `uname` and requires the exact board token `HC16D3100V10`. HCRTOS does
not expose an independently trustworthy installed-version value through this
shell route; the already validated image keeps both native version checks
enabled, so the native updater enforces its version.

The host issues exactly one size-qualified `otapush`, waits for the matching
streaming-ready line before sending bytes, and uses bounded binary sends. The
flash-result wait is bounded at 600 seconds by default because an 11 MiB image
can take longer than 90 seconds. Success requires both `hcfota returned 0` and
`OTA OK`. Timeout, a nonzero return, `OTA FAILED`, or connection loss before
both success markers is a failure with no automatic retry.

An HCFOTA containing an enabled entry at flash offset zero additionally requires
the explicit flag:

```sh
scripts/ultraupgrade.py apply release.json \
  --component factory-hcrtos --transport telnet \
  --host "$VF320_IP" --allow-bootloader
```

## Linux apply over SSH or UART

SSH uses the external OpenSSH clients with key authentication in batch mode and
`StrictHostKeyChecking=accept-new`:

```sh
scripts/ultraupgrade.py apply release.json \
  --component linux-system --transport ssh \
  --host vf320.local --ssh-user root --ssh-port 22 \
  --identity ~/.ssh/vf320
```

UART uses `vf320sh.UartTransport`, preserving its DTR/RTS-safe open and FIFO-safe
send behavior:

```sh
scripts/ultraupgrade.py apply release.json \
  --component linux-system --transport uart \
  --uart-port /dev/serial/by-id/usb-FTDI_FT232R_USB_UART-if00-port0
```

Both routes run a checked `uname -s` and require the exact `Linux` result before
creating a stage or transferring bytes. Files stage under
`/var/lib/prism/ultraupgrade/<release_id>`, never `/tmp`. A transfer first writes
a same-directory temporary file, verifies SHA-256 on the projector, and only
then renames it to its stage name. Shell command exit codes are carried in a
random standalone result line so echoed UART input cannot be mistaken for a
successful command.

SSH file transfer asks OpenSSH for its legacy SCP protocol (`scp -O`), which is
compatible with the projector's Dropbear server even when it has no SFTP
subsystem. SHA-256 verification and same-directory rename remain mandatory.

A single `prism-package` component must have a normal userspace Prism class. It
is installed with `prism install-file` after verified transfer.

## HCRTOS auto transport (2026-10-10)

Use `--transport auto --host <projector-ip>` for `hcfota` components:
`ultraupgrade.py` probes HCRTOS HTTP `/setting_get` first and, only if
the connection itself is unavailable, uses the board-checked native
Telnet/vsh `otapush` path. It selects a transport **before transmitting
any OTA image**. An HTTP board/version rejection or a failed upload must
never trigger another transmission through Telnet. Explicit `http` and
`telnet` remain available. Keep `--allow-bootloader` for boot images.
Four regression tests cover routing, refusal, and absence of auto-retry.


## Linux system bundle layout

A `linux-prism-bundle` is an uncompressed or compressed tar archive with this
fixed file layout:

```text
kernel.prism
modules/*.prism
packages/*.prism
```

`kernel.prism` is required exactly once and has `Class: kernel`; it contains the
paired `vmlinux.uImage` and `dtb.bin` consumed by `prism kernel-install`.
`modules/*.prism` packages have `Class: driver`. Both classes declare the same
singleton `Kernel-Release`. Every module file lives below that release's
`/lib/modules` or `/usr/lib/modules` directory and every `.ko` is an ELF32
little-endian MIPS object whose `.modinfo` vermagic begins with that exact
release. The kernel uImage must pass its header/data CRCs, identify itself as a
gzip Linux/MIPS kernel, use the VF320 load and entry addresses, and contain the
same Linux release after bounded decompression. The DTB must have a valid FDT
header and totalsize.

Every inner Prism archive is checked before transport: unique manifest and
`data.tar.gz`, singleton metadata fields, compressed-payload SHA-256 and size,
safe member paths and types, exact agreement with manifest `F/D/L` rows, modes,
symlink targets, and each regular file's SHA-256. Optional `packages/*.prism`
entries have normal userspace classes. Tar special files, duplicate members,
path traversal, and any other outer member name are rejected.

After verified staging, bundled `Requires` relationships are topologically
sorted. Ordinary packages install first, drivers second, and the paired
kernel/DTB package last. Dependency cycles and an ordinary package depending on
a bundled driver are rejected during planning:

```text
prism install-file packages/*.prism
prism install-file modules/*.prism
prism kernel-install kernel.prism
```

The workflow reports host-side validation and transport command results. Hardware
boot success, WiFi reconnect, and projector output still require a live check
after the selected component finishes.
