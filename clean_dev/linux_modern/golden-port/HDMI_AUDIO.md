# HDMI callbacks through the single companion owner

`libvfhdmi_audio` runs the sibling audio port's typed client in one worker thread.
The main event loop submits a generation/sequence-tagged MUTE or UNMUTE action
and collects its result using nonblocking `pthread_tryjoin_np`. There is no UART
parser, shell subprocess, second serial owner or background service in this
library. The canonical client source is compiled read-only from `audio-port/`;
its protocol and parser are not duplicated.

The API is [`include/vfhdmi_audio.h`](include/vfhdmi_audio.h). The client contract
is [`audio-port/CLIENT_API.md`](../audio-port/CLIENT_API.md). Both use absolute
`CLOCK_MONOTONIC` milliseconds. One exchange is capped at 3000 ms even if the
policy deadline is longer. No automatic retry is performed. The worker reserves
128 KiB of stack (1 MiB in the ASan build), rather than the platform's default
thread stack. Creation only allocates local state and copies the endpoint path.

## Completion and ownership

`vf_hdmi_audio_submit` accepts at most one job. A negative return means no worker
or request was dispatched. Successful submission sequence numbers must strictly
increase. `vf_hdmi_audio_poll` returns zero while unfinished and one when a joined
thread's result is available; the join establishes synchronization before any
worker result is read.

The result retains the original HDMI action and complete typed owner outcome:

- `NOT_SENT`: completion is known; the local transport error can complete the
  policy action as a failure.
- `TERMINAL_REPLY`: completion is known even for a negative owner result. Stable
  error names are mapped to the caller's errno values; target errno numbers are
  retained only as diagnostic detail. Zero is returned to the policy only when
  the client independently confirms this exact C7 operation, verified epoch,
  wire result and expected mute state. Local ALSA mute is not companion proof.
- `MAY_HAVE_EXECUTED`: completion stays unknown. Leave the original policy action
  pending. The worker latches uncertain ownership, refuses further requests and
  refuses destruction. The policy's deadline does not make an unmute disappear.

A confirmed MUTE from this worker is required before dispatching UNMUTE.
Completed unmute from a different owner instance fails with `ESTALE`; repeated
or decreasing owner transaction ids fail with `EPROTO`. A new owner's confirmed
mute can establish fresh protocol knowledge. These checks detect lifecycle
inconsistency, but are not an atomic owner lease: the current owner request
protocol has no expected-instance field. A source coordinator must remain the
single lifecycle caller.

For known completion, feed `result.action` and `result.policy_result` to
`vf_hdmi_complete` or `vf_hdmi_capture_audio_complete`. The policy handles late
and canceled results, including a mute after a previously dispatched unmute.
For unknown completion, do not synthesize a failed terminal callback. Continue
the policy clock and expose the unresolved operation to the coordinator.

`vf_hdmi_audio_owner_quiesced` is an explicit assertion by an external owner that
the real pending request has actually drained. It only clears the worker's
latch. It does not resolve policy ownership, prove mute, reset hardware or
establish a new companion epoch. Closing a client socket, waiting a timeout or
receiving an unrelated status reply is insufficient. Destruction never cancels
a live pthread or silently discards an uncollected result.

## Current scope

Production `vf-companiond` still has an unresolved hardware epoch and returns
quarantine errors for C7/C8, with no wire TX. This adapter preserves that behavior.
No successful physical mute/unmute or acoustic output is claimed.

Companion C8 source preparation, ALSA PCM routing and source selection are
external prerequisites; this worker implements mute/unmute callbacks only. The
owner client's UNMUTE confirmation requires a known source. A session daemon,
route transaction and UI integration remain open. The default HDMI policy is
still video only until the real audio prerequisites are available.

`VF_AUDIO_CLIENT` defaults on in CMake; it builds `libvfcompanion_client` from
the sibling source and `libvfhdmi_audio`. Set it off only when building the
independent video/network/UI components without that sibling dependency.

## Verification

`test_hdmi_audio` uses the actual typed client, local Unix `SOCK_SEQPACKET`
endpoints and the real HDMI policy. Tests cover no server/no dispatch, quarantine
despite successful local mute, wrong terminal mute state, malformed/absent reply
after send, uncertain ownership retained through timeout, explicit fixture
quiescence, cancellation while unmute waits, owner restart, action replay and
owner-counter replay. Native, ASan/UBSan and static MIPS/QEMU executions pass.
The same native threaded suite also passes ThreadSanitizer.
Only the explicitly synthetic server emits verified-epoch fixtures. No device
endpoint or live companion owner is contacted by this suite.
