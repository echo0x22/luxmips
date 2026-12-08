# Candidate D3100 UART0 TX polling quirk

Prepared outside the primary and audio1 kernel trees; frozen audio1-r3 is
unchanged. This is a candidate patch and DT include, not a built or deployed
kernel. Apply only after root's live queue/kick discriminator and review.

## Observed software stall

The board log `uart-tx-stalled-termios.log`
records ttyS0 irq0, TX counter88, IER07, IIRC1, LSR60, with IXON/IXOFF and
CRTSCTS disabled. A previous marker advanced exactly16 bytes; subsequent
ordinary tty writes returned success without increasing TX. Root subsequently
ran the identity-checked helper and confirmed queued57, TX88, RX0 in
`linux-uart-queue-inspect.log`; the software backlog is now observed directly.
The subsequent root-run single TCXONC stop/start completed with resumed1,
error0, queued0 and TX145. The aligned FTDI capture received the queued marker
strings (`linux-uart-queue-kick.log` and the root-owned aligned capture).
This confirms live software-queue recovery and external receipt after that
operation; the new kernel quirk itself still needs a separate boot test.

Exact kernel source establishes this path:

1. `serial8250_timeout()` invokes `port.handle_irq`, then rearms the timer.
2. `serial8250_default_handle_irq()` reads IIR. `serial8250_handle_irq()`
   returns immediately for IIR.NO_INT, without checking LSR.THRE or TX data.
3. `__start_tx()` can directly send one FIFO when UART_BUG_TXEN is set, but
   only when `serial8250_set_THRI()` changes cached IER from disabled to
   enabled. Repeated start calls cannot repeat this kick while THRI remains
   enabled.
4. `serial8250_THRE_test()` skips irq0. Simply selecting the existing
   `serial8250_backup_timeout()` is unsuitable: that timer services TX only
   and would replace normal RX polling.

The sequence is consistent with the observation but does not by itself prove
which event first stopped the live queue. In particular, printk temporally
preceding the stop does not establish a printk race as its cause.

## Candidate behavior

`0001-8250-of-d3100-uart0-polled-tx.patch` adds an OF-compatible-specific
handler selected only for `hichip,d3100-uart`, physical UART0 address
0x18818300, and irq0. `vf320-uart-poll.dtsi` changes only uart0's compatible
list; UART1 retains `ns16550a` with irq17 and the existing handler.

The new handler preserves the generic runtime-PM contract. It locks the
port before the acknowledging IIR read, synchronizing with console output.
If IIR reports pending work **or** cached THRI is set, it calls the existing
`serial8250_handle_irq_locked()` without altering IIR or UART registers.
That core function retains RX/modem/error processing and checks LSR.THRE,
tty flow control, queue contents and FIFO batch size before sending.
The existing poll timer and interval remain unchanged; no busy loop, global
8250 behavior change, new MMIO reset, baud change or IRQ assumption is added.

## Host verification

- `git apply --check` passes against the exact audio1 candidate source.
- Independent source review by boot_audio_fix found no blocker: custom
  callback registration, irq0 timer selection, port locking, PM balancing,
  earlycon fallback and UART1 exclusion were checked against this kernel.
- `test_poll_dispatch.py` extracts the exact old handler functions from that
  tree and byte-checks the new handler against the patch. Eight ASan/UBSan
  cases pass: generic IIR.NO_INT stall, new pending-TX dispatch, normal RX IRQ
  identity, suspended PM, disabled PM, FIFO busy, stopped tty, and empty queue.
- The locked core's hardware/queue service is a fixture in this test. It
  proves dispatch/PM/locking boundaries, not real MMIO timing or FTDI receipt.
- Root authorized a separate release after the successful live discriminator.
  Compilation now targets `7.4.0-rc2-vf320-audio1-uart1`; physical validation
  of that kernel remains pending.

This quirk addresses pending TX without an IIR interrupt indication. It
does not claim to repair external UART RX or FTDI capture: when THRI is off
and IIR.NO_INT remains set, the existing no-work behavior is preserved.

Run the focused host check:

```sh
python3 clean_dev/linux_modern/port-kit/patches/uart-poll-20261116/test_poll_dispatch.py
```

The separate diagnostic helper is
`clean_dev/linux_modern/port-kit/tools/vf-uart-tx.c`. Root alone runs it on
the device through `scripts/vf320sh.py`.

## Release reproduction and validation

`build_uart_candidate.sh NEW_PROBE SHA256` prepares only the reviewed kernel
patch/config suffix/DT override, then invokes the canonical port-kit builder
with at most two jobs. Supply the separately reviewed probe whose explicit
release allowlist includes audio1-uart1; the frozen drain1 executable accepts
only audio1 and must not be advertised as usable on the new release.

`package_uart_candidate.py` finishes a canonical build in an `.incomplete`
directory and publishes the immutable output name only after checking:

- configuration differs from audio1-r3 only in LOCALVERSION;
- the sole DT property change is UART0 compatible, retaining mem71M,
  framebuffer orientation, root, and every other property;
- initramfs member bytes, ownership, modes and links are unchanged;
- module inventory matches r3 exactly, every vermagic matches the new release,
  and all four external modules' imported symbol CRCs match Module.symvers;
- ALSA kernel sources still match frozen r3; IR is built from the separately
  reviewed source snapshot, with only its existing two modules included;
- no autoload or startup configuration is added.

The package retains a complete kernel patch, configuration diff, external
module sources, board DTS, initramfs inputs, build/packaging recipe, module
archive, ABI audit and hashes. The companion owner needs its own release-
allowlist addon; it is not silently replaced by the kernel/module package.
