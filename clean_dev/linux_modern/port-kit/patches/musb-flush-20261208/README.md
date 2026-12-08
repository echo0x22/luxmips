# MUSB host TX flush fix (`musb-flush-20261208`)

Reasoning, trial plan and what to look for on the device:
`docs/linux/MUSB_FLUSH_2026-12-08.md`.

## Patch

**`0001-usb-musb-host-stop-a-NAKing-bulk-OUT-endpoint-before-flushing.patch`**
(`drivers/usb/musb/musb_host.c` only, +116 -25; mainline file, no glue change; third
version, 2026-12-08 afternoon)

- `musb_h_tx_flush_fifo()`: a FIFO that flushes on the first write is handled as
  before. Otherwise, on a bulk endpoint, arm a NAK limit of 2 (micro)frames in
  `TXINTERVAL` and poll every 100 us for at most 20 ms **without writing TXCSR** until the
  endpoint stops (NAKTIMEOUT, or RXSTALL/ERROR) or the packet goes out; flush it then with
  NAKTIMEOUT kept set (halted), restore `TXINTERVAL`. Only at the 20 ms deadline is a flush
  written to an endpoint that never stopped. Other endpoint types (no NAK limit) try the
  flush on each 100 us step, at most 20 ms. One rate-limited line (`fifo flushed after N
  us` or `fifo flush timed out after 20000 us`) replaces the `dev_WARN_ONCE` backtrace; the
  1 ms wait after a flush that took (45d73860530a) stays.
- `musb_schedule()`: a free TX endpoint whose FIFO is still not empty (a flush that timed
  out: e.g. a full-speed device behind the hub, whose NAKs raise no NAKTIMEOUT) is skipped
  while another endpoint can take the qh; bulk then shares the reserved bulk endpoint ep1,
  periodic transfers take the stuck endpoint only when nothing else is free.
- `musb_host_tx()`: the NAKTIMEOUT branch for a bulk qh that cannot rotate now clears
  NAKTIMEOUT (it wrote it as 1, a W0C bit, so the endpoint stayed halted until the URB
  timed out); a PIO TX interrupt that finds `TXPKTRDY` still set on a single-buffered
  endpoint is stale and is ignored instead of counting the next packet as sent.

No struct or exported interface changes: `Module.symvers` stays byte-identical, so
the installed rc1134 modules keep loading.

History: v1 (image a2282328) flushed on every poll and had no 1 ms wait; v2 (91d0b653)
added the wait and W0C bits; v3 (baa13ea9) is described above.

## Applying

The patch is made against `worktrees/linux-7.4-rc5` (branch `hc16xx-7.4-rc5`, the
overlay tree that is built) and applies unchanged to `worktrees/linux-drm-next-rc5`
(the raw private port that `oss/linux/gen_kernel_tree.py` exports; `musb_host.c` is
byte-identical in both). Apply and commit it in both trees, as for the rc1134
cherry-picks:

```sh
patch -p1 < clean_dev/linux_modern/port-kit/patches/musb-flush-20261208/0001-usb-musb-host-stop-a-NAKing-bulk-OUT-endpoint-before-flushing.patch
```

Candidate image (not installed): `scratchpad/kernel-rc1134-stickguard-musb-20261208/upload/`.
