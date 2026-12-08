#!/usr/bin/env python3
"""Emulate vendor HDMI RX: open/init/start, then run the 'hrx' control task with scripted events
and a simulated 'source present, PHY locked' register model. No hardware access.

--scenario drives one VIN teardown path after a connect with the VIN started (as on the projector:
VIN frame memory from DT mm-vin-fb-size): unplug (T21 GPIO ISR + HPD_DISCONNECT), unlock (PHY event
in the HRX ISR + PHY_UNLOCK), mode (mode-detector interrupt + MD_ERR reconnect), stop (hdmi_rx_stop),
busy (VIN busy while the connect opens it), frame (VIN frame-start ISR with +5V present, then absent),
irqlost (VIN interrupt pending as +5V goes: the VIN ISR entered again while a level-sensitive controller
would still see the line, up to 5 times, then the T21 edge ISR), irqvote2 (+5V present at the VIN ISR's
first vote only), irqnoclk (+5V present, TMDS clock gone, PLL not parked: the VIN ISR with frame start,
then with an input error), stopbusy (hdmi_rx_stop with VIN busy throughout).
--refclk 0 models a PHY that reports no clock even with its PLL parked on the reference clock."""
import sys, struct, time
from emu_hrx import DE, ROOT, Emu
import argparse
ap = argparse.ArgumentParser()
ap.add_argument('--out', default='task.txt')
ap.add_argument('--events', default=None)
ap.add_argument('--counter', type=int, default=80)       # 148.5 MHz -> 80, 74.25 -> 160
ap.add_argument('--vpath', type=int, default=4)
ap.add_argument('--budget', type=int, default=30_000_000)
ap.add_argument('-v', action='store_true')
ap.add_argument('--mode', default='1080p60')
ap.add_argument('--cfmt', type=int, default=0)
ap.add_argument('--scenario', default='none',
                choices=('none', 'unplug', 'unlock', 'mode', 'stop', 'busy', 'frame', 'irqlost', 'irqvote2',
                         'irqnoclk', 'stopbusy'))
ap.add_argument('--refclk', type=int, default=1)    # PHY 0x00 bit 1 once the PLL is parked on its reference
ap.add_argument('--tmds', type=int, default=None)   # TMDS clock during the teardown (default: 0 unplug/unlock)
a = ap.parse_args()
if a.events is None:
    a.events = '0x20,0x80,0x200' if a.scenario == 'none' else '0x20,0x200'
if a.tmds is None:
    a.tmds = 0 if a.scenario in ('unplug', 'unlock', 'irqlost', 'irqnoclk') else 1

e = Emu(dts=DE + '/golden.dts', verbose=a.v)
e.log_reads = True
marks = []
def mark(n): marks.append((len(e.mmio_log), n))
def logcall(n):
    def h(em):
        em.calls.append((em.seq, n, em.arg(0), em.arg(1), em.arg(2), em.where(em.reg('ra') - 8)))
        return 0
    return h
for n in ('pinmux_select_setting', 'msleep', 'usleep', 'udelay', 'hc_hdmi_i2cs_deinit', 'work_notifier_signal2',
          'work_notifier_signal', 'kshm_create', 'hc_clk_enable', 'hc_clk_disable', 'complete'):
    e.handlers[n] = logcall(n)
e.handlers['kshm_create'] = lambda em: em.malloc(0x80)
# pinmux structs: {num_pins, {func(u8), pin}} ; hotplugin T21 func0, detect T21 func3, cec none
PIN = {'hotplugin': (0, 117), 'detect': (3, 117)}
def pinmux(em):
    name = em.cstr(em.arg(1))
    em.calls.append((em.seq, 'fdt_pinmux', name))
    if name not in PIN:
        return 0
    s = em.malloc(16)
    em.w32(s, 1); em.w32(s + 4, PIN[name][0]); em.w32(s + 8, PIN[name][1])
    return s
e.handlers['fdt_get_property_pinmux'] = pinmux
# fake i2c slave
ops = e.malloc(32)
for i, n in enumerate(('i2cs_setddc', 'i2cs_setown', 'i2cs_write', 'i2cs_read')):
    ad = 0x8f080000 + 16 * i
    e.stubs[n] = ad; e.stub_by_addr[ad] = n; e.w32(ops + 4 * i, ad)
    e.handlers[n] = logcall(n)
i2cs = e.malloc(0x100); e.w32(i2cs, ops)
def i2cs_init(em):
    em.calls.append((em.seq, 'hc_hdmi_i2cs_initialize', em.arg(0)))
    return i2cs
e.handlers['hc_hdmi_i2cs_initialize'] = i2cs_init
# event script for xEventGroupWaitBits
evq = [int(x, 0) for x in a.events.split(',')]
def waitbits(em):
    want = em.arg(1)
    if not evq:
        raise RuntimeError('event script exhausted')
    v = evq.pop(0)
    em.calls.append((em.seq, 'EVENT', hex(v)))
    mark('EVENT 0x%x' % v)
    return v & want
e.handlers['xEventGroupWaitBits'] = waitbits

# ---- simulated hardware (reads)
# present/tmds: +5V and TMDS clock; parked: PHY 0x30 holds the reference-clock PLL setting;
# irq: interrupt status registers behave as W1C/set-clear pairs (scenario only, after the connect)
S = dict(present=1, tmds=1, parked=0, refclk=a.refclk, busy=0, irq=0, gpio_irq=0, phy_ev=0,
         md_ists=0, md_ien=0, vin_sts=0, present_left=None)
def bit(addr, b, val=1):
    old = e.mmio_read_cb.get(addr)
    def f(em, ad, cur):
        if old: cur = old(em, ad, cur)
        return (cur | (1 << b)) if val else (cur & ~(1 << b))
    e.mmio_read_cb[addr] = f
def level(addr, b, key):
    e.mmio_read_cb[addr] = lambda em, ad, cur: (cur & ~(1 << b)) | (int(bool(S[key])) << b)
def on_write(addr, fn):
    e.mmio_write_cb[addr] = lambda em, wa, new: fn(em, wa, new)
def t21(em, ad, cur):              # T21 = GPIO 117 input: +5V / plug present (gone after present_left reads)
    if S['present_left'] is not None:
        if S['present_left'] > 0:
            S['present_left'] -= 1
        else:
            S['present'] = 0
    return (cur & ~(1 << 21)) | (int(bool(S['present'])) << 21)
e.mmio_read_cb[0xb8800350] = t21
bit(0xb8810030, 0)                # ctrl PLL lock
bit(0xb8810418, 0)                # CEA / decoder ready
# PHY 0x00 bit 1: TMDS clock, or the reference clock once the PLL is parked (0x30 = 0x0187000d)
e.mmio_read_cb[0xb8814000] = lambda em, ad, cur: (cur & ~2) | (2 if S['tmds'] or (S['parked'] and S['refclk']) else 0)
def phy30(em, wa, new): S['parked'] = int(new == 0x0187000d)
on_write(0xb8814030, phy30)
def gpio_sts(em, ad, cur): return (cur & ~(1 << 21)) | (S['gpio_irq'] << 21) if S['irq'] else cur
e.mmio_read_cb[0xb880035c] = gpio_sts
def gpio_clr(em, wa, new):
    if S['irq'] and new >> 21 & 1: S['gpio_irq'] = 0
on_write(0xb880035c, gpio_clr)
def phy_ec_rd(em, ad, cur): return (cur & ~0xff00) | S['phy_ev'] if S['irq'] else cur
e.mmio_read_cb[0xb88140ec] = phy_ec_rd
def phy_ec_wr(em, wa, new):
    if S['irq']:
        S['phy_ev'] &= ~new & 0xff00
        em.mmio[wa] = new & ~0xff00
on_write(0xb88140ec, phy_ec_wr)
e.mmio_read_cb[0xb8810fc8] = lambda em, ad, cur: S['md_ists'] if S['irq'] else cur
e.mmio_read_cb[0xb8810fcc] = lambda em, ad, cur: S['md_ien'] if S['irq'] else cur
def md_iclr(em, wa, new): S['md_ists'] &= ~new
def md_ien_clr(em, wa, new): S['md_ien'] &= ~new
def md_ien_set(em, wa, new): S['md_ien'] |= new
on_write(0xb8810fd0, md_iclr); on_write(0xb8810fc0, md_ien_clr); on_write(0xb8810fc4, md_ien_set)
# VIN_INT_STS: [3:0] W1C status, bit 31 busy
e.mmio_read_cb[0xb8862008] = lambda em, ad, cur: S['vin_sts'] | (S['busy'] << 31) if S['irq'] or S['busy'] else cur
def vin_w1c(em, wa, new): S['vin_sts'] &= ~new & 0xf
on_write(0xb8862008, vin_w1c)
bit(0xb88140b4, 9); bit(0xb88140b4, 25); bit(0xb88140b8, 9)   # channel lock
bit(0xb88100fc, 0)                # HDCP key RAM write ready
MODES = {'1080p60': (2200, 192, 1920, 1125, 41, 1080, 16, 80), '720p60': (1650, 260, 1280, 750, 25, 720, 4, 160)}
ht, hofs, hact, vt, vofs, vact, vic, cnt = MODES[a.mode]
a.counter = cnt
def const(addr, v):
    e.mmio_read_cb[addr] = lambda em, ad, cur: v
const(0xb881014c, (ht << 16) | hofs); const(0xb8810150, hact); const(0xb8810164, vofs)
const(0xb8810168, vact); const(0xb8810170, vt); const(0xb8810180, 0x7)
bit(0xb8810360, 18)                       # PDEC_STS.avi_rcv
bit(0xb8810f80, 18)                       # PDEC_ISTS.avi_rcv_ists
const(0xb88103a4, (vic << 24) | (a.cfmt << 5))   # AVI PB: VIC, Y (0 RGB, 1 422, 2 444)
const(0xb88103a0, 0x000d0002)            # AVI HB: version 2, length 13
def phy54(em, ad, cur):
    return (8 << 28) | (cur & 0x0fff0000) | a.counter
e.mmio_read_cb[0xb8814054] = phy54

if a.scenario != 'none':
    e.w32(e.sym['g_sysdts'] + 28, 0xff0000)    # ve.mm_vin_fb_size from the stock DT: VIN gets frames
    S['busy'] = int(a.scenario == 'busy')
gdev = e.malloc(0x400)
edid = e.malloc(256)
e.wr(edid, open(ROOT / 'analysis/golden_reverse/porting/hdmi/golden-default-edid.bin', 'rb').read())
seq = [('hdmi_rx_init', (gdev,)), ('hdmi_rx_set_edid_data', (gdev, edid)), ('hdmi_rx_set_video_data_path', (gdev, a.vpath)),
       ('hdmi_rx_set_audio_data_path', (gdev, 203)), ('hdmi_rx_set_stop_mode', (gdev, 0)),
       ('hdmi_rx_set_rotate_mode', (gdev, 0)), ('hdmi_rx_set_mirror_mode', (gdev, 0)), ('hdmi_rx_start', (gdev,))]
t0 = time.time()
for name, args in seq:
    mark('%s%r' % (name, args[1:]))
    print(name, '->', e.call(name, *args, max_insn=a.budget))
task = e.tasks[0]
fn, arg = e.r32(task['param']), e.r32(task['param'] + 4)
mark('TASK hrx %s' % e.where(fn))
try:
    e.call(fn, arg, max_insn=a.budget)
except Exception as ex:
    print('TASK EXC', ex)
    print([e.tag(e.addr2sym[x]) for x in e.fn_hist[-40:]])
def task_run(events):
    evq[:] = events
    mark('TASK hrx %s' % e.where(fn))
    e.call(fn, arg, max_insn=a.budget)
def isr(irq, what):
    mark('ISR %s %s' % (what, e.where(e.isrs[irq][0])))
    e.call(e.isrs[irq][0], e.isrs[irq][1], max_insn=a.budget)
if a.scenario != 'none':
    mark('SCENARIO %s refclk=%d tmds=%d' % (a.scenario, a.refclk, a.tmds))
    S['irq'] = 1
    S['md_ien'] = 0x0bf0                      # "EN INT" (MD_IEN_SET) ran at the end of the connect
    if a.scenario == 'unplug':
        S.update(present=0, tmds=a.tmds, gpio_irq=1)
        isr(8, 'T21 edge')
        task_run([0x40, 0x200])
    elif a.scenario == 'unlock':
        S.update(tmds=a.tmds, phy_ev=0x900)     # PHY event [11:8] = 9, bit 15 = 0
        isr(0x35, 'PHY unlock')
        S['tmds'] = 1                           # the source is back for the task's reconnect
        task_run([0x10, 0x200])
    elif a.scenario == 'mode':
        S.update(tmds=a.tmds, md_ists=0x10)
        isr(0x35, 'mode detector')
        S['tmds'] = 1
        task_run([0x100, 0x200])
    elif a.scenario in ('stop', 'stopbusy'):
        S['tmds'] = a.tmds
        S['busy'] = int(a.scenario == 'stopbusy')   # VIN_INT_STS bit 31 stays set throughout
        mark('hdmi_rx_stop')
        print('hdmi_rx_stop ->', e.call('hdmi_rx_stop', gdev, max_insn=a.budget))
    elif a.scenario == 'frame':
        S['vin_sts'] = 2                        # frame start
        isr(0x40, 'VIN frame start, +5V present')
        S.update(vin_sts=2, present=0)
        isr(0x40, 'VIN frame start, +5V absent')
    elif a.scenario == 'irqlost':
        # The VIN line is VIN_INT_STS[3:0] & VIN_INT_EN. A level-sensitive controller (drm1's) enters
        # fgPSurFQ again as long as it stays up; nothing else runs meanwhile on one CPU.
        def line():
            return S['vin_sts'] & e.mmio.get(0xb8862004, 0) & 0xf
        def state(what):
            mark('LINE %s %s: VIN_INT_STS %x VIN_INT_EN %x' % ('asserted' if line() else 'low', what,
                 S['vin_sts'], e.mmio.get(0xb8862004, 0)))
        S.update(present=0, tmds=a.tmds, vin_sts=2)
        n = 0
        while line() and n < 5:
            n += 1
            isr(0x40, 'VIN line asserted, +5V absent, entry %d' % n)
        state('after %d calls' % n)
        S['gpio_irq'] = 1                       # what lowers it in the vendor: the T21 edge ISR
        isr(8, 'T21 edge')
        state('after the T21 ISR')
    elif a.scenario == 'irqvote2':
        S.update(vin_sts=2, present=1, present_left=10)
        isr(0x40, 'VIN frame start, +5V lost after the first vote')
    elif a.scenario == 'irqnoclk':
        # The source switched TMDS off and keeps +5V (a laptop display turned off). fgPSurFQ votes
        # +5V only: it reads, acknowledges and programs VIN as with a clock.
        S.update(present=1, tmds=a.tmds, vin_sts=2)
        isr(0x40, 'VIN frame start, +5V present, no TMDS clock')
        S['vin_sts'] = 8
        isr(0x40, 'VIN input error, +5V present, no TMDS clock')
mark('end')
print('elapsed %.1fs' % (time.time() - t0))
with open(a.out, 'w') as f:
    mi = 0; ci = 0
    calls = [c for c in e.calls if isinstance(c[0], int)]
    for idx, (sq, rw, addr, size, val, pc, ctx) in enumerate(e.mmio_log):
        while mi < len(marks) and marks[mi][0] <= idx:
            f.write('# ---- %s\n' % marks[mi][1]); mi += 1
        while ci < len(calls) and calls[ci][0] < sq:
            f.write('#  call %s\n' % (calls[ci][1:],)); ci += 1
        f.write('%s%d %08x %08x  %s\n' % (rw, size, addr & 0x1fffffff, val, ' <- '.join(ctx)))
    for c in calls[ci:]:
        f.write('#  call %s\n' % (c[1:],))
    for _, name in marks[mi:]:                  # marks after the last access (end, line states)
        f.write('# ---- %s\n' % name)
print('isrs', {hex(k): e.where(v[0]) for k, v in e.isrs.items()})
print('unknown', e.unknown_calls)
for s in e.printf_log: print('PRINTF', s[1].rstrip()[:200])
