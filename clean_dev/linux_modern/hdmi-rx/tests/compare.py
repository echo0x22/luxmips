#!/usr/bin/env python3
"""Diff the MMIO writes of hdmirx_core (host_trace) against the emulated vendor driver
(run_vendor.py). Skipped on purpose: GPIO interrupt setup, pinmux (vendor stub), the vendor's
debug/status reads. Usage: compare.py vendor.txt ours.txt

compare.py --guard SCENARIO vendor.txt ours.txt compares the VIN guard of one scenario
(run_vendor.py --scenario / host_trace MODE SCENARIO): from the SCENARIO mark on, the writes
to VIN, to the PHY PLL registers 0x2c/0x30 and to SYS 0x80/0x84, the PHY clock polls after a
PLL park (count, last bit 1) and the ten-sample +5V votes (result). Vendor side: the
interrupt that guards VIN (unplug/unlock/mode), hdmi_rx_stop up to its disconnect reset
(stop), or vin_program_next_buffer inside the VIN interrupt (frame). In every scenario the
VIN open is compared too: from the first VIN access to the first VIN write, each VIN_INT_STS
read with its busy bit, each delay and each SYS 0x84 write (vin_drv_open looks at vin_busy
once and skips the sub-reset while it is set, without waiting), plus the sub-reset pulses
(SYS 0x84 bit 2) of the whole run. VIN writes of the vendor's task after a park that found no
clock are listed separately: ours has none. The one deliberate difference in the open: after
the sub-reset pulse ours reads PHY 0x00 once more (the source may have gone during the 10 ms;
without a clock VIN is not configured), so the open's PHY clock reads are listed too and ours
must equal the vendor's plus exactly that read, reporting a clock, after the pulse.

compare.py --guard isr-SCENARIO vendor.txt ours.txt compares the VIN interrupt itself:
run_vendor.py --scenario frame|irqlost|irqvote2|irqnoclk (fgPSurFQ) against teardown.py --trace
(vin_irq of hdmirx_main.c): PHY clock reads, VIN_INT_STS reads and acknowledges, +5V votes,
buffer writes, the latch and the interrupt controller's enable word. Deliberate differences, and
nothing else: ours reads PHY 0x00 first; while it reports a clock ours must equal the vendor's
call, plus the line switched off at the controller where the vendor returns with +5V voted
absent; while it reports none ours touches no VIN register and switches the line off, where the
vendor's call (which does not look at the clock) is printed. The acknowledge value is not
compared (vendor 0x8000000f, ours the bits read).

compare.py --guard stopbusy vendor.txt ours.txt compares a stop with VIN busy and the link up:
run_vendor.py --scenario stopbusy (hdmi_rx_stop) against teardown.py --trace stopbusy (the
module's capture stop) up to the end of the first SYS 0x84 reset pulse. The vin_disable writes
must be equal; the rest must be exactly the documented difference: the vendor sleeps 60 ms and
resets the PHY with plain stores (0x2000, 0), ours checks the link (PHY clock reads) before the
disable, then polls VIN busy at most 100 times 1 ms apart, each after a PHY clock read reporting
a clock, and resets VIN (SYS 0x84 bit 2 for 10 ms) after one more such read."""
import sys, re, difflib

LINE = re.compile(r'(W[124]|R[124]) ([0-9a-f]{8}) ([0-9a-f]{8})')
DELAY = re.compile(r"D (\d+)$|#  call \('(usleep|udelay|msleep)', (\d+)")
LINE_OFF = 'interrupt controller: VIN line off'
CLOCK, NO_CLOCK = 'read PHY clock -> 1', 'read PHY clock -> 0'


def load(path):
    out = []
    for l in open(path):
        m = LINE.match(l)
        if not m:
            continue
        rw, a, v = m.group(1), int(m.group(2), 16), int(m.group(3), 16)
        if rw[0] != 'W':
            continue
        if 0x18800340 <= a < 0x18800360 or 0x18800560 <= a < 0x18800580:
            continue
        out.append('%s %08x %08x' % (rw, a, v))
    return out


def blocks(path):
    """[(mark, [(rw, addr, value)])] from the SCENARIO mark on, split at '# ---- ' marks"""
    out, on = [], False
    for l in open(path):
        if l.startswith('# ---- '):
            name = l[7:].strip()
            on = on or name.startswith('SCENARIO')
            if on:
                out.append((name, []))
            continue
        m = LINE.match(l)
        if on and m:
            out[-1][1].append((m.group(1)[0], int(m.group(2), 16), int(m.group(3), 16)))
    return out


def guarded(addr):
    return 0x18862000 <= addr < 0x18862100 or addr in (0x18814030, 0x1881402c, 0x18800080, 0x18800084)


def events(acc):
    """writes to guarded registers, PHY clock polls after a park, +5V votes of ten reads"""
    out, i, parked = [], 0, False
    while i < len(acc):
        rw, a, v = acc[i]
        if rw == 'R' and a == 0x18800350:
            j = i
            while j < len(acc) and acc[j][:2] == ('R', 0x18800350):
                j += 1
            if j - i == 10:
                high = sum(acc[k][2] >> 21 & 1 for k in range(i, j))
                out.append('vote +5V -> %d' % (high > 10 - high))
            i = j
            continue
        if rw == 'R' and a == 0x18814000 and parked:
            j = i
            while j < len(acc) and acc[j][:2] == ('R', 0x18814000):
                j += 1
            out.append('poll PHY 0x00 x%d -> clock %d' % (j - i, acc[j - 1][2] >> 1 & 1))
            parked = False
            i = j
            continue
        if rw == 'W' and guarded(a):
            # frame addresses differ by design (vendor mmz pool, our buf_phys)
            out.append('W %08x %s' % (a, 'address' if 0x18862050 <= a < 0x18862060 else '%08x' % v))
            parked = parked or (a == 0x1881402c and v == 0x01001e00)
        i += 1
    return out


def sub_resets(path, connect_only=False):
    """VIN sub-reset pulses (a SYS 0x84 write with bit 2 set) in a trace, or only before its
    SCENARIO mark (the vendor's task reconnects after unlock/mode and opens VIN again)"""
    n = 0
    for l in open(path):
        if connect_only and l.startswith('# ---- SCENARIO'):
            break
        n += l.startswith('W4 18800084') and bool(int(l.split()[2], 16) & 4)
    return n


def vin_open(path):
    """the VIN open of a trace, from the first VIN access to the first VIN write: VIN_INT_STS
    reads with their busy bit, delays, SYS 0x84 writes, PHY clock reads"""
    out, on = [], False
    for l in open(path):
        m = LINE.match(l)
        if m:
            rw, a, v = m.group(1)[0], int(m.group(2), 16), int(m.group(3), 16)
            if 0x18862000 <= a < 0x18862100:
                if rw == 'W':
                    return out
                on = True
                if a == 0x18862008:
                    out.append('read VIN_INT_STS busy %d' % (v >> 31))
            elif on and rw == 'W' and a == 0x18800084:
                out.append('W SYS 0x84 %08x' % v)
            elif on and rw == 'R' and a == 0x18814000:
                out.append(CLOCK if v >> 1 & 1 else NO_CLOCK)
            continue
        d = DELAY.match(l)
        if on and d:
            us = int(d.group(1)) if d.group(1) else int(d.group(3)) * (1000 if d.group(2) == 'msleep' else 1)
            out.append('delay %d us' % us)
    return out


def recheck(ev):
    """ours without the one PHY clock read (reporting a clock) it makes right after a sub-reset
    pulse; None when a pulse is not followed by exactly that read, or a clock read is elsewhere"""
    i = next((k for k in range(2, len(ev)) if ev[k].startswith('W SYS 0x84') and
              not int(ev[k][-8:], 16) & 4 and ev[k - 2].startswith('W SYS 0x84') and
              int(ev[k - 2][-8:], 16) & 4), None)
    clocks = sum(x in (CLOCK, NO_CLOCK) for x in ev)
    if i is None:
        return None if clocks else ev
    return ev[:i + 1] + ev[i + 2:] if ev[i + 1:i + 2] == [CLOCK] and clocks == 1 else None


def open_guard(scenario, vendor_path, ours_path, verbose):
    v, o = vin_open(vendor_path), vin_open(ours_path)
    rv, ro = sub_resets(vendor_path, scenario != 'busy'), sub_resets(ours_path, scenario != 'busy')
    same = recheck(o) == v and rv == ro
    print('%-18s vendor %d events, ours %d%s; sub-reset pulses vendor %d, ours %d: %s' % (
        'VIN open', len(v), len(o), ' (with the clock re-check after the pulse)' if len(o) == len(v) + 1
        else '', rv, ro, 'MATCH' if same else 'DIFFER'))
    if verbose or not same:
        for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(a=v, b=o, autojunk=False).get_opcodes():
            for x in v[i1:i2] if tag == 'equal' else []:
                print('     = ' + x)
            if tag != 'equal':
                for x in v[i1:i2]:
                    print('     - vendor ' + x)
                for x in o[j1:j2]:
                    print('     + ours   ' + x)
    return same and (scenario != 'busy' or rv == 0)


def isr_events(acc):
    """one interrupt call: PHY clock reads, VIN_INT_STS reads and acknowledges, +5V votes, VIN
    writes (buffer addresses, latch), the interrupt controller's enable word for hwirq 32..63"""
    out, i = [], 0
    while i < len(acc):
        rw, a, v = acc[i]
        if rw == 'R' and a == 0x18800350:
            j = i
            while j < len(acc) and acc[j][:2] == ('R', 0x18800350):
                j += 1
            high = sum(acc[k][2] >> 21 & 1 for k in range(i, j))
            out.append('vote +5V x%d -> %d' % (j - i, high > (j - i) - high))
            i = j
            continue
        if rw == 'R' and a == 0x18814000:
            out.append(CLOCK if v >> 1 & 1 else NO_CLOCK)
        elif a == 0x18862008:
            out.append('read VIN_INT_STS' if rw == 'R' else 'acknowledge VIN_INT_STS')
        elif rw == 'W' and 0x18862050 <= a < 0x18862060:
            out.append('W %08x address' % a)
        elif rw == 'W' and 0x18862000 <= a < 0x18862100:
            out.append('W %08x %08x' % (a, v))
        elif rw == 'W' and a == 0x1880003c:
            out.append(LINE_OFF if not v >> 24 & 1 else 'interrupt controller: VIN line on')
        i += 1
    return out


def isr_guard(scenario, vendor_path, ours_path, verbose):
    vb = [b for b in blocks(vendor_path) if b[0].startswith('ISR VIN')]
    ob = [b for b in blocks(ours_path) if b[0].startswith('ISR VIN')]
    lines = [n for path in (vendor_path, ours_path) for n, _ in blocks(path) if n.startswith('LINE')]
    ok = bool(vb) and bool(ob)
    for k, (oname, oacc) in enumerate(ob):
        vname, vacc = vb[min(k, len(vb) - 1)]
        v, o = isr_events(vacc), isr_events(oacc)
        vin_acc = lambda acc: sum(1 for _, a, _ in acc if 0x18862000 <= a < 0x18862100)
        if o[:1] == [NO_CLOCK]:
            # no pixel clock: ours touches no VIN register and switches its line off
            want = [NO_CLOCK, LINE_OFF]
        else:
            # with a clock the vendor's call; where it returns with +5V voted absent, ours
            # switches the line off as well
            want = [CLOCK] + v + ([LINE_OFF] if v and v[-1].endswith('-> 0') else [])
        same = o == want
        ok &= same
        print('%-18s vendor %2d events, ours %2d: %s  (%s)' % (
            'VIN interrupt', len(v), len(o), 'MATCH' if same else 'DIFFER', oname[8:]))
        if o[:1] == [NO_CLOCK]:
            ok &= vin_acc(oacc) == 0
            print('   no PHY clock: VIN register accesses vendor %d, ours %d (vendor: %s)' % (
                vin_acc(vacc), vin_acc(oacc), ', '.join(x for x in v if not x.startswith('vote'))))
        for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(a=want, b=o, autojunk=False).get_opcodes():
            for x in want[i1:i2] if tag == 'equal' and (verbose or not same) else []:
                print('     = ' + x)
            if tag != 'equal':
                for x in want[i1:i2]:
                    print('     - vendor ' + x)
                for x in o[j1:j2]:
                    print('     + ours   ' + x)
    if scenario == 'irqlost':
        # the vendor's line stays up while +5V is gone (each call returns with it pending); ours
        # needs exactly one call
        ok &= len(ob) == 1 and len(vb) > 1
        print('   vendor: %d calls; ours: %d call' % (len(vb), len(ob)))
    if scenario == 'irqnoclk':
        # the vendor's handler reads and acknowledges VIN (and programs a buffer on frame start)
        # without a pixel clock; ours never does
        ok &= len(ob) == len(vb) and all(isr_events(acc)[:1] == [NO_CLOCK] for _, acc in ob)
        ok &= all(any('VIN' in x for x in isr_events(acc)) for _, acc in vb)
    for n in lines:
        print('   ' + n)
    return ok


def stop_events(path, start):
    """a stop from the mark `start` on, up to the end of the first SYS 0x84 reset pulse (two
    writes): VIN writes, VIN busy reads, PHY clock reads, delays, SYS 0x84 writes"""
    out, on, pulse = [], False, 0
    for l in open(path):
        if l.startswith('# ---- '):
            on = on or l[7:].strip().startswith(start)
            continue
        if not on:
            continue
        d = DELAY.match(l)
        if d:
            out.append('delay %d us' % (int(d.group(1)) if d.group(1) else
                                        int(d.group(3)) * (1000 if d.group(2) == 'msleep' else 1)))
            continue
        m = LINE.match(l)
        if not m:
            continue
        rw, a, v = m.group(1)[0], int(m.group(2), 16), int(m.group(3), 16)
        if rw == 'W' and 0x18862000 <= a < 0x18862100:
            out.append('W %08x %08x' % (a, v))
        elif rw == 'R' and a == 0x18862008:
            out.append('read VIN busy %d' % (v >> 31))
        elif rw == 'R' and a == 0x18814000:
            out.append(CLOCK if v >> 1 & 1 else NO_CLOCK)
        elif rw == 'W' and a == 0x18800084:
            out.append('W SYS 0x84 %08x' % v)
            pulse += 1
            if pulse == 2:
                break
    return out


def leading(ev, pred):
    """(the leading run of events for which pred holds, the rest)"""
    n = next((i for i, x in enumerate(ev) if not pred(x)), len(ev))
    return ev[:n], ev[n:]


def stopbusy_guard(vendor_path, ours_path, verbose):
    v, o = stop_events(vendor_path, 'hdmi_rx_stop'), stop_events(ours_path, 'SCENARIO')
    is_vin = lambda x: x.startswith('W 1886')
    link, rest = leading(o, lambda x: x == CLOCK)
    odis, otail = leading(rest, is_vin)
    vdis, vtail = leading(v, is_vin)
    same = vdis == odis and len(vdis) == 7
    print('%-18s vendor %2d VIN writes, ours %2d: %s (vin_disable)' % (
        'VIN stop, busy', len(vdis), len(odis), 'MATCH' if same else 'DIFFER'))
    vend = vtail == ['delay 60000 us', 'W SYS 0x84 00002000', 'delay 10000 us', 'W SYS 0x84 00000000']
    polls = 0
    while otail[3 * polls:3 * polls + 3] == [CLOCK, 'read VIN busy 1', 'delay 1000 us']:
        polls += 1
    pulse = otail[3 * polls:]
    ours = (link and all(x == CLOCK for x in link) and polls == 100 and len(pulse) == 4 and
            pulse[0] == CLOCK and pulse[1].startswith('W SYS 0x84') and int(pulse[1][-8:], 16) & 4 and
            pulse[2] == 'delay 10000 us' and pulse[3].startswith('W SYS 0x84') and not int(pulse[3][-8:], 16) & 4)
    print('   vendor after it: %s: %s' % (', '.join(vtail), 'as documented' if vend else 'UNEXPECTED'))
    print('   ours: link checked first (%d PHY clock reads), %d busy polls 1 ms apart each after a PHY '
          'clock read, then %s: %s' % (len(link), polls, ', '.join(pulse), 'the documented difference'
                                       if ours else 'UNEXPECTED'))
    if verbose or not (same and vend and ours):
        for x in v:
            print('     vendor ' + x)
        for x in o:
            print('     ours   ' + x)
    return bool(same and vend and ours)


def guard(scenario, vendor_path, ours_path, verbose=True):
    if scenario.startswith('isr-'):
        return isr_guard(scenario[4:], vendor_path, ours_path, verbose)
    if scenario == 'stopbusy':
        return stopbusy_guard(vendor_path, ours_path, verbose)
    opened = open_guard(scenario, vendor_path, ours_path, verbose)
    if scenario == 'busy':
        return opened
    vb, ob = blocks(vendor_path), blocks(ours_path)
    if scenario == 'frame':
        pairs = []
        for want, (vname, vacc) in zip(('present', 'absent'), [b for b in vb if b[0].startswith('ISR')]):
            v = events(vacc)
            o = events(next(acc for name, acc in ob if name.endswith(want)))
            # ours is vin_program_next_buffer: the tail of vin_isr after its own ack and votes
            pairs.append(('vin_isr +5V ' + want, v[len(v) - len(o):] if len(o) <= len(v) else v, o, v))
    else:
        if scenario == 'stop':
            vacc = next(acc for name, acc in vb if name == 'hdmi_rx_stop')
            cut = next((k for k, x in enumerate(vacc) if x[0] == 'W' and x[1] == 0x18800084), len(vacc))
            vacc = vacc[:cut]
        else:
            vacc = next(acc for name, acc in vb if name.startswith('ISR'))
        oacc = [x for name, acc in ob for x in acc]
        pairs = [('VIN guard', events(vacc), events(oacc), None)]
    ok = True
    for label, v, o, full in pairs:
        same = v == o
        ok &= same
        print('%-18s vendor %2d events, ours %2d: %s' % (label, len(full or v), len(o), 'MATCH' if same else 'DIFFER'))
        if full and full != v:
            print('   vendor-only prefix (vin_isr ack/votes): %s' % ', '.join(full[:len(full) - len(v)]))
        for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(a=v, b=o, autojunk=False).get_opcodes():
            for x in v[i1:i2] if tag == 'equal' and (verbose or not same) else []:
                print('     = ' + x)
            if tag != 'equal':
                for x in v[i1:i2]:
                    print('     - vendor ' + x)
                for x in o[j1:j2]:
                    print('     + ours   ' + x)
    # the vendor task's own stop (video_clk_pre_chg), up to its PHY reset / reconnect
    ti = next((k for k, b in enumerate(vb) if b[0].startswith('TASK')), len(vb))
    tacc = [x for name, acc in vb[ti:] for x in acc]
    cut = next((k for k, x in enumerate(tacc) if x[0] == 'W' and x[1] == 0x18800084), len(tacc))
    later = [x for x in events(tacc[:cut]) if x.startswith('W 18862')]
    if later:
        polls = [x for name, acc in vb if name.startswith('ISR') for x in events(acc) if x.startswith('poll')]
        noclk = any(x.endswith('clock 0') for x in polls)
        print('   vendor task afterwards: %d VIN writes%s' % (
            len(later), ' after a park that found NO clock (ours: none)' if noclk else ' (PLL still parked)'))
    return ok and opened


if __name__ == '__main__':
    if sys.argv[1] == '--guard':
        sys.exit(0 if guard(sys.argv[2], sys.argv[3], sys.argv[4]) else 1)
    v, o = load(sys.argv[1]), load(sys.argv[2])
    sm = difflib.SequenceMatcher(a=v, b=o, autojunk=False)
    same = sum(b.size for b in sm.get_matching_blocks())
    print('vendor writes %d, ours %d, matching in order %d' % (len(v), len(o), same))
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == 'equal':
            continue
        print('%s vendor[%d:%d] ours[%d:%d]' % (tag, i1, i2, j1, j2))
        for x in v[i1:min(i2, i1 + 8)]:
            print('   - ' + x)
        for x in o[j1:min(j2, j1 + 8)]:
            print('   + ' + x)
