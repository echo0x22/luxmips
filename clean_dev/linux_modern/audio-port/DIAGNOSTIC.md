# Explicit SPO audio diagnostic

2026-11-16: host native, ASan/UBSan and static MIPS/QEMU tests pass. Independent
review reproduced and verified the fix for a late PCM enable during guardian
cleanup. **No acoustic or device validation of this diagnostic has happened.**
Frozen audio1-r3, owner and userspace addon packages remain unchanged.

`vf-companion-audio-diag --spo-preview` is an explicit, one-shot diagnostic,
separate from the production companion daemon. Production still refuses C7/C8
without a verified hardware epoch. This diagnostic always reports companion
outcome UNKNOWN and cannot grant a fresh epoch or update production state.

The same reviewed owner entrypoint checks exact kernel release, serial1 DT
address `0x18818600`, device 4:65, absence from `/proc/consoles`, existing openers,
private runtime lock, TIOCEXCL and TIOCGSERIAL. It configures 115200 8N1 without
B0, DTR/RTS, BREAK or reset. This is cooperative ownership against other root
programs. An existing daemon or ttyS1 opener causes refusal; it is never killed.

The fixed sequence is C7=1, C8=1 (FIBER), C7=0, then one 250 ms/997 Hz stereo
preview. PCM uses the embedded, release-allowlisted drain1 probe. There is no
external executable lookup. The hardware driver still limits every sample to
128; this waveform's final magnitude is at most 127. Logical mixer 100 selects
the already-calibrated hardware target 255; it does not bypass the PCM limiter.
There is no power, A2DP, arbitrary command, configurable gain or duration flag.

Each wire frame has at most 150 ms and no retry after partial or failed TX. Local
queue acceptance is distinct from a companion ACK. Only checksum-valid generic
ACK frames are recorded; other packet contents are ignored. ACK absence,
duplicates and status bytes remain observations, not correlated confirmations.

Before any UART TX, a guardian is forked and closes its UART descriptor. It
owns/reaps the PCM child, independently monitors parent EOF and a 1500 ms deadline,
and mutes ALSA before termination **and again after termination**. The second
verified mute closes a reproduced race in which PCM configuration could enable
the switch after the first mute. The child resets inherited signal handlers.
Normal probe cleanup DROPs/closes PCM and disables Playback Switch. Guardian
cleanup also works if the owner is killed. `pcm_reaped=1` requires actual
waitpid; an uninterruptible kernel task is never claimed to be reaped. Runtime
lock inheritance retains cooperative ownership until children have exited.

## Root's live procedure

All target execution must go through `scripts/vf320sh.py`. This package
is host work only. Stage this package's verified binary at a temporary
path and compare its SHA256 before executing; no install or autoload is needed.
Do not combine preparation and preview into an unattended retry loop.

1. Confirm release is exactly `7.4.0-rc2-vf320-audio1` or
   `7.4.0-rc2-vf320-audio1-uart1`; matching `snd-vf320` is loaded.
2. Read `/proc/asound/card0/vf320`: PCM closed/stopped. Inspect with the separately
   staged `/usr/local/bin/vf-audio-probe.uart1 --inspect`: cardVF320,
   driver `snd-vf320`, Switch0. This versioned probe supports both releases.
3. Run `/tmp/vf-companion-audio-diag --selftest`, then `--audit`. Expected audit:
   result0, phase `existing-openers`, tty_opened false, wire_tx_bytes0,
   epoch `unresolved-hardware-epoch`. Any owner is a blocker until root explicitly
   and cleanly stops it. No implicit owner takeover.
4. Check the inherited T05 amplifier enable state read-only. The diagnostic and
   ALSA module do not configure it. See the source-backed register table below.
   A low or non-GPIO pin is a separate unresolved playback precondition.
5. With a listener present, root explicitly executes once:
   `/tmp/vf-companion-audio-diag --spo-preview`.
6. Read the full report, then repeat the versioned probe `--inspect` and proc
   state: Switch0, opened0, running0. If not, do not repeat preview; use the
   reviewed local ALSA mute owner operation and investigate the report first.

Expected normal local report includes:

```
diagnostic command=c7 value=1 accepted=10 result=0 confirmation=UNKNOWN
diagnostic command=c8 value=1 accepted=10 result=0 confirmation=UNKNOWN
diagnostic command=c7 value=0 accepted=10 result=0 confirmation=UNKNOWN
drain state=1 hw_ptr=12000 appl_ptr=12000 observed_draining=1 initial_errno=11
frames=12000 result=0 stage=drain; PCM closed, Playback Switch off
diagnostic cleanup_c7 accepted=10 result=0 confirmation=UNKNOWN
diagnostic result=0 pcm_armed=1 pcm_reaped=1 local_mute_result=0 guardian_first_mute=0 guardian_final_mute=0 accepted_bytes=40 ... companion_outcome=UNKNOWN epoch=unresolved-hardware-epoch
```

ACK count/raw last ACK may vary. Success means bounded local execution and
cleanup, not that the companion obeyed or a person heard sound. On transport
failure later frames are suppressed; on cancellation wire cleanup is skipped
while local mute/termination still run. Preserve failure logs and do not retry
automatically. A standalone `--audit` never opens UART or ALSA.

## T05 read-only preflight

| Physical address | Width | Expected inherited state |
|---|---:|---|
| `0x18800565` | 8 | `0xf0`: T05 GPIO function 0 with vendor drive settings |
| `0x18800354` | 32 | bit5 set: output latch high |
| `0x18800358` | 32 | bit5 set: output direction |
| `0x18800184` | 32 | bit24 set by vendor T00..T05 GPIO setup |
| `0x18800350` | 32 | bit5 high corroborates pad input, separate from latch |

Exact SDK source: `components/kernel/source/drivers/gpio/gpio.c`
(`gpio_configure`, `gpio_set_output`), `drivers/pinmux/pinmux.c`
(`pinmux_configure`); golden functions `80047690`, `80082868`, `800827c0`,
`80082518`. Golden unmute `8001cbb4` and initialization `8001e858` raise T05,
wait 1 ms, then send C7=0. Prior HCRTOS snapshot had mux f0, output 20,
direction 30; this is historical evidence, not the current Linux state.
SPO L05 is configured by the ALSA driver during PCM preparation.

## Host build and tests

`package_diagnostic.py` validates compiled production sources against the frozen
release-allowlist addon, builds a fresh static MIPS executable, checks ABI,
strips a copy, runs QEMU selftest, snapshots all sources and evidence, and
publishes only into a new immutable directory. It performs no target I/O.

Targeted fixtures cover invalid epoch, initial mute failure with no wire bytes,
fragmented/duplicate/malformed/private frames, exact command sequence, ACK
absence, disconnect before PCM, hung PCM deadline, owner death and deterministic
late re-enable after first guardian mute. Native and ASan/UBSan execute the
same fork/pipe ownership paths; MIPS/QEMU executes the compiled diagnostic and
waveform selftest. Independent race reproduction is recorded in
`scratchpad/boot-uart-sound-20261115/diag-mute-race-fixed.log`.
