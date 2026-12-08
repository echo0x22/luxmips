# Linux companion owner

Host implementation, 2026-11-16. `vf-companiond` and `vf-companionctl` are built
as a **separate userspace addon**; audio1-r3 is immutable. No install, init hook,
USB access, target UART access or acoustic trial was part of this work.
Production startup is **passive/quarantined**: the hardware epoch is unresolved,
and C7/C8 requests send zero UART bytes. There is no force-fresh flag, timeout
retry, automatic Bluetooth mode, notification or startup sound.

## Evidence for the unresolved epoch

The exact RT driver `SDK-rtos/components/bluetooth/source/ac6955f/ac6955frt.c`
has a `bluetooth_factory_reset()` stub returning 0. Its `poweron` sends wire
0x02; the receive path accepts essentially any packet as device existence.
`poweroff` sends 0x03, without demonstrated MCU reset/queue-clearing semantics.
The 0x44→0x45 exchange reports connection status, not an ordered ACK barrier.
The true golden DTS Bluetooth node contains only `/dev/uart1` and status; no
reset GPIO was found. Other SDK chip variants implement different reset
commands, but that does not establish support on this exact AC6955F firmware.
The golden-firmware reverse engineering independently found no proven reset/ready contract.

An old generic ACK cannot be disambiguated by reopen, flush, silence, a process
ID, local request ID, or ordinary status reply. The runtime does not turn those
into a fresh epoch. Native/sanitizer/MIPS tests create new PTYs and grant a
simulated fresh endpoint **only in `owner_fixture`**, which is never packaged.
This exercises the real control/ACK/deadline implementation without claiming
that hardware freshness has been established.

## Implemented ownership and fallback

`vf-companiond --audit` is read-only and does not open a tty. It verifies root,
the exact audio1 kernel, DT `serial1`→`0x18818600`/12 bytes, ttyS1 device 4:65,
absence from `/proc/consoles`, and existing process file descriptors. An opaque
or excessively large process inventory fails closed.

`--foreground` repeats the checks, obtains a nonblocking process lock under
root-owned 0700 `/run/vf320-companion`, opens only target `/dev/ttyS1`, sets
`TIOCEXCL`, and verifies `TIOCGSERIAL` line 1/MMIO 18818600/regshift 0. It audits
open descriptors again, sets/readbacks 115200 8N1 raw, disables software/hardware
flow control and HUPCL, and never uses B0, BREAK, modem-control ioctls, ttyS0 or
the host FTDI. The descriptor stays open until shutdown. `TIOCEXCL` neither
evicts previous openers nor prevents privileged code bypassing it, so root must
also audit installed startup scripts/services before launching the owner.

The pinned audio1 initramfs mounts proc/sys/dev and switches into Debian or
LuxMIPS `/sbin/init`; it contains no ttyS1 writes. The installed roots remain to
be audited. Older `S44sound`/Debian scripts are not owners: they have blind UART
writes and C7=1 incorrectly labelled unmute. This addon does not reuse or alter
those older baselines.

Startup, rejected control requests, protocol failure, lost reply and graceful
shutdown attempt a local ALSA fallback. It requires audio1 and card 0
`VF320`/`snd-vf320`, writes `PCM Playback Switch=0` and reads it back. No volume
increase or PCM is created. `local_mute_result=0` means that control readback
succeeded; it **does not mean DMA was stopped or silence was heard**. Missing
ALSA, wrong card, or ioctl failure remains an explicit error. The PCM-owning
client must stop/close its stream; the companion daemon cannot close another
process's fd. SIGKILL/power loss cannot run userspace cleanup.

The verified-epoch core uses the existing library with one outstanding request,
500 ms deadline and permanent poison after timeout/NACK/partial TX or premature
ACK. Source changes require a prior confirmed mute; unmute additionally requires
a confirmed source and successful local fallback. A fault clears the known
companion/source state. Lost unmute replies and graceful shutdown attempt a
separately ACKed mute only if the epoch remains healthy; a poisoned epoch never
claims that a later mute was acknowledged. Production cannot enter this verified
branch until a reviewed hardware proof provider is implemented.

## Local IPC contract

One `SOCK_SEQPACKET` request/reply on
`/run/vf320-companion/control.sock`, mode 0600; server authenticates root through
`SO_PEERCRED`. At most four clients, 64-byte requests, 250 ms from acceptance
until processing starts. A scheduler pause or previous 500ms UART request may
expire a queued RPC; it then gets `deadline` without executing its command.
The client uses a 3000 ms overall deadline and never retries. Send exactly one
ASCII packet, with no trailing NUL/newline:

```text
VFCP/1 status
VFCP/1 local-mute
VFCP/1 mute
VFCP/1 select-fiber
VFCP/1 select-aux
VFCP/1 unmute
```

JSON replies have `schema=1`, `result` (0 or negative **target** errno), stable
`error`, `instance` (local pid/monotonic startup identity), `transaction_id`,
`epoch`, `epoch_proof`, `companion_muted` (-1 unknown/0/1), `source`,
`local_mute_result`, parser/event counters, `wire_result` (null before a wire
transaction), and `acoustic_verified=false`. Counters/events disclose command
and length only, never Bluetooth names/MACs/payloads. `instance` and
`transaction_id` are local correlation, not protocol sequence or epoch proof.
`local_mute_result` is the most recent attempt, not continuous ALSA observation.

Use `error` across architectures: Linux MIPS errno numbers can differ from host
errno. Defined values are `ok`, `epoch-unverified`, `epoch-poisoned`, `deadline`,
`sequence-required`, `invalid-request`, `request-too-large`, `negative-ack`,
`incomplete-input`, `io-or-backend-error`. Quarantine returns `epoch-unverified`
for C7/C8; this is unavailable control, not ACK or acoustic silence. A future
HDMI coordinator should preserve its source-generation token and consume
terminal results without retrying after uncertain completion. The source CLI
now shares a [typed client library](CLIENT_API.md) with that integration boundary;
the frozen20261116.1 addon is unchanged. The library distinguishes a terminal
negative owner reply from unknown completion after transport failure and does
not execute a shell.

## Root's next live proof steps

After optional USB installation and an intentional audio1 boot, use only
`scripts/vf320sh.py` for these on-device commands. First audit installed rc/init
links and services for ttyS1, including old sound/backlight scripts; no competing
writer may remain. Then:

1. Run `vf-companiond --audit`. It should report no existing owner and no tty open.
2. Launch one `vf-companiond --foreground` under the existing root-managed target
   session/service supervision. This addon contains no init/autostart hook.
3. Run `vf-companionctl status`; confirm unresolved epoch, companion mute unknown
   and no wire transaction. A second daemon must be refused. Load ALSA normally
   and run `vf-companionctl local-mute`; verify the separate driver readback.
4. Observe passive frame/event counters through a known controlled companion
   bootstrap. Separately recover and validate the exact reset/power domain or an
   ordered, uniquely identifiable protocol barrier, including bootloader traffic
   and late replies. **Counters or a generic ACK alone cannot complete this
   step.** Add a proof provider only when that evidence exists.
5. `vf-audio-probe --silence` remains independent of the missing proof. C7/C8 and
   `--quiet` wait for a verified epoch; their later order is mute→FIBER→unmute,
   bounded PCM probe, then mute, with local ALSA fallback on every failure.

## Host validation

Native and ASan/UBSan protocol/fd/owner tests pass. Static MIPS32r2 versions pass
under QEMU, including the actual daemon server and client on host PTYs. Ten PTY
tests cover quarantine/no TX, passive events/late ACK, 115200 mode, duplicate
owner, malformed IPC, explicit fallback failure, real client responses,
reset-on-restart refusal, timeout poison, UART hangup, disconnected unmute and
graceful shutdown remute, and request expiry after a process scheduling pause.
These are host mechanism tests, not target acceptance.

```sh
make check-owner
python3 tests/test_owner_pty.py --runner qemu-mipsel --fixture build/owner-mips/owner_fixture
```
