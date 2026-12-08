"""Compile the receiver's DDR register accesses and capture guards against a fake SYS aperture."""
import argparse
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


def extract(source):
    helper = source[source.index('static bool vin_ddr_scope('):source.index('static int capture_frame(')]
    board = re.search(r'd->ddr_vf320 = (.*?);', source, re.S).group(1)
    mode = re.search(r'if \((READ_ONCE\(ddr1080\).*?)\) \{\s*ddr_scope = true;', source, re.S).group(1)
    start = source.index('ddr_scope = true;', source.index('static int capture_frame('))
    cleanup = source.index('\nrestore:', start)
    stop = source.index('\nclose_gate:', cleanup)
    # A VIN failure after acquisition must pass through the same restore as Home.
    assert set(re.findall(r'\bgoto (\w+);', source[start:cleanup])) <= {'restore', 'failed_shot'}
    assert not re.search(r'\breturn\b[^;\n]*;', source[start:cleanup])
    assert 'if (ddr_scope && !vin_ddr_scope(d, false)) restored = false;' in source[cleanup:stop]
    assert 'ret = -EIO; goto restore;' in source[start:source.index('d->vin_count = 0;', start)]
    runtime = source[source.index('if (ddr_scope && !READ_ONCE(ddr1080))', start):source.index('/* A late input', start)]
    return (helper + '\nstatic bool supports_board(void) { return ' + board + '; }\n'
            + 'static bool applies(struct hdmirx *d, bool buffered, struct hrx_vin_cfg vc, unsigned int clock_khz) { return '
            + mode + '; }\n'
            + 'static int idle_stop(struct hdmirx *d, bool *leased) { bool ddr_scope = *leased; int frame_result = 0; do {'
            + runtime + '} while (0); *leased = ddr_scope; return frame_result; }\n')


def main():
    here = Path(__file__).resolve().parent
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--source', type=Path, default=here.parent / 'hdmirx_main.c')
    cli.add_argument('--cc', default='cc')
    cli.add_argument('--runner', default='')
    args = cli.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        tmp = Path(temp)
        (tmp / 'receiver-ddr.inc').write_text(extract(args.source.read_text()))
        exe = tmp / 'ddr'
        subprocess.run(shlex.split(args.cc) + ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O2',
                       '-I', str(tmp), str(here / 'ddr.c'), '-o', str(exe)], check=True)
        subprocess.run(shlex.split(args.runner) + [str(exe)], check=True)


if __name__ == '__main__':
    main()
