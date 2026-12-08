# Typed companion client for HDMI workers

`include/vfcompanion_client.h` and `libvfcompanion_client.a` expose the same
bounded IPC exchange and strict reply parser now used by the source CLI.
This source-level integration does not change the frozen audio1-r3 kernel or
`package/companion-owner-20261116.1.tar.gz`. Its schema1 owner is compatible with
the new library; no owner protocol, UART, init hook or firmware change is needed.

The default endpoint is `/run/vf320-companion/control.sock`, peer uid0. The
endpoint struct accepts an explicit socket path/uid for local fixture tests.
`SO_PEERCRED` authenticates that uid. The JSON owner PID is checked for internal
consistency with its instance string, not equated with the client namespace's
peer PID. Instance `{pid, started_ms}` and `transaction_id` are local owner
correlation, never proof of a fresh hardware epoch.

## Completion ownership

Call `vfcc_exchange` on one dedicated worker with the HDMI action's absolute
`CLOCK_MONOTONIC` deadline. It accepts a remaining budget up to3000ms, sends at
most one request, and never retries. Do not block the HDMI main event loop.
The coordinator retains its generation/sequence token until the worker reports
the following typed result:

| Delivery | Meaning | Coordinator treatment |
|---|---|---|
| `VFCC_NOT_SENT` | No send was attempted | A local terminal failure may finish that action. |
| `VFCC_MAY_HAVE_EXECUTED` | Send was attempted, but no valid terminal reply is known | Keep completion unknown; never turn the transport error into an ordinary `vf_hdmi_complete` or retry. |
| `VFCC_TERMINAL_REPLY` | Strictly validated owner response | May deliver the terminal owner result with the original generation/sequence token, including negative results. |

The function returns0 only in the third case. A negative owner result remains
inside `outcome.reply`; transport/parser errors are the function's negative
return. `started_ms`, `finished_ms`, `deadline_ms` and `terminal_late` preserve
timing. A received valid reply remains useful for cleanup if parsing or a
scheduler pause finishes late. The caller must apply its original action
deadline/generation checks; library confirmation does not bypass them.

For MUTE/UNMUTE/source actions, `vfcc_companion_confirmed(&outcome)` requires the
exact requested control operation, a verified epoch/proof, successful wire
result and matching companion state. It rejects status, local ALSA mute,
quarantine and unknown transport completion. It does not prove acoustic output.
Use `vfcc_error_errno(reply.error)` only after a terminal reply to translate the
stable error enum into the caller's local errno. `target_result` is diagnostic
because MIPS errno numbers differ from host errno.

Worker-result handling, with coordinator queueing left to its owner:

```c
struct vfcc_endpoint endpoint = { VFCC_DEFAULT_SOCKET, 0 };
struct vfcc_outcome outcome;
int transport = vfcc_exchange(&endpoint, operation, action.deadline_ms, &outcome);

if (outcome.delivery == VFCC_MAY_HAVE_EXECUTED) {
    /* Queue UNKNOWN with the original action token; do not complete or retry. */
} else if (outcome.delivery == VFCC_NOT_SENT) {
    /* Queue the local negative transport result as terminal, no command sent. */
} else {
    /* transport==0; preserve owner instance and the original action token. */
    int terminal = vfcc_error_errno(outcome.reply.error);
    if (!terminal && !vfcc_companion_confirmed(&outcome))
        terminal = -EPROTO; /* A snapshot/local mute is not control confirmation. */
    /* Queue terminal, instance, transaction_id and terminal_late to coordinator. */
}
```

There is no automatic recovery for unknown completion. An instance change,
deadline, poisoned epoch or stale action token cannot silently regain ownership.
The existing coordinator's explicit cleanup/quiescence boundary remains required.
Production owner20261116.1 is quarantined: C7/C8 return terminal
`VFCC_ERROR_EPOCH_UNVERIFIED`, even when local ALSA Switch-off succeeds.

## Parser and checks

The parser accepts at most1023 bytes, requires all19 schema1 fields exactly once,
and rejects extras, unknown enums, type mismatches, integer overflow, inconsistent
PID/instance, trailing data, embedded NUL, acoustic=true and inconsistent epoch
states. Field order and JSON whitespace may vary. Wire strings are the owner's
ASCII vocabulary; escape sequences are rejected. No heap allocation, shell,
UART, global mutable parser state or persistent socket is used.

Native and ASan/UBSan tests cover24 malformed mutations, all truncated prefixes,
UINT64 limits, zeroed output after failure, stable target/host errno mapping,
credential rejection, terminal negative response, disconnect, malformed/oversize
response and timeout after send with unknown completion. Static MIPS32r2 versions
run under QEMU. The new CLI also passes all10 existing owner PTY integration
tests. Independent review is recorded in
`scratchpad/boot-uart-sound-20261115/client-independent-review/REVIEW.md`.

```sh
make check-client check-owner
# The cross-build output for the HDMI integration:
# build/owner-mips/libvfcompanion_client.a
```

The HDMI integration owns the worker adapter and generation/sequence integration;
this facade has no dependency on `vfhdmi.h` or media source policy.
