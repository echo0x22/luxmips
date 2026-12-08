# Linux capture boundary

`libvfcapture` and `vf320-capture` implement the standard Linux V4L2 single-plane
capture interface. They do not emulate HiChip ioctls or manufacture a capture
device. No `/dev/video*` node has been opened in this work. HC16xx receiver,
PHY/DDC, DMA/interrupt and display integration remain separate kernel work.

## Actual API

`include/vfcapture.h` provides:

- `open`, `probe`: verify capture/streaming capabilities, subscribe to source
  changes when supported, query digital timings and distinguish absent, unlocked
  and out-of-range signals. Source events can also be awaited before streaming.
- `start`: apply detected digital timings, negotiate an actual format, request
  three buffers, map/queue them and start streaming. Every returned format is
  checked; allocation is limited to four buffers and 16 MiB total.
- `wait`, `dequeue`, `release`: bounded polling, source-change events and borrowed
  frames with exact bytes/stride/colorimetry/field/timestamp metadata. Timestamp
  clock identity is preserved instead of assuming all timestamps are monotonic.
- `stop`, `destroy`: refuse teardown while a consumer holds a borrowed frame.
  A failed requeue consumes the consumer lease and leaves an explicit fault,
  allowing orderly cleanup. Closing the driver precedes final unmapping even
  after a failed STREAMOFF.

Each start has a generation. Each individual borrowed frame has a separate
lease id. Thus an old callback cannot release a newly dequeued frame that happens
to reuse the same buffer index within one running session. The caller must
serialize operations in one event loop.

Supported negotiated formats are YUYV, contiguous NV12, RGB32/BGR32 and MJPEG,
bounded to 1920×1080 and the pool budget. This is a capture-format list, not a
hardware-supported format claim. Multiplanar-only devices and unknown formats
return unsupported. Error-marked frames, including zero-length error frames, are
dropped/requeued without publishing pixels; other invalid bounds fault the stream
and never reach a consumer.

## CLI for later device validation

```sh
build/mips/vf320-capture --video /dev/video0 probe
build/mips/vf320-capture --video /dev/video0 frame \
  --format yuyv --width 1280 --height 720 --output /private/frame.raw
```

The frame command writes one raw payload into a **new** mode0600 file and prints
the negotiated format and timestamp as JSON. It never overwrites an existing
output. A signal change ends the operation with an error so a session controller
can renegotiate deliberately. There is no automatic node selection or launch.

These commands have not been run against the projector. The existing mainline
release does not yet provide the required HC16xx V4L2 capture driver.

## Validation

The actual adapter calls are exercised through injected POSIX/ioctl operations
in `tests/test_capture.c`; the fake operates only on host-allocated buffers.
Native, ASan/UBSan and static MIPS/QEMU tests pass for format/pool bounds,
first/second frame ownership, stale callbacks, source-change events, mapping and
queue failures, corrupt/empty frames, failed STREAMOFF and missing signal.
This is API/control-path validation, not hardware DMA or HDMI playback evidence.

The HDMI source evidence is in
`../../../analysis/golden_reverse/porting/hdmi/`. A bounded relocation-normalized
matcher finds 59 unique instruction matches in a 113-function SDK HDMI call
graph, plus facade matches. SDK/golden differences are retained explicitly.
