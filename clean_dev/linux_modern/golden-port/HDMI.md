# HDMI source lifecycle and V4L2 ownership

`libvfhdmi.a` implements source switching as a finite state machine.
`libvfhdmi_capture.a` connects it to the real Linux V4L2 adapter in
[CAPTURE.md](CAPTURE.md). Native, ASan/UBSan and static MIPS/QEMU tests pass.
Tests inject ioctl results and allocated frame buffers; **no HDMI node has been
opened and no physical HDMI playback has been demonstrated**. HC16xx video,
PHY, display and audio-route drivers remain separate work.

This is a reusable backend, not a session daemon or product UI. The existing
`vf320-ui` harness does not call it yet. No autostart, device opening, audio IPC
or framebuffer presentation is hidden in these libraries.

## Provenance and deliberate changes

Golden start `0x801ae36c`, stop `0x801ae4a8`, pause `0x801ae5d4` and resume
`0x801af1f8` establish distinct connection, delivery and buffer lifetimes.
Resume can return zero without starting delivery; Linux therefore does not
derive readiness from a successful start/resume call. The first renderer
acknowledgement is required before the policy permits unmute. Function evidence
is in [`analysis/golden_reverse/porting/hdmi/README.md`](../../../analysis/golden_reverse/porting/hdmi/README.md).
This state machine is original Linux code; its timeout, generation and lease
contracts are improvements, not claims of instruction equivalence.

With audio enabled, selection proceeds through confirmed mute, stop/drain,
signal probe, capture start, first presented frame, and confirmed unmute. No
signal leaves the source selected and probes at a bounded interval. A source
change invalidates the generation and repeats acquisition. Selecting an already
selected source is idempotent. Neither `playing` nor an audio completion proves
physical panel output or acoustic output.

## Portable policy interface

[`include/vfhdmi.h`](include/vfhdmi.h) is a single-event-loop API. The caller
supplies monotonic milliseconds; decreasing time is an error. Defaults are
1000 ms per operation, 1000 ms to drain a busy stop, 3000 ms for first frame,
250 ms between no-signal probes and 10 ms between busy-stop attempts.

- `vf_hdmi_request` returns a generation; `vf_hdmi_changed` invalidates the old
  generation when a mode/signal event arrives.
- `vf_hdmi_next` hands out at most one outstanding action, tagged with operation,
  generation, sequence and deadline. `vf_hdmi_complete` accepts its terminal
  result. Acceptance into a backend queue is not a terminal result.
- `vf_hdmi_tick` advances deadlines without dispatching an operation.
  `vf_hdmi_presented` confirms the first frame for the current generation.
- `vf_hdmi_snapshot` reports phase, stable failure category, original backend
  error, cleanup error, pending action and uncertain resource ownership.

Cancellation invalidates results for presentation and unmute while retaining
ownership of the old operation. A timeout never frees an in-flight resource or
forgets an outstanding action. A late successful start is stopped. A late
already-dispatched unmute is followed by mute; instantaneous physical
cancellation is not claimed. Failed/timed-out mute is not automatically retried
on a potentially quarantined companion link.

`STOP -EBUSY` is retried only until the drain deadline. Other stop failures keep
resource ownership uncertain. Destroy refuses pending operations or possible
active capture. `vf_hdmi_backend_quiesced` is an explicit assertion by an owner
that has actually closed/drained the backend, never a timeout shortcut; it makes
no audio-mute claim. Counter exhaustion fails rather than reusing a token.

## V4L2 bridge

[`include/vfhdmi_capture.h`](include/vfhdmi_capture.h) consumes an idle,
unborrowed `vf_capture` object on successful creation. The caller explicitly
opens the capture node. `vf_hdmi_capture_step` performs at most four operations,
uses nonblocking polling, and returns either no output, one frame lease or one
typed audio demand. Actual ioctl latency is checked after each operation; this
does not make a blocking kernel driver preemptible.

The bridge requires digital timings and uses the current locked dimensions with
an explicitly selected YUYV, NV12, RGB32, BGR32 or MJPEG format. The underlying
adapter bounds format sizes and the total MMAP pool. A source-change event is
consumed before any unmute demand is dispatched. A frame dequeued after the
first-frame deadline is returned immediately, without handing it to the UI.

Exactly one frame can be held by the renderer. The delivery contains a source
generation plus the V4L2 generation, lease id, index and data pointer. Release
checks these before returning the real lease; a duplicate old callback cannot
release a newer frame occupying the same buffer slot. Release takes presentation
status `0` (not shown), `1` (shown), or a negative display error. It returns the
buffer before confirming presentation. Old frames can finish releasing their
own leases but cannot unmute a newer source.

The default is **video only** (`audio_enabled = 0`): no mute/unmute demands and
`audio_muted = -1`. The capture backend must not enable an audio route in that
mode. With audio enabled, the caller must dispatch MUTE/UNMUTE through the single
audio owner and return a terminal result using the exact action token. Missing
or quarantined audio support is an error, not a successful mute. The companion
contract is in [`audio-port/COMPANION_RUNTIME.md`](../audio-port/COMPANION_RUNTIME.md);
its typed client is now available through the bounded worker in
[HDMI_AUDIO.md](HDMI_AUDIO.md). The session coordinator/UI is not connected yet.
Do not spawn the CLI as a lifecycle backend or introduce a second UART owner.

To shut down, request off, keep stepping, and return outstanding renderer/audio
callbacks. Destroy requires an off/failed phase and no borrowed/pending work.
After a failed STREAMOFF it can close the descriptor before unmapping, then
release the policy. Descriptor closure makes no companion-mute claim.

## Verification and current limits

`tests/test_hdmi.c` covers signal loss/recovery, first-frame/audio ordering,
idempotent selection, generations, duplicate/foreign/late completions,
cancellation during start/unmute, deadline retention, stop lease pressure,
audio failure, monotonic time and explicit backend quiescence.
`tests/test_hdmi_capture.c` exercises the lifecycle through the actual V4L2
adapter with injected Linux ioctls: held-frame source changes, release
correlation, quarantine errors, event-before-unmute ordering, slow STREAMON and
DQBUF crossing deadlines, QBUF/STREAMOFF failures, and ownership transfer.

Build and run with `./build.sh host`, `./build.sh sanitize`, `./build.sh mips`.
No speedup has been measured. HPD/EDID coordination, PHY lock, actual capture,
renderer/display integration, session-level owner coordination and HDMI audio PCM routing
remain open. The DDC core in [DDC.md](DDC.md) is a separate disabled kernel
candidate and is not silently enabled by source selection.

`libvfhdmi_phy` now implements register-field decoding and a bounded calibration
counter classifier in [`include/vfhdmi_phy.h`](include/vfhdmi_phy.h). It performs
no MMIO. The register decoder matches1,758 executions of actual golden leaf
instructions under synthetic snapshots. Classifier tests cover all65,536
counter values, ambiguity, noisy windows and invalid inputs natively, with
sanitizers and under MIPS/QEMU. The public21-row table is hash-bound to golden.
These are reusable building blocks, not PHY initialization or acquisition.
An explicit depth means a verified transport scaling depth; YUV422 component
depth by itself must not select a deep-color transport ratio. No single status
field or classified clock is promoted to a fully acquired video signal.

The same library now includes the finite register timing sampler documented in
[HDMI_MEASURE.md](HDMI_MEASURE.md). It preserves proven selector ordering and
100 ms dwell intervals while allowing the caller's event loop to continue.
Generation changes, signal loss and I/O errors restore owned selector bits;
failed restoration retains ownership. It is tested with injected registers,
not yet connected to a physical HC16xx capture driver.

[HDMI_EQ.md](HDMI_EQ.md) describes the same library's bounded three-channel
equalizer sweep. Its histogram arithmetic and exact ordered register operations
are compared with original golden instructions; analog preparation and physical
PHY/channel-lock acceptance remain open.

The new [calibration operation](HDMI_CALIBRATE.md) connects the public rate
parameters, analog-profile writes, EQ sweep, per-lane pulses and channel-lock
observation. Its deadlines and reset ownership are explicit. The caller still
must supply real PHY reset/initialization, clocks and interrupt/HPD ownership;
physical calibration and capture remain unvalidated.
