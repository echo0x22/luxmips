"""Exercise the receiver's actual start/stop/exit code with a queued sysfs writer, and the VIN
interrupt, start and stop code of hdmirx_main.c with the real hdmirx_core.c against a register
model of the drm1 board:

* the interrupt controller as arch/mips/hc16xx/irq.c has it: a level line reaches the CPU while
  its enable bit (SYS 0x3c bit 24) is set and handle_percpu_irq calls the handler for as long as
  it stays up; request_irq/free_irq set and clear the bit; disable_irq_nosync() masks nothing
  (no irq_mask/irq_disable in that chip). dispatch() counts the calls, a storm hits its limit.
  Each call takes irq_us of model time, and gap_us passes between a return and the next entry
  (other handlers); jiffies and ktime_get_mono_fast_ns() follow the model time at HZ = 100.
* the clock framework on SYS 0x8c with one enable count per gate, as CCF keeps it (a new module
  instance registers new clocks over the bits as they are): gating VIN's clock (bit 9) or the
  receiver's (bit 11) while VIN is enabled or busy is counted as a fault, so is any VIN access
  while bit 9 is gated and a count that would go below zero; a count left over fails the tests.
* PHY clock = TMDS, or the reference clock once PHY 0x30 holds the parked PLL setting (refclk);
  every VIN access without it is counted, a VIN sub-reset (SYS 0x84 bit 2) without it is a fault.
* capture_frame's streaming loop as it is, driven by a script that the code's sleeps and waits
  run (FINISH, input errors, the interrupt, the source leaving, a cancel).

  teardown.py [--cc CC] [--runner RUNNER]        run both programs (the tests)
  teardown.py --trace SCENARIO [--mode MODE]     print the MMIO trace of our vin_irq() (frame,
                                                 irqlost, irqvote2, irqnoclk) or of our capture
                                                 stop with VIN busy and the link up (stopbusy),
                                                 for vin_guard.py (compare.py --guard)"""
import argparse
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def between(source, start, end):
    """source text from start up to (not including) end; both markers must exist"""
    i = source.index(start)
    return source[i:source.index(end, i)]


def vin_program(source):
    """capture_frame of hdmirx_main.c in three pieces (start, streaming loop, stop), with what
    it calls"""
    defs = ''.join(l + '\n' for l in source.splitlines()
                   if l.startswith(('#define VIN_HWIRQ', '#define SYS_INTC_EN1', '#define VIN_INTC_BIT')))
    vin = defs + between(source, *VIN_TABLES) + VIN_MODEL
    vin += ''.join(between(source, a, b) for a, b in VIN_REGIONS)
    start = between(source, *START_BLOCK)
    close = between(source, *CLOSE_BLOCK)[len(CLOSE_BLOCK[0]):]
    loop = between(source, *LOOP_BLOCK)
    stop = between(source, *STOP_BLOCK)
    return (VIN_PREFIX + vin + VIN_WRAPPER.replace('@START@', start).replace('@CLOSE@', close)
            .replace('@LOOP@', loop).replace('@STOP@', stop) + VIN_CASES + TRACE)


def main():
    here = Path(__file__).resolve().parent
    cli = argparse.ArgumentParser()
    cli.add_argument('--source', type=Path, default=here.parent/'hdmirx_main.c')
    cli.add_argument('--cc', default='cc')
    cli.add_argument('--runner', default='')
    cli.add_argument('--core', type=Path, default=here.parent/'hdmirx_core.c')
    cli.add_argument('--trace', choices=sorted(TRACE_SCENARIOS))
    cli.add_argument('--mode', default='720p60', choices=('720p60', '1080p60'))
    opts = cli.parse_args()
    source = opts.source.read_text()
    with tempfile.TemporaryDirectory() as tmp:
        if not opts.trace:
            controls = source[source.index('static int set_enabled('):source.index('static ssize_t enable_store(')]
            removal = source[source.index('static void __exit hdmirx_exit('):source.index('module_init(')]
            c, exe = Path(tmp)/'teardown.c', Path(tmp)/'teardown'
            c.write_text(PREFIX + controls + removal + CASES)
            command = shlex.split(opts.cc) + ['-std=gnu11', '-O2', '-Wall', '-Werror', str(c), '-o', str(exe)]
            subprocess.run(command, check=True)
            subprocess.run(shlex.split(opts.runner) + [str(exe)], check=True)
        c, exe = Path(tmp)/'vin_teardown.c', Path(tmp)/'vin_teardown'
        c.write_text(vin_program(source))
        defs = ['-DTRACE=%d' % TRACE_SCENARIOS[opts.trace], '-Wno-unused-function',
                '-DTRACE_1080=%d' % (opts.mode == '1080p60')] if opts.trace else []
        command = shlex.split(opts.cc) + ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror',
                                          '-Wno-unused-parameter', '-Wno-unused-label', '-Wno-sign-compare',
                                          '-I', str(here.parent)] + defs + [
                                          str(c), str(opts.core), '-o', str(exe)]
        subprocess.run(command, check=True)
        r = subprocess.run(shlex.split(opts.runner) + [str(exe)], check=not opts.trace)
        return r.returncode


PREFIX = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <errno.h>
#include <stddef.h>
#define __exit
#define CAPTURE_PHYS 1
#define BUF_SIZE 2
#define IORESOURCE_SYSTEM_RAM 3
#define IORES_DESC_NONE 0
#define REGION_DISJOINT 0
#define IS_ERR(x) ((x) == NULL)
#define PTR_ERR(x) (-ENOMEM)
#define dev_warn(...) ((void)0)
struct device { int kobj; };
struct platform_device { struct device dev; };
struct hdmirx {
    bool enabled, removing, direct1080, offer_profile, buffered, frame_ready, capture_started;
    int lock, present_lock;
    unsigned vin_held;
    void *thread, *sys, *ctrl, *phy, *vin, *de, *i2c;
    struct platform_device *pdev;
};
static struct platform_device pdev;
static struct hdmirx device = { .pdev = &pdev, .de = &pdev }, *g = &device;
static int live, starts, stops, admission, removed, clocks_freed, delayed_reader, freeing;
static int stream=1, capture=1, ddc=1, out420, buf_phys=CAPTURE_PHYS, trial1080=1;
static int direct1080_device, session_device, group, rx_thread;
static int set_enabled(bool on, bool direct1080);
static void mutex_lock(int *m) { assert(!*m); *m=1; }
static void mutex_unlock(int *m) {
    assert(*m); *m=0;
    if (freeing && !admission) {
        /* A queued sysfs enable callback can acquire this lock as soon as
         * exit releases it, even though sysfs_remove_group has not returned. */
        mutex_lock(m);
        admission=set_enabled(true, false);
        assert(admission == -ENODEV);
        *m=0;
    }
}
static void spin_lock(int *m) { assert(!*m); *m=1; }
static void spin_unlock(int *m) { assert(*m); *m=0; }
static int region_intersects(int address, int size, int res, int desc) { return REGION_DISJOINT; }
static void *kthread_create(int fn, void *arg, const char *name) {
    assert(g->lock && !live && !removed); starts++; return g;
}
static void wake_up_process(void *thread) { assert(thread==g); live=1; }
static void kthread_stop(void *thread) {
    assert(thread==g && live && g->lock);
    live=0; stops++; delayed_reader=0;  /* worker releases clock_lock */
}
static void misc_deregister(int *node) { (void)node; }
static void sysfs_remove_group(int *kobj, int *attrs) {
    assert(!g->lock && !live && !delayed_reader); removed=1;
}
static void unregister_gates(struct hdmirx *d) { assert(removed && !live); clocks_freed=1; }
static void platform_device_unregister(struct platform_device *p) { assert(removed); }
static void iounmap(void *region) { assert(clocks_freed && !live); }
static void kfree(struct hdmirx *d) { assert(removed && !live); }
"""
CASES = r"""
int main(void) {
    mutex_lock(&g->lock); assert(!set_enabled(true,true)); mutex_unlock(&g->lock);
    assert(g->enabled && live && starts==1 && !stops);
    mutex_lock(&g->lock); assert(!set_enabled(false,false)); mutex_unlock(&g->lock);
    assert(!g->enabled && !live && stops==1);
    mutex_lock(&g->lock); assert(!set_enabled(true,false)); mutex_unlock(&g->lock);
    freeing=1; delayed_reader=1;
    hdmirx_exit();
    assert(starts==2 && stops==2 && admission==-ENODEV && removed && clocks_freed);
    puts("PASS ordinary close and reopen; queued enable rejected during exit; worker joined before reader drain and unmap");
}
"""

# hdmirx_main.c compiled as it is: the VIN field tables, core ops and the locked SYS RMW, the
# clock gate scopes, field restore, stripe sampling, scanout, the one-shot stop, the VIN
# interrupt and its start/stop, the VIN stop helpers, the load-time and probe checks of a VIN
# that may still run, the retry shot, the DDR scope.
VIN_TABLES = ('/* A register word and the fields of it', 'struct hdmirx {')
VIN_REGIONS = [
    ('static void __iomem *map(struct hdmirx *d, u32 pa)', 'static void unregister_gates('),
    ('static void release_gates(', '/* ---------------- DDC slave'),
    ('static void read_fields(', 'static void select_lane('),
    ('static u32 stripe_offset(', '/* Isolated diagnostic with'),
    ('struct present_scanout {', '/* irq_status bits above VIN_INT_STS'),
    ('/* irq_status bits above VIN_INT_STS', '/* Golden 0x801ae36c sets only'),
    ('static bool vin_ddr_scope(', 'static int capture_frame('),
]
# capture_frame from its VIN clock scope through the VIN start, its close_gate exit, its
# streaming loop, and from the end of that loop to its unmap
START_BLOCK = ('\tret = take_gates(d, SYS_GATE2, BIT(9), &gate);', '\tdo {\n')
CLOSE_BLOCK = ('close_gate:\n', '\nunmap_capture:')
LOOP_BLOCK = ('\tdo {\n', '\tif (irq_mode)\n\t\tvin_irq_stop(d);')
STOP_BLOCK = ('\tif (irq_mode)\n\t\tvin_irq_stop(d);', '\nunmap_capture:')
TRACE_SCENARIOS = {'frame': 1, 'irqlost': 2, 'irqvote2': 3, 'irqnoclk': 4, 'stopbusy': 5}

VIN_PREFIX = r"""
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "hdmirx_core.h"
#include "hdmirx_present.h"
#include "hdmirx_reoffer.h"
#include "hdmirx_vin_retry.h"

#define __iomem
typedef uint64_t u64;
#define BIT(n) (1u << (n))
#define U32_MAX 0xffffffffu
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define pr_info(...) ((void)0)
#define time_after_eq(a, b) ((long)((a) - (b)) >= 0)
#define WARN_ONCE(c, ...) warn_once(!!(c))
/* model time in microseconds; jiffies at HZ = 100 as on drm1 */
static unsigned long long now_us;
#define jiffies ((unsigned long)(now_us / 10000))
#define msecs_to_jiffies(ms) (((unsigned long)(ms) + 9) / 10)
/* the test's source and VIN: run at every sleep and wait of the code (NULL: nothing happens) */
static void (*script)(void);
static unsigned long waits;
/* a wait of the streaming loop or of present_next: 1 ms passes and the script runs; then the
 * condition decides, as wait_event_timeout() returns (0: timed out) */
#define wait_event_timeout(q, c, t) ({ now_us += 1000; waits++; if (script) script(); (c) ? 1 : 0; })
#define xchg(p, v) ({ __typeof__(*(p)) old__ = *(p); *(p) = (v); old__; })
#define IS_ENABLED(x) (x)
#define CONFIG_SMP smp_kernel
#define IRQF_NO_THREAD 0x00010000u
#define INTC_EN1 0x3c		/* DT intc reg 2 = 0x18800038, + 4 * (56 / 32); bit 56 % 32 = 24 */
typedef int irqreturn_t;
enum { IRQ_NONE, IRQ_HANDLED };
typedef irqreturn_t (*irq_handler_t)(int, void *);
typedef struct { int held; } spinlock_t;
typedef int wait_queue_head_t;
#define DEFINE_SPINLOCK(x) spinlock_t x
struct clk { u16 off; u8 bit; };
struct device_node { int unused; };
struct irq_domain { int unused; };
struct resource { unsigned long start, end; };
static int irqs_off, warned, wakeups, smp_kernel, dt_intc = 1, tracing;
static void *current_task;
#define current current_task
#define spin_lock_irqsave(l, f) do { assert(!(l)->held); (l)->held = 1; (f) = irqs_off; irqs_off = 1; } while (0)
#define spin_unlock_irqrestore(l, f) do { assert((l)->held); (l)->held = 0; irqs_off = (f); } while (0)
#define local_irq_save(f) do { (f) = irqs_off; irqs_off = 1; } while (0)
#define local_irq_restore(f) do { irqs_off = (f); } while (0)
#define wake_up_interruptible(q) wake_up(q)
static int warn_once(int c) { warned += c; return c; }
static void wake_up(wait_queue_head_t *q) { (void)q; wakeups++; }
static int kthread_should_stop(void) { return 0; }
static void delay(unsigned long us)
{
	now_us += us;
	if (tracing)
		printf("D %lu\n", us);
	if (script)
		script();
}
static void udelay(unsigned long us) { delay(us); }
static void usleep_range(unsigned long a, unsigned long b) { (void)b; delay(a); }
static void msleep(unsigned int ms) { delay(1000ul * ms); }
static int scnprintf(char *buf, size_t size, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (!size)
		return 0;
	va_start(ap, fmt);
	n = vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	return n < 0 ? 0 : (size_t)n >= size ? (int)size - 1 : n;
}
"""

VIN_MODEL = r"""
struct hdmirx {
	void *sys, *ctrl, *phy, *vin, *de;
	struct hrx core;
	void *thread;
	struct hrx_cold_training *cold_calibration;
	unsigned long diag_deadline, frame_at, idle_at, stop_at;
	int stream_ddc_error, vin_virq;
	char last[640], controls[1536];
	spinlock_t present_lock;
	wait_queue_head_t present_wait, vin_wait;
	struct hrx_present_frame present_frame;
	bool frame_ready, irq_active;
	u32 irq_plane, irq_status, irq_calls, irq_burst, line_offs;
	unsigned long irq_window;
	u64 irq_return;
	u32 writer_y, front_y, shadow_y, vin_count, vin_w, vin_h, presented;
	struct hrx_vin_retries vin_retries;
	u32 vin_restarts, vin_recovered, vin_fault_status, vin_fault_now, dropped;
	u32 y_phys, c_phys, plane_size;
	unsigned long connects;
	int vin_retry_rc;
	const char *state, *vin_fault, *vin_frame_fault;
	u32 ddr_before[2], ddr_applied[2], ddr_after[2], ddr_uses, ddr_active, ddr_apply_ok, ddr_restore_ok;
	struct clk *gate_clks[4];
	bool vin_left, vin_orig_valid, ddr_vf320, direct1080;
	int vin_on;
	u32 vin_held;
	struct vin_snapshot vin_orig;
};

/* ---- register model ---- */
static u32 sysr[0x2000 / 4], ctrlr[0x2000 / 4], phyr[0x200 / 4], vinr[0x100 / 4], der[0x1000 / 4];
static unsigned char frame_mem[2 * 2088960];
static struct hdmirx rx;
/* source: +5V (`present`, or for `present_reads` more T21 reads), TMDS clock (gone after
 * `clock_reads` more VIN_INT_STS reads, `clock_t21` more T21 reads or `clock_acks` more
 * VIN_INT_STS acknowledges, or during a VIN sub-reset with `clock_reset`), PLL parked on its reference clock (PHY 0x30) and whether the PHY then
 * reports a clock (`refclk`), mode geometry */
static int present, present_reads, tmds, clock_reads, clock_t21, clock_reset, clock_acks, parked, refclk;
static u32 mode_w, mode_h, mode_ht, mode_vt;
/* VIN: busy for `busy` more VIN_INT_STS reads (-1: until a sub-reset); acknowledges that do
 * not take (`sts_stuck`); an event that comes back after every call (`refire`); the line held
 * up for a cause outside VIN_INT_STS (`line_held`); a controller that ignores its mask
 * (`intc_sticky`, harness self-check only) */
static int busy, sts_stuck, line_held, intc_sticky;
static u32 refire;
static spinlock_t *reset_lock;	/* hdmirx_main.c's sys_lock */
static int vin_writes, vin_reads, sts_reads, vin_unclocked_writes, vin_unclocked_reads, vin_gated;
static int reset_writes, sub_resets, unclocked_resets, phy30_writes, gated_running;
static int first_vin_write, park_write, access_seq;
static u32 closed_ov, closed_ev;	/* last VIN window words written with end == start */

_Static_assert(VIN_HWIRQ == 56 && SYS_INTC_EN1 == INTC_EN1 && VIN_INTC_BIT == BIT(24), "drm1 intc");
static int pixclk(void) { return tmds || (parked && refclk); }
static int vin_running(void) { return (vinr[VIN_CNTR / 4] & 1) || busy; }
static int gated(unsigned int bit) { return !!(sysr[SYS_GATE2 / 4] & BIT(bit)); }

static u32 *slot(const volatile void *p, u32 *pa)
{
	static const struct { u32 *base; u32 bytes, phys; } maps[] = {
		{ sysr, sizeof(sysr), HRX_SYS }, { ctrlr, sizeof(ctrlr), HRX_CTRL },
		{ phyr, sizeof(phyr), HRX_PHY }, { vinr, sizeof(vinr), HRX_VIN }, { der, sizeof(der), 0x18808000 },
	};
	uintptr_t a = (uintptr_t)p;

	for (size_t i = 0; i < ARRAY_SIZE(maps); i++)
		if (a >= (uintptr_t)maps[i].base && a < (uintptr_t)maps[i].base + maps[i].bytes) {
			*pa = maps[i].phys + (u32)(a - (uintptr_t)maps[i].base);
			return (u32 *)(a & ~(uintptr_t)3);
		}
	assert(!"unmapped model access");
	return NULL;
}
static int in_vin(u32 pa) { return pa >= HRX_VIN && pa < HRX_VIN + 0x100; }
static u32 model(u32 pa, u32 v)
{
	switch (pa) {
	case HRX_PHY + PHY_STS:
		return pixclk() ? v | 2 : v & ~2u;
	case HRX_SYS + SYS_GPIO3_IN:
		if (present_reads > 0 && !--present_reads)
			present = 0;
		if (clock_t21 > 0 && !--clock_t21)
			tmds = refclk = 0;
		return present ? v | BIT(PAD_T21) : v & ~BIT(PAD_T21);
	case HRX_CTRL + DW_PLL_LCK_STS:
		return tmds ? v | 1 : v & ~1u;
	case HRX_PHY + PHY_LOCK_B4:
		return tmds ? v | BIT(9) | BIT(25) : v & ~(BIT(9) | BIT(25));
	case HRX_PHY + PHY_LOCK_B8:
		return tmds ? v | BIT(9) : v & ~BIT(9);
	case HRX_PHY + PHY_CLKDET:
		return tmds ? (8u << 28) | (mode_w == 1920 ? 80 : 160) : 0;
	case HRX_CTRL + DW_MD_HT1:
		return tmds ? mode_ht << 16 | 192 : 0;
	case HRX_CTRL + DW_MD_HACT_PX:
		return tmds ? mode_w : 0;
	case HRX_CTRL + DW_MD_VAL:
		return tmds ? mode_h : 0;
	case HRX_CTRL + DW_MD_VTL:
		return tmds ? mode_vt : 0;
	case HRX_VIN + VIN_INT_STS:
		sts_reads++;
		if (clock_reads > 0 && !--clock_reads)
			tmds = refclk = 0;
		if (busy > 0)
			busy--;
		return busy ? v | BIT(31) : v & ~BIT(31);
	}
	return v;
}
static u32 readl(const volatile void *p)
{
	int clk = pixclk();			/* before a read that makes the source go */
	u32 pa, *r = slot(p, &pa), v = model(pa & ~3u, *r);

	if (in_vin(pa)) {
		vin_reads++;
		vin_unclocked_reads += !clk;
		vin_gated += gated(9);
	}
	if (tracing)
		printf("R4 %08x %08x\n", pa, v);
	return v;
}
static u16 readw(const volatile void *p) { return (u16)(readl(p) >> (((uintptr_t)p & 2) * 8)); }
static u8 readb(const volatile void *p) { return *(const volatile u8 *)p; }
static void writel(u32 v, volatile void *p)
{
	u32 pa, *r = slot(p, &pa);

	access_seq++;
	if (tracing)
		printf("W4 %08x %08x\n", pa, v);
	if (in_vin(pa)) {
		vin_writes++;
		vin_unclocked_writes += !pixclk();
		vin_gated += gated(9);
		if (!first_vin_write)
			first_vin_write = access_seq;
	}
	switch (pa) {
	case HRX_SYS + 0x080:
	case HRX_SYS + SYS_RESET:
		assert(reset_lock->held && irqs_off);	/* the shared reset words only under sys_lock */
		reset_writes++;
		if (pa == HRX_SYS + SYS_RESET && (v & BIT(2)) && !(*r & BIT(2))) {
			sub_resets++;
			unclocked_resets += !pixclk();	/* a VIN reset never without a pixel clock */
			memset(vinr, 0, sizeof(vinr));
			busy = 0;
			if (clock_reset)
				tmds = refclk = 0;
		}
		break;
	case HRX_PHY + PHY_PLL30:
		phy30_writes++;
		parked = v == PHY_PLL30_REFCLK;
		if (parked && !park_write)
			park_write = access_seq;
		break;
	case HRX_VIN + VIN_INT_STS:
		if (!sts_stuck)
			*r &= ~(v & 0xf);
		if (clock_acks > 0 && !--clock_acks)
			tmds = refclk = 0;	/* the acknowledge lands, then the source goes */
		return;
	case HRX_VIN + VIN_OV_ACT:
	case HRX_VIN + VIN_EV_ACT:
		if ((v & 0x1fff) == (v >> 16 & 0x1fff))
			*(pa == HRX_VIN + VIN_OV_ACT ? &closed_ov : &closed_ev) = v;
		break;
	case HRX_SYS + INTC_EN1:
		if (intc_sticky)
			return;
		break;
	}
	*r = v;
}
static void writeb(u8 v, volatile void *p) { *(volatile u8 *)p = v; }

/* the clock framework: SYS 0x8c bit = 1 gated, one enable count per gate as CCF keeps it; a new
 * module instance registers new clocks (counts 0) over the bits as it finds them */
static struct clk clks[4];
static int refs[32], underflow;
static int clk_prepare_enable(struct clk *c)
{
	if (!refs[c->bit]++)
		sysr[c->off / 4] &= ~BIT(c->bit);
	return 0;
}
static void clk_disable_unprepare(struct clk *c)
{
	if (refs[c->bit] <= 0) {
		underflow++;
		return;
	}
	if (--refs[c->bit])
		return;
	if (c->off == SYS_GATE2 && (c->bit == 9 || c->bit == 11) && vin_running())
		gated_running++;	/* VIN's clock or the receiver's gated while VIN may run */
	sysr[c->off / 4] |= BIT(c->bit);
}

/* the device tree and the drm1 interrupt controller */
static struct device_node intc_node;
static struct irq_domain intc_domain;
static irq_handler_t handler;
static void *handler_arg;
static int requested_irq, requests, freed_irq, nones, level_flow, desc_disabled;
static unsigned long request_flags;
static struct device_node *of_find_compatible_node(void *from, const char *type, const char *compat)
{
	assert(!from && !type && !strcmp(compat, "hichip,generic-intc"));
	return &intc_node;
}
static struct irq_domain *irq_find_host(struct device_node *np) { return np ? &intc_domain : NULL; }
static int of_address_to_resource(struct device_node *np, int index, struct resource *r)
{
	if (!dt_intc || index != 2)
		return -EINVAL;
	r->start = dt_intc == 2 ? 0x18800040 : 0x18800038;	/* 2: a DT with another enable bank */
	r->end = r->start + 0x17;
	return 0;
}
static void of_node_put(struct device_node *np) { (void)np; }
static int irq_create_mapping(struct irq_domain *dom, int hw) { return dom && hw == VIN_HWIRQ ? 23 : 0; }
static int request_irq(int irq, irq_handler_t fn, unsigned long flags, const char *name, void *arg)
{
	(void)name;
	handler = fn;
	handler_arg = arg;
	requested_irq = irq;
	requests++;
	request_flags = flags;
	desc_disabled = 0;
	sysr[INTC_EN1 / 4] |= BIT(VIN_HWIRQ % 32);	/* irq_startup -> sys_irq_enable */
	return 0;
}
static void free_irq(int irq, void *arg)
{
	assert(irq == requested_irq && arg == handler_arg);
	freed_irq = irq;
	sysr[INTC_EN1 / 4] &= ~BIT(VIN_HWIRQ % 32);	/* irq_shutdown -> sys_irq_disable */
}
/* The controller as drm1 has it: handle_percpu_irq and no irq_mask/irq_disable, so
 * disable_irq_nosync() sets a software flag only. With `level_flow` it is the kernel proposal
 * instead (kernel-intc-proposal.md): handle_level_irq masks the line around the handler and
 * unmasks it afterwards unless the line was disabled; irq_disable masks at once. */
static void __attribute__((unused)) disable_irq_nosync(int irq)
{
	assert(irq == requested_irq);
	desc_disabled = 1;
	if (level_flow)
		sysr[INTC_EN1 / 4] &= ~BIT(VIN_HWIRQ % 32);
}

/* The level VIN line: VIN_INT_STS[3:0] & VIN_INT_EN (or held up). It reaches the CPU while the
 * enable bit is set, and handle_percpu_irq calls the handler as long as both hold. A call takes
 * irq_us of model time (the CPU timer still ticks between two entries: it is IP7, ahead of the
 * cascade in plat_irq_dispatch), and gap_us passes before the next entry. */
static unsigned int irq_us = 20, gap_us;
static unsigned long long call_start;
static int in_call, ktime_reads;
/* ktime_get_mono_fast_ns(): the model time; inside a call its second read is the return, after
 * irq_us */
static u64 ktime_get_mono_fast_ns(void)
{
	if (in_call && ktime_reads++ && now_us < call_start + irq_us)
		now_us = call_start + irq_us;
	return now_us * 1000;
}
static int line_up(void) { return (vinr[VIN_INT_STS / 4] & vinr[VIN_INT_EN / 4] & 0xf) || line_held; }
static int intc_on(void) { return !!(sysr[INTC_EN1 / 4] & BIT(VIN_HWIRQ % 32)); }
static int dispatch(int limit)
{
	int calls = 0;

	while (calls < limit && line_up() && intc_on()) {
		if (level_flow)
			sysr[INTC_EN1 / 4] &= ~BIT(VIN_HWIRQ % 32);	/* mask_ack_irq */
		call_start = now_us;
		in_call = 1;
		ktime_reads = 0;
		nones += handler(requested_irq, handler_arg) == IRQ_NONE;
		in_call = 0;
		if (now_us < call_start + irq_us)
			now_us = call_start + irq_us;
		if (level_flow && !desc_disabled)
			sysr[INTC_EN1 / 4] |= BIT(VIN_HWIRQ % 32);	/* cond_unmask_irq */
		calls++;
		vinr[VIN_INT_STS / 4] |= refire;
		now_us += gap_us;
	}
	return calls;
}
"""

VIN_WRAPPER = r"""
static bool trialpcm, ddr1080 = true, vinrecover = true;
static u32 buf_phys = HRX_PRESENT_BASE;
static void sample_audio(struct hdmirx *d, unsigned int clock_khz) { (void)d; (void)clock_khz; }

/* capture_frame's locals between its start and its stop */
struct session {
	u32 gate, ctrl, initial, plane, frame_y, saved[ARRAY_SIZE(vin_cfg)], extra[ARRAY_SIZE(reset_fields)];
	bool reset_touched, started, ddr_scope, irq_mode, streaming, buffered, continuous, early;
	struct hrx_vin_cfg vc;
	int ret;
};

/* capture_frame from its VIN clock scope through the VIN start (START_BLOCK, as in
 * hdmirx_main.c) with its close_gate exit. 1: VIN running; 2: failed after the VIN setup, capture_stop() takes
 * the restore path; 0: failed before (s->ret). buffered = the buffered stream with its IRQ. */
static int capture_start(struct hdmirx *d, struct session *s, bool buffered, bool reset)
{
	struct hrx *h = &d->core;
	struct hrx_timing *t = &h->t;
	u32 saved[ARRAY_SIZE(vin_cfg)], original_extra[ARRAY_SIZE(reset_fields)];
	u32 ctrl = 0, gate = 0, initial = 0, color, polarity, plane, frame_y = buf_phys;
	struct hrx_vin_cfg vc = { .width = t->hact, .height = t->vact };
	bool reset_touched = reset, restored = true, ddr_scope = false, irq_mode = false;
	bool started = false, streaming = buffered, continuous = false;
	unsigned int clock_khz = hrx_capture_clock(h, 1);
	unsigned char *mem = frame_mem;
	u8 pre[8][3];
	int ret, rc = 1;

	plane = hrx_vin_plane_size(vc.width, vc.height);
@START@
	goto keep;
restore:
	rc = 2;
keep:
	memset(s, 0, sizeof(*s));
	memcpy(s->saved, saved, sizeof(saved));
	memcpy(s->extra, original_extra, sizeof(original_extra));
	s->gate = gate; s->ctrl = ctrl; s->initial = initial; s->plane = plane; s->frame_y = frame_y;
	s->reset_touched = reset_touched; s->started = started; s->ddr_scope = ddr_scope;
	s->irq_mode = irq_mode; s->streaming = streaming; s->vc = vc; s->ret = ret; s->early = rc == 2;
	s->buffered = buffered; s->continuous = continuous;
	(void)pre;
	return rc;
close_gate:
@CLOSE@
unmap_capture:
	s->ret = ret;
	return 0;
}

/* capture_frame's streaming loop (LOOP_BLOCK) with its locals; returns its frame_result */
static int capture_loop(struct hdmirx *d, struct session *s)
{
	struct hrx *h = &d->core;
	struct hrx_timing *t = &h->t;
	u32 original_extra[ARRAY_SIZE(reset_fields)];
	u32 status = 0, seen = 0, plane = s->plane, frame_y = s->frame_y;
	bool buffered = s->buffered, continuous = s->continuous, irq_mode = s->irq_mode;
	bool streaming = s->streaming, ddr_scope = s->ddr_scope, reset_touched = s->reset_touched;
	bool retry_pending = false;
	struct hrx_vin_cfg vc = s->vc;
	unsigned int clock_khz = hrx_capture_clock(h, 1);
	unsigned int consecutive = 0;
	int frame_result = 0;
	const char *frame_fault = NULL;

	memcpy(original_extra, s->extra, sizeof(original_extra));
@LOOP@
	s->frame_y = frame_y; s->reset_touched = reset_touched; s->ddr_scope = ddr_scope;
	(void)seen;
	return frame_result;
}

/* capture_frame from the end of its streaming loop to its unmap (STOP_BLOCK), with its locals; a
 * start that failed after the VIN setup enters at its restore label as capture_frame does */
struct stop { int ret, stop; bool restored; };
static struct stop capture_stop(struct hdmirx *d, struct session *s, int frame_result)
{
	struct hrx_timing *t = &d->core.t;
	u32 saved[ARRAY_SIZE(vin_cfg)], original_extra[ARRAY_SIZE(reset_fields)];
	u32 ctrl = s->ctrl, gate = s->gate, initial = s->initial, status = 0, seen = 0, stop_status = 0;
	u32 plane = s->plane, frame_y = s->frame_y, cfg_end, changed = 0;
	bool reset_touched = s->reset_touched, started = s->started, ddr_scope = s->ddr_scope;
	bool irq_mode = s->irq_mode, streaming = s->streaming, restored = true, stop_reset = false;
	u8 pre[8][3], post[8][3];
	unsigned char *mem = frame_mem;
	struct hrx_vin_cfg vc = s->vc;
	size_t n;
	int ret = s->ret, stop = 1;

	memcpy(saved, s->saved, sizeof(saved));
	memcpy(original_extra, s->extra, sizeof(original_extra));
	memset(pre, 0, sizeof(pre));
	if (s->early)
		goto restore;
@STOP@
	return (struct stop){ ret, stop, restored };
}
"""

VIN_CASES = r"""
#define LIMIT 100000
static const u32 ALL_GATES = BIT(9) | BIT(11) | BIT(12);
static struct session S;
static u32 link_gate;

static void counters(void)
{
	vin_writes = vin_reads = sts_reads = vin_unclocked_writes = vin_unclocked_reads = 0;
	reset_writes = sub_resets = phy30_writes = first_vin_write = park_write = access_seq = 0;
	closed_ov = closed_ev = 0;
	requests = freed_irq = wakeups = nones = 0;
}

/* a new module instance on the same hardware: no software state, new clocks (counts 0),
 * registers as they are; VIN's clock found open means VIN may still run, and the instance takes
 * references on VIN's open gates (hdmirx_init -> vin_adopt) */
static void instance(int w)
{
	static const struct hrx_timing t720 = { .htot = 1650, .hsync = 40, .hofs = 260, .hact = 1280,
		.vtot = 750, .vsync = 5, .vofs = 26, .vact = 720, .hpol = 1, .vpol = 1 };
	static const struct hrx_timing t1080 = { .htot = 2200, .hsync = 44, .hofs = 192, .hact = 1920,
		.vtot = 1125, .vsync = 5, .vofs = 42, .vact = 1080, .hpol = 1, .vpol = 1 };

	memset(&rx, 0, sizeof(rx));
	memset(refs, 0, sizeof(refs));
	rx.sys = sysr; rx.ctrl = ctrlr; rx.phy = phyr; rx.vin = vinr; rx.de = der;
	for (int i = 0; i < 4; i++) {
		clks[i] = (struct clk){ rx_gates[i].offset, rx_gates[i].bit };
		rx.gate_clks[i] = &clks[i];
	}
	hrx_init(&rx.core, &ops, &rx);
	vin_adopt(&rx);
	rx.core.t = w == 1920 ? t1080 : t720;
	mode_w = rx.core.t.hact; mode_h = rx.core.t.vact; mode_ht = rx.core.t.htot; mode_vt = rx.core.t.vtot;
	rx.vin_fault = "none";
	rx.state = "test";
}

/* registers as after boot (receiver and VIN clocks gated), the source locked, a new instance */
static void boot(int w)
{
	memset(sysr, 0, sizeof(sysr)); memset(ctrlr, 0, sizeof(ctrlr)); memset(phyr, 0, sizeof(phyr));
	memset(vinr, 0, sizeof(vinr)); memset(der, 0, sizeof(der));
	sysr[SYS_GATE2 / 4] = ALL_GATES;
	phyr[PHY_PLL30 / 4] = 0x0107110c;
	present = tmds = refclk = 1;
	present_reads = clock_reads = clock_t21 = clock_reset = clock_acks = parked = busy = sts_stuck = 0;
	line_held = intc_sticky = 0;
	refire = 0;
	script = NULL;
	irq_us = 20;
	gap_us = 0;
	smp_kernel = 0; dt_intc = 1;
	instance(w);
	assert(!rx.vin_left);
	counters();
	underflow = 0;
}

/* faults any test may never produce */
static void sane(void)
{
	assert(!gated_running && !vin_gated && !unclocked_resets && !warned && !underflow);
}

/* the start of a jiffy */
static void align_window(void)
{
	now_us = (now_us / 10000 + 1) * 10000;
}

/* a capture as link_probe and capture_frame run it: the receiver clock scope, then capture_frame
 * through the VIN start (buffered = the buffered stream with its interrupt) */
static int session_try(struct session *s, int buffered)
{
	assert(!take_gates(&rx, SYS_GATE2, BIT(11) | BIT(12), &link_gate));
	return capture_start(&rx, s, buffered, false);
}
static void session_start(struct session *s, int buffered)
{
	assert(session_try(s, buffered) == 1 && (vinr[VIN_CNTR / 4] & 1));
	if (buffered)
		assert(s->irq_mode && (request_flags & IRQF_NO_THREAD) && intc_on() && vinr[VIN_INT_EN / 4] == 0xd);
}

/* capture_frame after its loop (interrupt freed, VIN stopped and restored), link_probe's end */
static struct stop session_stop(struct session *s, int frame_result)
{
	struct stop r = capture_stop(&rx, s, frame_result);

	assert(!intc_on());
	put_gates(&rx, link_gate);
	return r;
}

/* every gate closed again and no clock count left */
static void gates_closed(void)
{
	assert((sysr[SYS_GATE2 / 4] & ALL_GATES) == ALL_GATES && !rx.vin_held);
	assert(!refs[9] && !refs[11] && !refs[12]);
}

/* VIN still counted running: VIN's and the receiver's clocks open and held, one reference each */
static void held_gates(void)
{
	assert(rx.vin_left && rx.vin_held == (BIT(9) | BIT(11)) && !gated(9) && !gated(11) && gated(12));
	assert(refs[9] == 1 && refs[11] == 1 && !refs[12]);
}

/* The VIN interrupt never keeps the line up: every call ends with the status read acknowledged
 * (checked by reading it back), with IRQ_NONE, or with the line switched off at the controller;
 * no VIN register is touched while the PHY reports no clock; whatever keeps the line up, more
 * than VIN_IRQ_BUDGET calls in a jiffy switch it off. flow = 0: drm1's controller as installed;
 * 1: with the proposed mask and level flow handler. */
static void check_irq(int flow)
{
	static const u32 again[] = { 0, 8, 1, 5 };	/* line held, input error, FINISH, + overflow */
	unsigned long long t0;
	struct stop r;
	u32 cntr;
	int calls;

	level_flow = flow;
	/* harness self-check: with a controller that ignores the mask (as disable_irq_nosync on
	 * drm1) the same loss keeps calling the handler until the dispatcher's limit */
	if (!flow) {
		boot(1280); session_start(&S, 1);
		present = 0; tmds = 0; intc_sticky = 1;
		vinr[VIN_INT_STS / 4] = 1;
		assert(dispatch(LIMIT) == LIMIT);
		intc_sticky = 0;
	}

	/* +5V present, FINISH (frame start pending too): one call, acknowledged, next slot latched */
	boot(1280); session_start(&S, 1);
	vinr[VIN_INT_STS / 4] = 3;
	counters();
	assert(dispatch(LIMIT) == 1 && !line_up() && intc_on());
	assert(rx.frame_ready && rx.writer_y != HRX_PRESENT_BASE && vinr[VIN_Y_O / 4] == rx.writer_y);
	assert(!rx.line_offs && !(rx.irq_status & VIN_IRQ_OFF) && !vin_unclocked_writes && !vin_unclocked_reads);
	r = session_stop(&S, 0);
	assert(!r.stop && r.restored && !r.ret && !rx.writer_y);
	gates_closed(); sane();

	/* +5V and TMDS gone with the line up (an unplug): the PHY reports no clock, so one call, VIN
	 * neither read nor written, the line off at the controller. The vendor reads the status,
	 * votes and returns with it pending; on this controller it would be entered again at once. */
	boot(1280); session_start(&S, 1);
	present = 0; tmds = 0;
	vinr[VIN_INT_STS / 4] = 8;		/* input error as the source goes */
	counters();
	assert(dispatch(LIMIT) == 1 && !intc_on() && line_up());
	assert(!vin_writes && !vin_reads && vinr[VIN_INT_STS / 4] == 8);
	assert((rx.irq_status & VIN_IRQ_NOCLOCK) && rx.line_offs == 1 && wakeups);
	r = session_stop(&S, -ENOLINK);		/* worker: line freed, PLL parked, VIN stopped */
	assert(!r.stop && r.restored && r.ret == -ENOLINK && park_write && park_write < first_vin_write);
	assert(!vinr[VIN_INT_EN / 4] && !(vinr[VIN_CNTR / 4] & 1) && !vin_unclocked_writes && !vin_unclocked_reads);
	gates_closed(); sane();

	/* +5V present, TMDS gone (the laptop's display switched off), input error pending: the
	 * same. The vendor's handler, which looks at +5V only, acknowledges and re-reads VIN here. */
	boot(1280); session_start(&S, 1);
	tmds = 0;
	vinr[VIN_INT_STS / 4] = 8;
	counters();
	assert(dispatch(LIMIT) == 1 && !intc_on() && !vin_reads && !vin_writes);
	assert((rx.irq_status & VIN_IRQ_NOCLOCK) && !(rx.irq_status & VIN_IRQ_NOLINK));
	r = session_stop(&S, -ENOLINK);
	assert(!r.stop && r.restored && park_write && park_write < first_vin_write);
	assert(!vin_unclocked_reads && !vin_unclocked_writes);
	gates_closed(); sane();

	/* and no clock even on the parked PLL: the line stays off with the status pending, the
	 * stop leaves VIN alone, its clocks on and the slot it may write in vin_writer */
	boot(1280); session_start(&S, 1);
	tmds = 0; refclk = 0;
	vinr[VIN_INT_STS / 4] = 1;
	counters();
	assert(dispatch(LIMIT) == 1 && !intc_on() && !vin_reads && !vin_writes);
	r = session_stop(&S, -ENOLINK);
	assert(r.stop == -ENOLINK && !vin_reads && !vin_writes && rx.vin_left && line_up() && !intc_on());
	assert(rx.vin_held == (BIT(9) | BIT(11)) && rx.writer_y == HRX_PRESENT_BASE);
	sane();

	/* +5V voted absent while the PHY still reports TMDS: the status read with the clock,
	 * nothing written, the line off (the vendor returns with the status pending) */
	boot(1280); session_start(&S, 1);
	present = 0;
	vinr[VIN_INT_STS / 4] = 8;
	counters();
	assert(dispatch(LIMIT) == 1 && !intc_on() && vin_reads == 1 && !vin_writes && !vin_unclocked_reads);
	assert((rx.irq_status & VIN_IRQ_NOLINK) && rx.line_offs == 1);

	/* +5V at the first vote only: acknowledged (vendor: returns there), then off */
	boot(1280); session_start(&S, 1);
	present_reads = 11;
	vinr[VIN_INT_STS / 4] = 1;
	counters();
	assert(dispatch(LIMIT) == 1 && !intc_on() && !(vinr[VIN_INT_STS / 4] & 0xf));
	assert((rx.irq_status & VIN_IRQ_NOLINK) && vin_writes == 1 && !rx.frame_ready);

	/* an acknowledge that does not take (a status behind a stopped clock): two, then off */
	boot(1280); session_start(&S, 1);
	sts_stuck = 1;
	vinr[VIN_INT_STS / 4] = 1;
	counters();
	assert(dispatch(LIMIT) == 1 && !intc_on() && vin_writes == 2 && (rx.irq_status & VIN_IRQ_STUCK));
	sts_stuck = 0;
	r = session_stop(&S, -ENOLINK);
	assert(!r.stop && r.restored);
	gates_closed(); sane();

	/* Whatever keeps the line up as the handler returns, the line is off after VIN_IRQ_BUDGET + 1
	 * calls in one jiffy: a cause outside VIN_INT_STS (IRQ_NONE), an input error, a FINISH (VIN
	 * finishing frames faster than the handler, garbage syncs with +5V up), FINISH with an
	 * overflow. A FINISH does not renew the budget. */
	for (unsigned int i = 0; i < ARRAY_SIZE(again); i++) {
		boot(1280); session_start(&S, 1);
		align_window();
		line_held = !again[i];
		refire = again[i];
		vinr[VIN_INT_STS / 4] = again[i];
		counters();
		assert(dispatch(LIMIT) == VIN_IRQ_BUDGET + 1 && !intc_on() && (rx.irq_status & VIN_IRQ_FLOOD));
		assert(nones == (again[i] ? 0 : VIN_IRQ_BUDGET) && rx.line_offs == 1);
		assert(rx.vin_count == (again[i] == 1 ? VIN_IRQ_BUDGET : 0) && !vin_unclocked_writes);
		line_held = 0;
		refire = 0;
	}

	/* a storm that starts ten calls before a jiffy ends: back to back it stops after
	 * VIN_IRQ_BUDGET + 1 calls all the same; with gaps over VIN_IRQ_GAP_NS between the calls
	 * the per-jiffy budget takes it: the rest of that window, then the budget of the next, never
	 * more than 2 * VIN_IRQ_BUDGET + 1 calls */
	for (int spaced = 0; spaced < 2; spaced++) {
		boot(1280); session_start(&S, 1);
		gap_us = spaced ? VIN_IRQ_GAP_NS / 1000 + 10 : 0;
		align_window();
		now_us += 10000 - 10 * (irq_us + gap_us);
		refire = 1;
		vinr[VIN_INT_STS / 4] = 1;
		counters();
		calls = dispatch(LIMIT);
		assert(calls == (spaced ? 10 : 0) + VIN_IRQ_BUDGET + 1 && calls <= 2 * VIN_IRQ_BUDGET + 1);
		assert(!intc_on() && (rx.irq_status & VIN_IRQ_FLOOD) && rx.line_offs == 1);
		refire = 0;
	}

	/* The back-to-back bound does not depend on how long a call takes: a call of 100 us up to
	 * 20 ms (slow MMIO, other handlers within the call) and up to 200 us between a return and
	 * the next entry (other handlers): VIN_IRQ_BUDGET + 1 calls, an input error and a line held
	 * up for a cause outside VIN_INT_STS (IRQ_NONE) alike. */
	{
		static const unsigned int dur[] = { 20, 100, 300, 313, 400, 700, 2000, 20000 };
		static const unsigned int gaps[] = { 0, 5, 200 };

		for (unsigned int i = 0; i < ARRAY_SIZE(dur); i++)
			for (unsigned int j = 0; j < ARRAY_SIZE(gaps); j++)
				for (int held = 0; held < 2; held++) {
					boot(1280); session_start(&S, 1);
					irq_us = dur[i];
					gap_us = gaps[j];
					line_held = held;
					refire = held ? 0 : 8;
					vinr[VIN_INT_STS / 4] = refire;
					counters();
					assert(dispatch(LIMIT) == VIN_IRQ_BUDGET + 1 && !intc_on());
					assert((rx.irq_status & VIN_IRQ_FLOOD) && rx.line_offs == 1);
					assert(nones == (held ? VIN_IRQ_BUDGET : 0));
					line_held = 0;
					refire = 0;
				}
		irq_us = 20;
		gap_us = 0;
	}

	/* ordinary traffic never trips it: 10 s of FINISH at 60 Hz, each frame with 31 more error
	 * events 50 us apart (up to 32 calls in one jiffy, 31 back to back). 33 error events in one
	 * jiffy do: the worker then ends the capture with -EPIPE and relocks (the previous receiver
	 * acknowledged each and dropped the frame). */
	boot(1280); session_start(&S, 1);
	align_window();
	counters();
	t0 = now_us;
	for (int f = 0; f < 600; f++) {
		now_us = t0 + 16667ull * (f + 1);
		vinr[VIN_INT_STS / 4] |= 1;
		assert(dispatch(LIMIT) == 1);
		for (unsigned int e = 0; e < VIN_IRQ_BUDGET - 1; e++) {
			now_us += 50;
			vinr[VIN_INT_STS / 4] |= 8;
			assert(dispatch(LIMIT) == 1);
		}
	}
	assert(intc_on() && !rx.line_offs && !(rx.irq_status & VIN_IRQ_OFF) && rx.vin_count == 600);
	align_window();
	for (unsigned int e = 0; e <= VIN_IRQ_BUDGET; e++) {
		now_us += 50;
		vinr[VIN_INT_STS / 4] |= 8;
		assert(dispatch(LIMIT) == 1);
	}
	assert(!intc_on() && (rx.irq_status & VIN_IRQ_FLOOD) && rx.line_offs == 1);

	/* +5V lost while the next slot is programmed (after Y_O and Y_E): nothing latched */
	boot(1280); session_start(&S, 1);
	present_reads = 41;			/* two votes of the handler, the Y_O and Y_E votes */
	vinr[VIN_INT_STS / 4] = 1;
	cntr = vinr[VIN_CNTR / 4];
	counters();
	assert(dispatch(LIMIT) == 1 && !intc_on() && (rx.irq_status & VIN_IRQ_NOLINK));
	assert(vin_writes == 3 && vinr[VIN_CNTR / 4] == cntr && rx.writer_y == HRX_PRESENT_BASE && !rx.frame_ready);

	/* not used where the line cannot be switched off: SMP kernel, or no enable bank in the DT */
	boot(1280);
	smp_kernel = 1;
	assert(vin_irq_start(&rx) == -ENODEV && !intc_on() && !rx.vin_virq);
	smp_kernel = 0; dt_intc = 0;
	assert(vin_irq_start(&rx) == -ENODEV && !intc_on());
	dt_intc = 1;
	dt_intc = 2;				/* another enable bank: SYS_INTC_EN1 is not the line's */
	assert(vin_irq_start(&rx) == -ENODEV && !intc_on() && !rx.vin_virq);
	dt_intc = 1;
	assert(!vin_irq_start(&rx) && intc_on());
	vin_irq_stop(&rx);
	sane();
	level_flow = 0;
}

/* Owner stop with the source still locked: vendor hdmi_rx_stop order, no PLL park. */
static void check_stop_locked(void)
{
	struct stop r;

	boot(1280); session_start(&S, 1);
	counters();
	r = session_stop(&S, 0);
	assert(!r.stop && r.restored && !r.ret && !phy30_writes && !vin_unclocked_writes && !sub_resets);
	assert(!(vinr[VIN_CNTR / 4] & 1) && !vinr[VIN_INT_EN / 4] && freed_irq && !rx.writer_y);
	assert(vinr[VIN_OV_ACT / 4] == S.saved[16] && vinr[VIN_CFG0 / 4] == S.saved[0] && !rx.vin_left);
	gates_closed(); sane();
}

/* The session is cancelled while its start waits for a free page (present_next): -ECANCELED,
 * not a loss, so the stop sees the link and parks no PLL that is still locked. */
static void check_cancel_start(void)
{
	struct stop r;

	boot(1280);
	rx.stream_ddc_error = -EIO;		/* o_cancel() on the worker */
	assert(session_try(&S, 1) == 2 && S.ret == -ECANCELED && !S.started && !requests);
	rx.stream_ddc_error = 0;
	counters();
	r = session_stop(&S, 0);
	assert(!r.stop && r.restored && r.ret == -ECANCELED && !phy30_writes && !sub_resets && first_vin_write);
	assert(!(vinr[VIN_CNTR / 4] & 1) && !rx.vin_left && !rx.vin_orig_valid && !rx.writer_y);
	gates_closed(); sane();
}

/* Loss or mode change: the PLL is parked before the first VIN write, as the vendor's ISRs; an
 * error with the source and mode unchanged does not park. */
static void check_loss_parked(void)
{
	struct stop r;

	boot(1280); session_start(&S, 1);
	tmds = 0;
	counters();
	r = session_stop(&S, -ENOLINK);
	assert(!r.stop && r.restored && r.ret == -ENOLINK && !sub_resets);
	assert(park_write && park_write < first_vin_write && !vin_unclocked_writes && !vin_unclocked_reads);
	assert(phyr[PHY_CTRL2C / 4] == PHY_2C_REFCLK && !(vinr[VIN_CNTR / 4] & 1));
	gates_closed(); sane();
	boot(1280); session_start(&S, 0);
	mode_w = 1920;				/* mode change, clock still present */
	counters();
	r = session_stop(&S, -ENOLINK);
	assert(!r.stop && park_write && park_write < first_vin_write);
	gates_closed(); sane();
	boot(1280); session_start(&S, 1);
	counters();
	r = session_stop(&S, -EPIPE);
	assert(!r.stop && r.ret == -EPIPE && !phy30_writes);
	gates_closed(); sane();
}

/* No clock even on the reference PLL: VIN is not read or written, not reset, its clocks and
 * the receiver's stay on, the snapshot waits, vin_writer names the slot VIN may still write and
 * every probe that would power the PHY without owning the pool (phy-base, mode-*, vin-*) is
 * refused. When the source is back the
 * next start stops the leftover VIN with its clock, requests its line again without a storm, and
 * the capture after it restores VIN as it was before the first. */
static void check_no_clock_then_return(void)
{
	u32 before[ARRAY_SIZE(vinr)], first[ARRAY_SIZE(vin_cfg)];
	unsigned long long t0;
	struct stop r;

	boot(1280);
	vinr[VIN_H_SYNC / 4] = 0x00300000;	/* VIN before any capture, recognisable */
	vinr[0x60 / 4] = 0x0000abcd;
	memcpy(before, vinr, sizeof(before));
	session_start(&S, 1);
	memcpy(first, S.saved, sizeof(first));
	assert(!vin_probe_refused(&rx, "mode-eq"));
	tmds = refclk = 0;
	vinr[VIN_INT_STS / 4] = 9;		/* FINISH and an input error pending, the line off */
	assert(dispatch(LIMIT) == 1 && !intc_on());
	counters();
	t0 = now_us;
	r = session_stop(&S, -ENOLINK);
	assert(r.stop == -ENOLINK && r.ret == -ENOLINK && r.restored && now_us - t0 >= 2001);
	assert(!vin_reads && !vin_writes && !sub_resets && park_write);
	assert(rx.vin_left && rx.vin_orig_valid && !strcmp(rx.vin_fault, "stop-no-clock"));
	assert(!gated(9) && !gated(11) && gated(12) && rx.vin_held == (BIT(9) | BIT(11)));
	assert(refs[9] == 1 && refs[11] == 1 && !refs[12]);
	assert(rx.writer_y == HRX_PRESENT_BASE && (vinr[VIN_CNTR / 4] & 1));
	assert(vin_probe_refused(&rx, "phy-base") && vin_probe_refused(&rx, "mode-timing") &&
	       vin_probe_refused(&rx, "mode-eq") && vin_probe_refused(&rx, "mode-config"));
	assert(vin_probe_refused(&rx, "vin-frame") && vin_probe_refused(&rx, "vin-cea") &&
	       vin_probe_refused(&rx, "vin-reset") && vin_probe_refused(&rx, "vin-cont"));
	assert(!vin_probe_refused(&rx, "link-read") && !vin_probe_refused(&rx, "ctrl-interface"));
	sane();
	/* source back, VIN still enabled and busy for 30 more reads */
	tmds = refclk = 1;
	busy = 30;
	counters();
	session_start(&S, 1);
	assert(!sub_resets && !rx.vin_left && !rx.vin_held && S.reset_touched && !vin_probe_refused(&rx, "mode-eq"));
	assert(!memcmp(S.saved, first, sizeof(first)) && first_vin_write && refs[9] == 1 && refs[11] == 1);
	assert(dispatch(LIMIT) == 0 && intc_on());	/* line requested again, status clean */
	vinr[VIN_INT_STS / 4] = 1;
	assert(dispatch(LIMIT) == 1 && !line_up() && intc_on());
	r = session_stop(&S, 0);
	assert(!r.stop && r.restored && !r.ret && !rx.vin_orig_valid && !rx.writer_y);
	assert(vinr[VIN_H_SYNC / 4] == before[VIN_H_SYNC / 4] && vinr[0x60 / 4] == before[0x60 / 4]);
	assert(!((vinr[VIN_CFG0 / 4] ^ before[VIN_CFG0 / 4]) & vin_cfg[0].mask));
	assert((vinr[VIN_CNTR / 4] & ~BIT(31)) == before[VIN_CNTR / 4]);	/* bit 31: hw_cfg_update */
	gates_closed(); sane();
	/* the single-page capture (no handoff, vin_writer 0 while it runs): VIN aimed at buf_phys,
	 * left running it is named there, and the start that stops it clears it */
	boot(1280); session_start(&S, 0);
	assert(!rx.writer_y);
	tmds = refclk = 0;
	r = session_stop(&S, -ENOLINK);
	assert(r.stop == -ENOLINK && rx.vin_left && rx.writer_y == buf_phys);
	tmds = refclk = 1;
	session_start(&S, 0);
	assert(!rx.vin_left && !rx.writer_y);
	r = session_stop(&S, 0);
	assert(!r.stop && r.restored && !rx.writer_y);
	gates_closed(); sane();
}

/* The source goes between the VIN setup and its start: the link is checked right before the
 * start, VIN is not started; without any clock it is not restored either, but as it does not
 * run its clocks may go and the restore waits for the next start; with the parked reference
 * clock it is restored at once. */
static void check_early_no_clock(void)
{
	struct stop r;

	boot(1280);
	clock_t21 = 52;		/* the start check, the five buffer votes, then gone */
	assert(session_try(&S, 1) == 2 && S.ret == -ENOLINK && !S.started && !(vinr[VIN_CNTR / 4] & 1));
	assert(!vin_unclocked_writes && !requests && !vinr[VIN_INT_EN / 4]);
	counters();
	r = session_stop(&S, 0);
	assert(r.stop == -ENOLINK && r.ret == -ENOLINK && !vin_reads && !vin_writes && park_write);
	assert(!rx.vin_left && rx.vin_orig_valid && !rx.writer_y);
	gates_closed(); sane();
	boot(1280);
	clock_t21 = 52;
	assert(session_try(&S, 0) == 2 && S.ret == -ENOLINK);
	refclk = 1;
	counters();
	r = session_stop(&S, 0);
	assert(!r.stop && r.ret == -ENOLINK && r.restored && park_write < first_vin_write && !rx.vin_orig_valid);
	gates_closed(); sane();
}

/* VIN that stays busy (1080p FINISH stall): reset with the clock reported, as the previous
 * receiver did, then restored and gated; without a clock it stays as it is, clocks on. */
static void check_stuck_busy(void)
{
	unsigned long long t0;
	struct stop r;

	boot(1920); session_start(&S, 1);
	busy = -1;
	counters();
	t0 = now_us;
	r = session_stop(&S, -ETIMEDOUT);	/* no-finish, link up */
	assert(!r.stop && r.restored && r.ret == -ETIMEDOUT && sub_resets == 1 && reset_writes == 2);
	assert(!strcmp(rx.vin_fault, "stop-reset") && now_us - t0 >= 100000 && !phy30_writes);
	assert(vinr[VIN_CFG0 / 4] == S.saved[0] && vinr[VIN_OV_ACT / 4] == S.saved[16] && vinr[0x60 / 4] == S.extra[0]);
	assert(!rx.writer_y && !rx.vin_left);
	gates_closed(); sane();
	/* after a loss: allowed because the parked PLL gives the PHY a clock */
	boot(1920); session_start(&S, 1);
	busy = -1;
	tmds = 0;
	counters();
	r = session_stop(&S, -ENOLINK);
	assert(!r.stop && r.restored && sub_resets == 1 && park_write && park_write < first_vin_write);
	gates_closed(); sane();
	/* the clock goes while VIN is waited for: no reset, no further VIN read, clocks stay on */
	boot(1920); session_start(&S, 1);
	busy = -1;
	clock_reads = 50;
	counters();
	r = session_stop(&S, 0);
	assert(r.stop == -ETIMEDOUT && r.ret == -ENOLINK && !sub_resets && sts_reads == 50);
	assert(!vin_unclocked_reads && rx.vin_left && !strcmp(rx.vin_fault, "stop-busy"));
	assert(rx.vin_held == (BIT(9) | BIT(11)) && !gated(9) && !gated(11) && rx.writer_y == HRX_PRESENT_BASE);
	sane();
	/* VIN then finishes on its own: the next start finds it disabled and idle, clears vin_left
	 * and vin_writer and gates its clocks at the end, with no reset */
	busy = 0;
	tmds = refclk = 1;
	counters();
	session_start(&S, 0);
	assert(!rx.vin_left && !rx.writer_y && !sub_resets && !rx.vin_held && !(S.initial & BIT(31)));
	r = session_stop(&S, 0);
	assert(!r.stop && r.restored && !r.ret);
	gates_closed(); sane();
	/* gone during the reset pulse: VIN is not read back, it counts as busy (clocks stay on) */
	boot(1920); session_start(&S, 1);
	busy = -1;
	clock_reset = 1;
	counters();
	r = session_stop(&S, 0);
	assert(r.stop == -ETIMEDOUT && sub_resets == 1 && sts_reads == 100 && rx.vin_left);
	assert(!vin_unclocked_reads && !vin_unclocked_writes && rx.vin_held == (BIT(9) | BIT(11)));
	sane();
	/* gone exactly at the last poll: the reset still needs the clock, so none */
	boot(1920); session_start(&S, 1);
	busy = -1;
	clock_reads = 100;
	counters();
	r = session_stop(&S, 0);
	assert(r.stop == -ETIMEDOUT && !sub_resets && sts_reads == 100 && rx.vin_left);
	sane();
	/* and a later start with the source back recovers it: stop, 100 ms, reset, capture */
	tmds = refclk = 1;
	counters();
	session_start(&S, 1);
	assert(sub_resets == 1 && !rx.vin_left && (vinr[VIN_CNTR / 4] & 1));
	r = session_stop(&S, 0);
	assert(!r.stop && r.restored);
	gates_closed(); sane();
}

/* The buffered 1080p retry: a one-shot that does not stop is reset while the link and the PHY
 * clock are confirmed (vin_retry_allowed), and only then; its polls stop with the clock. */
static void check_retry(void)
{
	bool touched = false;
	struct stop r;
	u32 cfg0, cfg1;

	boot(1920); session_start(&S, 0);
	cfg0 = vinr[VIN_CFG0 / 4];
	cfg1 = vinr[VIN_CFG1 / 4];
	busy = -1;
	counters();
	assert(!vin_retry_shot(&rx, &S.vc, HRX_PRESENT_BASE, S.plane, S.extra, &touched));
	assert(touched && sub_resets == 1 && rx.vin_restarts == 1 && (vinr[VIN_CNTR / 4] & 1));
	/* the running configuration is back after the reset */
	assert(vinr[VIN_Y_O / 4] == HRX_PRESENT_BASE && vinr[VIN_CFG0 / 4] == cfg0 && vinr[VIN_CFG1 / 4] == cfg1);
	(void)session_stop(&S, 0);
	gates_closed(); sane();
	boot(1920); session_start(&S, 0);
	busy = -1;
	clock_reads = 20;			/* the source goes during the one-shot stop */
	counters();
	touched = false;
	assert(vin_retry_shot(&rx, &S.vc, HRX_PRESENT_BASE, S.plane, S.extra, &touched) == -ENOLINK);
	assert(!touched && !sub_resets && sts_reads == 20 && !vin_unclocked_reads && !vin_unclocked_writes);
	sane();
	/* the source goes during the reset pulse: nothing read back or restored without the clock;
	 * the stop restores VIN (reset_touched) once a clock is there again */
	boot(1920); session_start(&S, 0);
	busy = -1;
	clock_reset = 1;
	counters();
	touched = false;
	assert(vin_retry_shot(&rx, &S.vc, HRX_PRESENT_BASE, S.plane, S.extra, &touched) == -ENOLINK);
	assert(touched && sub_resets == 1 && !vin_unclocked_reads && !vin_unclocked_writes);
	S.reset_touched = touched;
	clock_reset = 0;
	refclk = 1;				/* the parked PLL gives the stop a clock */
	r = session_stop(&S, -ENOLINK);
	assert(!r.stop && r.restored && park_write && vinr[VIN_CFG0 / 4] == S.saved[0] && vinr[0x60 / 4] == S.extra[0]);
	gates_closed(); sane();
}

/* A module reload finds VIN from its registers alone: enabled, interrupt enables on, busy,
 * left by an earlier instance whose stop had no clock. VIN's clock found open marks it as
 * possibly running until a capture stops it; the new instance takes references on VIN's open
 * gates, so the capture that stops VIN gates them and a later load finds them closed. */
static void check_reload(void)
{
	struct stop r;

	/* earlier instance: capture, then the source went without a clock */
	boot(1280); session_start(&S, 1);
	tmds = refclk = 0;
	r = session_stop(&S, -ENOLINK);
	assert(r.stop == -ENOLINK && rx.vin_left);
	vinr[VIN_INT_STS / 4] |= 1;		/* with a FINISH pending */
	/* enabled, not busy: the new instance disables it, windows closed at their own starts */
	instance(1280);
	assert(vin_probe_refused(&rx, "phy-base") && !rx.writer_y);
	held_gates();
	tmds = refclk = 1;
	counters();
	assert(session_try(&S, 0) == 1 && !sub_resets && !phy30_writes && first_vin_write);
	assert((S.initial & 1) && closed_ov == (26u | 26u << 16) && closed_ev == 0x0fff0fff);
	assert(!rx.vin_left && !vin_probe_refused(&rx, "phy-base"));
	(void)session_stop(&S, 0);
	gates_closed(); sane();
	/* and the load after that finds nothing left: VIN's clocks gated, no flag, probes allowed */
	instance(1280);
	assert(!rx.vin_left && !rx.vin_held && !vin_probe_refused(&rx, "phy-base"));
	gates_closed();
	/* enabled and busy: stopped, 100 ms, reset with the source's clock; the line requested
	 * again does not storm; the same at 1080p */
	for (int w = 1280; w <= 1920; w += 640) {
		boot(w); session_start(&S, 1);
		tmds = refclk = 0;
		(void)session_stop(&S, -ENOLINK);
		busy = -1;
		vinr[VIN_INT_STS / 4] |= 9;
		instance(w);
		held_gates();
		tmds = refclk = 1;
		counters();
		assert(session_try(&S, 1) == 1 && sub_resets == 1 && !rx.vin_left);
		assert(dispatch(LIMIT) == 0 && intc_on());
		(void)session_stop(&S, 0);
		gates_closed(); sane();
	}
	/* stop-busy (VIN disabled, the clock gone while it was polled), then a reload: VIN goes idle
	 * on its own; the start finds it so without a reset and gates its clocks */
	boot(1920); session_start(&S, 1);
	busy = -1;
	clock_reads = 50;
	r = session_stop(&S, 0);
	assert(r.stop == -ETIMEDOUT && rx.vin_left && !strcmp(rx.vin_fault, "stop-busy"));
	busy = 0;
	instance(1920);
	held_gates();
	tmds = refclk = 1;
	counters();
	assert(session_try(&S, 1) == 1 && !sub_resets && !rx.vin_left);
	(void)session_stop(&S, 0);
	gates_closed(); sane();
	/* the link drops between capture_frame's check and the leftover's own: relock, no park, the
	 * adopted references stay held */
	boot(1280); session_start(&S, 1);
	tmds = refclk = 0;
	(void)session_stop(&S, -ENOLINK);
	instance(1280);
	tmds = refclk = 1;
	clock_reads = 1;
	counters();
	assert(session_try(&S, 1) == 0 && S.ret == -ENOLINK && !phy30_writes && !vin_writes && rx.vin_left);
	put_gates(&rx, link_gate);
	held_gates(); sane();
	/* the link gone at that start: -ENOLINK (relock), no park, VIN neither read nor written; the
	 * clocks stay held */
	boot(1280); session_start(&S, 1);
	tmds = refclk = 0;
	(void)session_stop(&S, -ENOLINK);
	instance(1280);
	counters();
	assert(session_try(&S, 1) == 0 && S.ret == -ENOLINK && !phy30_writes && !vin_writes && !vin_reads);
	put_gates(&rx, link_gate);
	held_gates(); sane();
	/* the same instance: VIN still counted running, its held clocks stay held */
	boot(1280); session_start(&S, 1);
	tmds = refclk = 0;
	(void)session_stop(&S, -ENOLINK);
	held_gates();
	counters();
	assert(session_try(&S, 1) == 0 && S.ret == -ENOLINK && !phy30_writes && !vin_writes && !vin_reads);
	put_gates(&rx, link_gate);
	held_gates(); sane();
}

/* ---- capture_frame's streaming loop, driven by a script run at each sleep and wait ---- */
static unsigned int s_frames, s_errors, s_step, s_clock_at;

static int vin_on_now(void) { return vinr[VIN_CNTR / 4] & 1; }
static void cancel(void) { rx.stream_ddc_error = -EIO; }

/* polled: a FINISH at each sleep while VIN runs, s_frames of them, then the session is cancelled */
static void s_polled_frames(void)
{
	if (!vin_on_now() || (vinr[VIN_INT_STS / 4] & 1))
		return;
	if (rx.vin_count >= s_frames)
		cancel();
	else
		vinr[VIN_INT_STS / 4] |= 1;
}
/* polled: an input error at each sleep; at error number s_clock_at the source goes as soon as
 * that error has been acknowledged (an unplug raises both) */
static void s_polled_errors(void)
{
	if (!vin_on_now() || (vinr[VIN_INT_STS / 4] & 8) || s_errors >= 20)
		return;
	vinr[VIN_INT_STS / 4] |= 8;
	if (++s_errors == s_clock_at)
		clock_acks = 1;
}
/* interrupt: a FINISH per wait, s_frames of them, then the session is cancelled */
static void s_irq_frames(void)
{
	if (rx.vin_count >= s_frames) {
		cancel();
		return;
	}
	vinr[VIN_INT_STS / 4] |= 1;
	assert(dispatch(LIMIT) == 1);
}
/* interrupt: an input error at the first wait, acknowledged by the handler with the clock;
 * the source goes at the next T21 read (the worker's link check) */
static void s_irq_error_unplug(void)
{
	if (s_step++)
		return;
	vinr[VIN_INT_STS / 4] |= 8;
	assert(dispatch(LIMIT) == 1 && intc_on());
	clock_t21 = 1;
}
/* interrupt: an unplug at the first wait, input error raised as the clock goes */
static void s_irq_unplug(void)
{
	if (s_step++)
		return;
	present = tmds = refclk = 0;
	vinr[VIN_INT_STS / 4] |= 8;
	assert(dispatch(LIMIT) == 1 && !intc_on());
}
/* interrupt: an input error that is back at once after every acknowledge */
static void s_irq_flood(void)
{
	if (s_step++)
		return;
	refire = 8;
	vinr[VIN_INT_STS / 4] |= 8;
	assert(dispatch(LIMIT) == VIN_IRQ_BUDGET + 1 && !intc_on());
	refire = 0;
}

/* boot, then a buffered streaming capture started polled (no interrupt bank in the DT) or with
 * the interrupt */
static void run_loop(int w, int irq)
{
	boot(w);
	dt_intc = irq;
	assert(session_try(&S, 1) == 1 && S.irq_mode == !!irq && S.streaming && S.continuous);
	dt_intc = 1;
	s_errors = s_step = s_clock_at = 0;
	s_frames = 5;
	counters();
}
/* the loop with `fn` as the source and VIN; its frame_result */
static int loop(void (*fn)(void))
{
	int rc;

	script = fn;
	rc = capture_loop(&rx, &S);
	script = NULL;
	rx.stream_ddc_error = 0;
	return rc;
}

/* The streaming loop, polled and with the interrupt: frames are taken, and when the source goes
 * while an input error is handled VIN is not read or written after the failed link check (the
 * worker relocks), in both modes; seven errors in a row end the capture as before, and the
 * error's status is read only with the clock. */
static void check_loop(void)
{
	struct stop r;

	/* polled frames, then a cancel: the stop with the link restores VIN */
	run_loop(1280, 0);
	assert(loop(s_polled_frames) == 0 && rx.vin_count == 5 && rx.vin_on && !strcmp(rx.state, "locked"));
	assert(!vin_unclocked_reads && !vin_unclocked_writes && !rx.dropped);
	r = session_stop(&S, 0);
	assert(!r.stop && r.restored && !r.ret && !rx.vin_on);
	gates_closed(); sane();

	/* frames with the interrupt */
	run_loop(1280, 1);
	assert(loop(s_irq_frames) == 0 && rx.vin_count == 5 && rx.vin_on && !rx.line_offs);
	assert(!vin_unclocked_reads && !vin_unclocked_writes);
	r = session_stop(&S, 0);
	assert(!r.stop && r.restored && !r.ret);
	gates_closed(); sane();

	/* polled, 1080p and 720p: the cable is pulled; VIN raises an input error, the poll still
	 * sees the clock, acknowledges the error, then the clock goes: the link check fails and
	 * VIN is not read again (loss, -ENOLINK); the stop finds no clock and leaves VIN */
	for (int w = 1280; w <= 1920; w += 640) {
		run_loop(w, 0);
		s_clock_at = 1;
		assert(loop(s_polled_errors) == -ENOLINK && rx.dropped == 1 && !strcmp(rx.vin_fault, "none"));
		assert(!vin_unclocked_reads && !vin_unclocked_writes && !tmds);
		r = session_stop(&S, -ENOLINK);
		assert(r.stop == -ENOLINK && r.ret == -ENOLINK && !vin_unclocked_reads && !vin_unclocked_writes);
		assert(!strcmp(rx.vin_fault, "stop-no-clock"));
		held_gates(); sane();
	}

	/* the same with the interrupt: the handler acknowledged the error with the clock, the
	 * worker's link check finds it gone */
	run_loop(1280, 1);
	assert(loop(s_irq_error_unplug) == -ENOLINK && rx.dropped == 1 && !strcmp(rx.vin_fault, "none"));
	assert(!vin_unclocked_reads && !vin_unclocked_writes && intc_on());
	r = session_stop(&S, -ENOLINK);
	assert(r.stop == -ENOLINK && !vin_unclocked_reads && !vin_unclocked_writes && !intc_on());
	held_gates(); sane();

	/* an unplug with the interrupt: the handler finds no clock and switches its line off */
	run_loop(1280, 1);
	assert(loop(s_irq_unplug) == -ENOLINK && rx.line_offs == 1 && !vin_reads && !vin_writes);
	r = session_stop(&S, -ENOLINK);
	assert(r.stop == -ENOLINK && !vin_reads && !vin_writes);
	held_gates(); sane();

	/* seven input errors in a row with the link up: -EPIPE as before, status read with the clock */
	run_loop(1280, 0);
	assert(loop(s_polled_errors) == -EPIPE && rx.dropped == 7 && !strcmp(rx.vin_fault, "input-error"));
	assert(!vin_unclocked_reads && !vin_unclocked_writes && sts_reads > 7);
	r = session_stop(&S, -EPIPE);
	assert(!r.stop && r.restored && r.ret == -EPIPE && !phy30_writes);
	gates_closed(); sane();

	/* the same, the source going as the seventh is acknowledged: no read without the clock */
	run_loop(1280, 0);
	s_clock_at = 7;
	assert(loop(s_polled_errors) == -EPIPE && rx.dropped == 7 && !strcmp(rx.vin_fault, "input-error"));
	assert(!rx.vin_fault_now && !vin_unclocked_reads && !vin_unclocked_writes);
	r = session_stop(&S, -EPIPE);
	assert(!strcmp(rx.vin_frame_fault, "input-error") && !strcmp(rx.vin_fault, "stop-no-clock"));
	assert(r.stop == -ENOLINK && !vin_unclocked_reads && !vin_unclocked_writes);
	held_gates(); sane();

	/* a flood with the interrupt: the line off after VIN_IRQ_BUDGET + 1 calls, -EPIPE, the stop
	 * with the link restores VIN and the worker relocks (counted in vin_line_offs) */
	run_loop(1280, 1);
	assert(loop(s_irq_flood) == -EPIPE && !strcmp(rx.vin_fault, "irq-flood") && rx.line_offs == 1);
	r = session_stop(&S, -EPIPE);
	assert(!r.stop && r.restored && r.ret == -EPIPE && !vin_unclocked_reads && !vin_unclocked_writes);
	gates_closed(); sane();
}

/* The vin-reset diagnostic (capture_frame with reset): the PHY clock is checked again after the
 * 10 ms VIN sub-reset; gone, VIN is not configured (-ENOLINK) and the stop leaves it alone. */
static void check_reset_probe(void)
{
	struct stop r;

	boot(1280);
	assert(!take_gates(&rx, SYS_GATE2, BIT(11) | BIT(12), &link_gate));
	counters();
	assert(capture_start(&rx, &S, false, true) == 1 && sub_resets == 1 && !vin_unclocked_writes);
	r = session_stop(&S, 0);
	assert(!r.stop && r.restored && !r.ret);
	gates_closed(); sane();

	boot(1280);
	assert(!take_gates(&rx, SYS_GATE2, BIT(11) | BIT(12), &link_gate));
	clock_reset = 1;			/* TMDS stops during the 10 ms pulse */
	counters();
	assert(capture_start(&rx, &S, false, true) == 2 && S.ret == -ENOLINK && sub_resets == 1);
	assert(!vin_unclocked_writes && !vin_unclocked_reads && strstr(rx.last, "after the VIN sub-reset"));
	clock_reset = 0;
	r = session_stop(&S, 0);
	assert(r.stop == -ENOLINK && r.ret == -ENOLINK && !vin_unclocked_writes && !vin_unclocked_reads);
	assert(!rx.vin_left && rx.vin_orig_valid);	/* reset, not started: its clocks may go */
	gates_closed(); sane();
}

/* The core's VIN open (vendor vin_drv_open): one look at the busy bit, no wait; the sub-reset
 * only when idle and only under sys_lock. */
static void check_open(void)
{
	unsigned long long t0;

	boot(1280);
	session_start(&S, 0);
	busy = -1;
	counters();
	t0 = now_us;
	assert(hrx_vin_setup(&rx.core, &S.vc) == HRX_OK);
	assert(!reset_writes && strstr(rx.last, "sub-reset skipped") && sts_reads == 1 && now_us == t0);
	busy = 0;
	counters();
	assert(hrx_vin_setup(&rx.core, &S.vc) == HRX_OK);
	assert(reset_writes == 2 && sub_resets == 1 && !(sysr[SYS_RESET / 4] & BIT(2)));
	clock_reset = 1;
	counters();
	assert(hrx_vin_setup(&rx.core, &S.vc) == HRX_NOSIGNAL && sub_resets == 1 && !vin_writes);
	assert(!vin_unclocked_reads && !vin_unclocked_writes);
	clock_reset = 0;
	tmds = refclk = 1;
	o_sys_rmw(&rx, HRX_VIN, 0, 1);			/* not a SYS register: refused */
	assert(warned == 1 && reset_writes == 2);
	warned = 0;
	(void)stripe_offset(0, 1280, 720);
	sane();
}

#ifndef TRACE
int main(void)
{
	reset_lock = &sys_lock;
	check_irq(0);
	check_irq(1);
	check_stop_locked();
	check_cancel_start();
	check_loss_parked();
	check_no_clock_then_return();
	check_early_no_clock();
	check_stuck_busy();
	check_retry();
	check_reload();
	check_loop();
	check_reset_probe();
	check_open();
	puts("PASS VIN: interrupt bounded on drm1's controller and on the proposed one (no PHY clock, +5V "
	     "loss, ack that does not take, any line held up: budget + 1 calls back to back whatever a call "
	     "takes, at most 2 * budget + 1 per jiffy; 60 Hz traffic untouched), no VIN access without a "
	     "PHY clock (interrupt, streaming loop polled and with the interrupt, vin-reset probe); stop "
	     "unparked with the link or after a cancel, parked after a loss; busy VIN reset only with a "
	     "clock (stop, 1080p retry, next start); reload cleans VIN from its registers and adopts its "
	     "open clocks, the load after finds them gated; VIN and receiver clocks never gated while VIN "
	     "may run, clock counts balanced; a VIN left running keeps its slot in vin_writer and refuses "
	     "PHY probes; locked SYS reset RMW");
	return 0;
}
#endif
"""

TRACE = r"""
#ifdef TRACE
/* Our vin_irq() (TRACE 1-4) and our capture stop (TRACE 5) in the vendor trace format, for
 * compare.py --guard isr-* / stopbusy (vin_guard.py) */
static void mark(const char *what) { printf("# ---- %s\n", what); }
int main(void)
{
	static const char *const name[] = { "", "frame", "irqlost", "irqvote2", "irqnoclk", "stopbusy" };
	char what[96];
	int calls;

	reset_lock = &sys_lock;
	boot(TRACE_1080 ? 1920 : 1280);
	session_start(&S, 1);
	snprintf(what, sizeof(what), "SCENARIO %s", name[TRACE]);
	mark(what);
	tracing = 1;
	if (TRACE == 1) {
		vinr[VIN_INT_STS / 4] = 1;
		mark("ISR VIN FINISH, +5V present");
		assert(dispatch(LIMIT) == 1);
		vinr[VIN_INT_STS / 4] = 1;
		present = 0;
		mark("ISR VIN FINISH, +5V absent");
		assert(dispatch(LIMIT) == 1);
	} else if (TRACE == 2) {
		present = 0;
		tmds = 0;
		vinr[VIN_INT_STS / 4] = 1;
		for (calls = 0; calls < 5 && line_up() && intc_on(); calls++) {
			snprintf(what, sizeof(what), "ISR VIN line asserted, +5V absent, entry %d", calls + 1);
			mark(what);
			dispatch(1);
		}
		snprintf(what, sizeof(what), "LINE %s after %d calls: VIN_INT_STS %x VIN_INT_EN %x intc %d",
			 line_up() && intc_on() ? "asserted" : line_up() ? "masked" : "low", calls,
			 vinr[VIN_INT_STS / 4], vinr[VIN_INT_EN / 4], intc_on());
		mark(what);
	} else if (TRACE == 3) {
		present_reads = 11;
		vinr[VIN_INT_STS / 4] = 1;
		mark("ISR VIN FINISH, +5V lost after the first vote");
		assert(dispatch(LIMIT) == 1);
	} else if (TRACE == 4) {
		tmds = 0;
		vinr[VIN_INT_STS / 4] = 1;
		mark("ISR VIN FINISH, +5V present, no TMDS clock");
		assert(dispatch(LIMIT) == 1);
		tracing = 0;
		boot(TRACE_1080 ? 1920 : 1280);
		session_start(&S, 1);
		tmds = 0;
		vinr[VIN_INT_STS / 4] = 8;
		tracing = 1;
		mark("ISR VIN input error, +5V present, no TMDS clock");
		assert(dispatch(LIMIT) == 1);
	} else {
		busy = -1;
		mark("capture stop, VIN busy, link up");
		(void)capture_stop(&rx, &S, 0);
	}
	tracing = 0;
	return 0;
}
#endif
"""

if __name__ == '__main__':
    sys.exit(main())
