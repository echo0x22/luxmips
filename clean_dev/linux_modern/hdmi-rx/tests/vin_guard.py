#!/usr/bin/env python3
"""VIN guard trace comparison: drive the emulated vendor driver (run_vendor.py --scenario) and
hdmirx_core (host_trace) through unplug, PHY unlock, mode change and stop, each with a PHY that
reports a clock once its PLL is parked on the reference clock and one that does not, plus a
busy VIN at open and VIN buffer writes with +5V present and gone; then compare.py --guard (which
also compares every VIN open: busy-bit reads, delays, sub-reset pulses, and the one deliberate
PHY clock re-check of ours after the pulse). Then the module's own
code (teardown.py --trace): the VIN interrupt against the vendor's fgPSurFQ (frame start with +5V
present and absent, the line left up as +5V goes, +5V lost after its first vote, +5V present
with no TMDS clock), compare.py --guard isr-*, and the capture stop with VIN busy and the link up
against hdmi_rx_stop, compare.py --guard stopbusy (the documented difference: busy polls and a
VIN reset where the vendor sleeps 60 ms and resets the PHY). Also re-checks the connect path (all
of ours in vendor order). Needs Unicorn and the linked vendor library (emu_hrx.DE); prints SKIP
without them.
  vin_guard.py [--host-trace tests/host_trace] [--out DIR] [--modes 720p60,1080p60]"""
import argparse
import importlib.util
import subprocess
import sys
import tempfile
from pathlib import Path

here = Path(__file__).resolve().parent
sys.path.insert(0, str(here))
import compare  # noqa: E402

# scenario, extra arguments for both sides; the vendor default for tmds is 0 on unplug/unlock
CASES = [('unplug', []), ('unplug', ['refclk=0']), ('unlock', []), ('unlock', ['refclk=0']),
         ('mode', []), ('mode', ['tmds=0']), ('mode', ['tmds=0', 'refclk=0']), ('stop', []),
         ('busy', []), ('frame', [])]
# the module's code: vendor scenario and its arguments, our teardown.py --trace scenario, guard
TRACE_CASES = [('frame', [], 'frame', 'isr-frame'), ('irqlost', [], 'irqlost', 'isr-irqlost'),
               ('irqlost', ['refclk=0'], 'irqlost', 'isr-irqlost'), ('irqvote2', [], 'irqvote2', 'isr-irqvote2'),
               ('irqnoclk', [], 'irqnoclk', 'isr-irqnoclk'), ('stopbusy', [], 'stopbusy', 'stopbusy')]


def vendor_args(extra):
    out = []
    for x in extra:
        k, v = x.split('=')
        out += ['--' + k, v]
    return out


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--host-trace', type=Path, default=here / 'host_trace')
    cli.add_argument('--out', type=Path)
    cli.add_argument('--modes', default='720p60,1080p60')
    a = cli.parse_args()
    try:
        from emu_hrx import DE  # noqa: F401  (imports unicorn and the vendor harness)
    except Exception as ex:  # pylint: disable=broad-except
        print('SKIP vendor VIN guard comparison: %s' % ex)
        return 0
    if not (Path(DE) / 'viddrv.elf').exists() or importlib.util.find_spec('elftools') is None:
        print('SKIP vendor VIN guard comparison: no %s/viddrv.elf' % DE)
        return 0
    tmp = tempfile.TemporaryDirectory()
    out = a.out or Path(tmp.name)
    out.mkdir(parents=True, exist_ok=True)
    bad = 0
    for mode in a.modes.split(','):
        v, o = out / ('vendor-%s.txt' % mode), out / ('ours-%s.txt' % mode)
        subprocess.run([sys.executable, str(here / 'run_vendor.py'), '--out', str(v), '--mode', mode],
                       check=True, stdout=subprocess.DEVNULL, cwd=here)
        with open(o, 'w') as f:
            subprocess.run([str(a.host_trace), mode], check=True, stdout=f)
        ours = compare.load(o)
        common = sum(b.size for b in compare.difflib.SequenceMatcher(
            a=compare.load(v), b=ours, autojunk=False).get_matching_blocks())
        print('%s connect: %d of our %d writes in vendor order' % (mode, common, len(ours)))
        bad += common != len(ours)
        for scn, extra in CASES:
            tag = '-'.join([scn, mode] + extra).replace('=', '')
            v, o = out / ('vendor-%s.txt' % tag), out / ('ours-%s.txt' % tag)
            subprocess.run([sys.executable, str(here / 'run_vendor.py'), '--out', str(v), '--mode', mode,
                            '--scenario', scn] + vendor_args(extra), check=True,
                           stdout=subprocess.DEVNULL, cwd=here)
            with open(o, 'w') as f:
                subprocess.run([str(a.host_trace), mode, scn] + extra, check=True, stdout=f)
            print('== %s %s %s' % (mode, scn, ' '.join(extra)))
            if not compare.guard(scn, str(v), str(o), verbose=False):
                bad += 1
        for scn, extra, ours, check in TRACE_CASES:
            tag = '-'.join(['module', scn, mode] + extra).replace('=', '')
            v, o = out / ('vendor-%s.txt' % tag), out / ('ours-%s.txt' % tag)
            subprocess.run([sys.executable, str(here / 'run_vendor.py'), '--out', str(v), '--mode', mode,
                            '--scenario', scn] + vendor_args(extra), check=True,
                           stdout=subprocess.DEVNULL, cwd=here)
            with open(o, 'w') as f:
                subprocess.run([sys.executable, str(here / 'teardown.py'), '--trace', ours, '--mode', mode],
                               check=True, stdout=f)
            print('== %s module %s %s' % (mode, scn, ' '.join(extra)))
            if not compare.guard(check, str(v), str(o), verbose=False):
                bad += 1
    print('%s VIN guard: vendor order, PLL park before VIN, +5V votes, VIN open as vin_drv_open, '
          'VIN interrupt as fgPSurFQ with no VIN access without a PHY clock and its line never left '
          'up, busy stop differing only as documented' % ('FAIL' if bad else 'PASS'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
