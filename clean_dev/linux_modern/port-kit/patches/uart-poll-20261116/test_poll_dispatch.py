#!/usr/bin/env python3
"""Compile exact handler bodies against a narrow MMIO/PM/queue fixture.

The default handlers are extracted from the current candidate kernel. The
new handler is byte-checked against its patch. The locked core handler is a
fixture: this verifies dispatch, PM, and locking, not physical UART timing.
"""
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
LM = HERE.parents[2]
SOURCE = LM / 'worktrees/linux-audio-candidate/drivers/tty/serial/8250/8250_port.c'


def function(text, name):
    match = re.search(r'^(?:static )?int ' + re.escape(name) + r'\([^)]*\)\n\{\n.*?^}',
                      text, re.M | re.S)
    if not match:
        raise AssertionError(name)
    return match.group(0)


old = SOURCE.read_text()
new = (HERE / 'hc16xx_poll_handle_irq.c.inc').read_text()
added = '\n'.join(line[1:] for line in
                  (HERE / '0001-8250-of-d3100-uart0-polled-tx.patch').read_text().splitlines()
                  if line.startswith('+') and not line.startswith('+++'))
assert function(new, 'hc16xx_poll_handle_irq') in added

fixture = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#define UART_IIR 2
#define UART_IIR_NO_INT 1
#define UART_IER_THRI 2
#define UART_LSR_THRE 0x20
struct device { int unused; };
struct uart_port { struct device *dev; int locked; };
struct uart_8250_port { struct uart_port port; unsigned ier; };
static int pm, gets, puts_, reads, callbacks, queued, transmitted, stopped;
static unsigned iir_value, lsr_value;
static bool require_locked_read;
static struct uart_8250_port instance;
static struct uart_8250_port *up_to_u8250p(struct uart_port *p)
{ assert(p == &instance.port); return &instance; }
static struct uart_port *lock_port(struct uart_port *p)
{ assert(!p->locked); p->locked = 1; return p; }
static void unlock_port(struct uart_port **p)
{ assert((*p)->locked); (*p)->locked = 0; }
#define guard(name) __attribute__((cleanup(unlock_port))) struct uart_port *held = lock_port
static int pm_runtime_get_if_active(struct device *d)
{ assert(d == instance.port.dev); ++gets; return pm; }
static void pm_runtime_put_autosuspend(struct device *d)
{ assert(d == instance.port.dev && !instance.port.locked); ++puts_; }
static unsigned serial_port_in(struct uart_port *p, int reg)
{
    assert(reg == UART_IIR && p == &instance.port);
    if (require_locked_read) assert(p->locked);
    ++reads;
    return iir_value;
}
static void serial8250_handle_irq_locked(struct uart_port *p, unsigned iir)
{
    assert(p->locked && iir == iir_value);
    ++callbacks;
    if (stopped || !(lsr_value & UART_LSR_THRE) || !(instance.ier & UART_IER_THRI))
        return;
    int bytes = queued < 16 ? queued : 16;
    queued -= bytes;
    transmitted += bytes;
    if (!queued) instance.ier &= ~UART_IER_THRI;
}
static void reset(void)
{
    assert(!instance.port.locked);
    pm = 1; gets = puts_ = reads = callbacks = transmitted = stopped = 0;
    queued = 64; instance.ier = 7; iir_value = 0xc1; lsr_value = 0x60;
    require_locked_read = false;
}
'''
cases = r'''
int main(void)
{
    /* Observed IER07/IIRC1/LSR60 leaves the generic timer path stalled. */
    reset();
    for (int n = 0; n < 10; ++n) assert(!serial8250_default_handle_irq(&instance.port));
    assert(queued == 64 && !transmitted && !callbacks && puts_ == 10);
    /* New handler dispatches the same bounded FIFO service on each tick. */
    reset(); require_locked_read = true;
    for (int n = 0; n < 4; ++n) assert(hc16xx_poll_handle_irq(&instance.port) == 1);
    assert(!queued && transmitted == 64 && callbacks == 4 && instance.ier == 5);
    assert(!hc16xx_poll_handle_irq(&instance.port) && callbacks == 4);
    /* Real IRQ information, including RX identity, is passed unchanged. */
    reset(); require_locked_read = true; iir_value = 0xc4; instance.ier = 5;
    assert(hc16xx_poll_handle_irq(&instance.port) == 1 && callbacks == 1 && !transmitted);
    /* A suspended parent is untouched, including MMIO. */
    reset(); pm = 0; require_locked_read = true;
    assert(!hc16xx_poll_handle_irq(&instance.port) && !reads && !callbacks && !puts_);
    /* Disabled runtime PM returns a negative code; match generic semantics. */
    reset(); pm = -22; require_locked_read = true;
    assert(hc16xx_poll_handle_irq(&instance.port) == 1 && !puts_ && transmitted == 16);
    /* FIFO busy and tty-stopped cases remain the locked core's decision. */
    reset(); require_locked_read = true; lsr_value = 0;
    assert(hc16xx_poll_handle_irq(&instance.port) == 1 && !transmitted && queued == 64);
    reset(); require_locked_read = true; stopped = 1;
    assert(hc16xx_poll_handle_irq(&instance.port) == 1 && !transmitted && queued == 64);
    /* Empty queues cannot manufacture bytes. */
    reset(); require_locked_read = true; queued = 0;
    assert(hc16xx_poll_handle_irq(&instance.port) == 1 && !transmitted && instance.ier == 5);
    puts("PASS 8 exact-handler dispatch/PM/locking cases; core queue service is a fixture");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='vf-uart-poll-') as tmp:
    source = Path(tmp) / 'test.c'
    source.write_text(fixture + '\n' + function(old, 'serial8250_handle_irq') + '\n' +
                      function(old, 'serial8250_default_handle_irq') + '\n' + new + cases)
    executable = Path(tmp) / 'test'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', str(source), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
