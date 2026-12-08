# audio1 probe drain correction — 2026-11-16

The first live audio1-r3 zero-sample run submitted12000 frames and the module
reported produced=published=consumed=12000, then closed/muted normally. The old
userspace probe nevertheless exited1 with `Broken pipe`. The live test
was run separately; this note covers host investigation and builds.

Exact kernel behavior explains a probe error without guessing a DMA failure:

- `sound/core/pcm_lib.c:snd_pcm_update_state()` calls `snd_pcm_drain_done()` when
  a DRAINING playback stream becomes empty, then returns `-EPIPE`.
- `sound/core/pcm_native.c:snd_pcm_drain()` first updates the hardware pointer
  and returns that negative result directly. With `O_NONBLOCK`, its later path
  returns `-EAGAIN` unconditionally, including after SETUP. Repeating DRAIN until
  ioctl returns0 is therefore not a valid completion algorithm here.
- The12000-frame signal has a224-frame final partial period. That tail can finish
  without a new256-frame period notification; the user's pointer/status query
  can perform the final normal DRAINING→SETUP transition.
- DRAIN also converts an existing XRUN to SETUP. Merely ignoring EPIPE or accepting
  SETUP+equal pointers would hide a real error. STOP leaves ALSA's accumulated
  `hw_ptr` and `appl_ptr` available for readback.

`src/audio_probe.c` now reads status before drain and rejects XRUN. It issues one
DRAIN request, observes DRAINING, and then polls STATUS every1ms. Success requires
SETUP and `hw_ptr==appl_ptr==12000`. An immediate SETUP without the DRAINING witness
is conservatively rejected as ambiguous; this may reject a very fast legitimate
completion, but cannot claim success after a hidden initial XRUN. Later XRUN,
short pointers, ioctl errors, interrupts and deadlines remain failures.

One-millisecond observation also stays below the existing driver's10ms stalled
DMA guard; the old probe slept10ms between DRAIN calls. No kernel, DMA recipe,
waveform, amplitude limit, duration, UART operation or mixer policy changed.
Afterward the same cleanup drops/closes PCM and disables Playback Switch.
The new output records stage, last ALSA state/pointers, observed-DRAINING flag
and initial DRAIN errno. The original overall deadline remains1500ms.

Focused regression executes the real probe through a fake syscall boundary.
Before the fix its normal-drain case reproduced `Broken pipe`/exit1. Seven
scenarios now pass in native, ASan/UBSan and static MIPS/QEMU builds: normal drain,
initial XRUN, XRUN racing into SETUP, later XRUN, incomplete final pointers,
stalled drain and failed status ioctl. Cleanup is checked for every path.
Independent review ran the same source separately and confirmed the exact kernel
status/STOP contract. The waveform selftest still reports peak<=127 after the
mandatory driver limiter,997Hz,250ms.

Separate artifact, without changing r3:

```text
package/audio-probe-drain1-20261116/vf-audio-probe
SHA256 0a75997bffbfc78f1cbb9dc6ce3d7bae1d735f782db94f6a288dee343ac2f3ec
manifest.json SHA256 cf05a06e0759c3800e50450098ada4ef02d154ff0121d8e6a89a4064c46078aa
```

Root verified the separate binary on the projector through `vf320sh.py`.
The live zero-PCM run passed:

```text
drain state=1 hw_ptr=12000 appl_ptr=12000 observed_draining=1 initial_errno=11
frames=12000 result=0 stage=drain; PCM closed, Playback Switch off
silence_rc=0
```

Post-test inspection confirmed Switch0, opened0 and running0. The driver's
cached `consumed` was11984 while ALSA's actual hardware pointer was12000: STATUS
can stop DMA before the next timer tick updates that cached counter. Completion
uses the direct ALSA pointer readback and observed DRAINING→SETUP transition.
This validates only zero PCM playback and completion; Linux audible output has
not been tested. Root handles any installed-binary replacement with an old-binary
backup. The frozen r3 and separate probe package remain unchanged.

Initial live logs: `scratchpad/boot-uart-sound-20261115/audio1-alsa-initial-inspect.log`
and `audio1-alsa-after-silence.log`. Independent review/build outputs are under
`scratchpad/boot-uart-sound-20261115/drain-independent-review/`.
Successful live evidence:
`scratchpad/boot-uart-sound-20261115/audio1-alsa-drain1-live.log`.

```sh
make check-probe
python3 package_probe.py  # refuses to overwrite the completed artifact
```
