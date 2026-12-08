"""Exercise LuxMenu's first-frame handoff and BusyBox boot hooks without a display."""
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import time

HERE = Path(__file__).resolve().parents[1]
PROFILE = HERE.parents[1] / 'distro/profile/etc'
BASE = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <sched.h>
#include <sys/resource.h>
static int first=1,opt_intro=1,visible=1,leased=1,ready,plays,gate;
static uint32_t now=1000;
static uint32_t now_ms(void) { return now; }
static int ui_in_intro(void) { return visible; }
static int intro_chime(void) { if(ready) plays++; return ready; }
static void boot_stamp(const char *s) { (void)s; }
static void front_write(const char *s, void *p,int n) { (void)s;(void)p;(void)n; }
static void media_scan(void) { assert(!leased && gate); }
static int fake_open(const char *s,int flags,int mode) { (void)s;(void)flags;(void)mode; gate++;return 1; }
#define open fake_open
#define close(fd) ((void)(fd))
#define sched_setscheduler(pid,type,p) ((void)(p), (void)(leased=0))
#define setpriority(which,pid,value) ((void)0)
"""
CASES = r"""
int main(int argc,char **argv)
{
	assert(argc==2);
	if(!strcmp(argv[1],"skip-first")) {
		visible=0; ready=1; step();
		assert(!plays && !leased && first==0 && gate==1);
	} else if(!strcmp(argv[1],"skip-middle")) {
		step(); visible=0; ready=1; now+=100; step();
		assert(!plays && !leased && gate==1);
	} else if(!strcmp(argv[1],"late-audio")) {
		step(); now+=900; ready=1; step(); assert(!plays);
		visible=0; step(); assert(!leased && gate==1);
	} else {
		step(); now+=300; ready=1; step(); step(); assert(plays==1 && !gate);
		visible=0; step(); assert(!leased && gate==1);
		step(); step(); assert(!leased && gate==1);
	}
	return 0;
}
"""


def menu_cases(tmp, compiler, runner):
    source = (HERE / 'main.c').read_text()
    stats = source[source.index('static struct __attribute__((unused)) {'):source.index('static void boot_stamp(')]
    def function(name):  # one whole function of main.c, by its definition line
        start = source.index(name)
        return source[start:source.index('\n}\n', start) + 3]
    frame = function('static void intro_after_frame(void)') + function('static int boot_progress(int *first)')
    test = tmp / 'frame.c'
    step = 'static void step(void) { if (opt_intro && first) intro_after_frame(); (void)boot_progress(&first); }\n'
    test.write_text(BASE + stats + frame + step + CASES)
    binary = tmp / 'frame'
    subprocess.run(shlex.split(compiler) + ['-O2', '-Wall', '-Werror', str(test), '-o', str(binary)], check=True)
    for case in ('normal', 'skip-first', 'skip-middle', 'late-audio'):
        subprocess.run(shlex.split(runner) + [str(binary), case], check=True)


def shell_cases(tmp, shell):
    cmd = shlex.split(shell)
    root = tmp / 'root'
    for sub in ('run','etc','dev/snd','proc','usr/local/bin','bin'):
        (root / sub).mkdir(parents=True, exist_ok=True)
    def script(name, body):
        path = root / name
        path.write_text('#!/bin/sh\n' + body)
        path.chmod(0o755)
    def translated(source):
        return re.sub(r'/(?:proc|run|etc|dev|usr)/', lambda m: str(root) + m[0], source)
    def run(body, *args):
        stubs = ''.join(f'{name}() {{ "{root}/bin/{name}" "$@"; }}\n' for name in ('pidof','sleep','modprobe') if (root/'bin'/name).exists())
        return subprocess.run(cmd + ['-c', f'PATH={root}/bin:$PATH\n' + stubs + translated(body), 'test', *args],
                              check=True, capture_output=True, text=True)

    (root / 'proc/cmdline').write_text('')
    (root / 'dev/fb0').touch()
    pcm = root / 'dev/snd/pcmC0D0p'
    marker = root / 'run/lux-sound.ready'
    for program in ('luxmenu','luxmenud'):
        script('usr/local/bin/' + program, 'exit 0')
    script('usr/local/bin/luxvol', f'echo "$*" >> "{root}/calls"; test ! -e "{root}/mutefail"')
    script('bin/pidof', 'exit 1')
    script('bin/modprobe', f'echo module >> "{root}/calls"; touch "{pcm}"')
    hook = (PROFILE / 'lux.d/57-luxmenu.sh').read_text()
    for preloaded, fail in ((False,False),(True,False),(True,True)):
        marker.unlink(missing_ok=True)
        (root / 'calls').write_text('')
        if preloaded: pcm.touch()
        else: pcm.unlink(missing_ok=True)
        if fail: (root / 'mutefail').touch()
        run(hook, '--early')
        for _ in range(100):
            if (marker.exists() if not fail else '--apply' in (root / 'calls').read_text()): break
            time.sleep(.005)
        calls = (root / 'calls').read_text().splitlines()
        assert marker.exists() == (not fail), (preloaded,fail,calls)
        assert calls.count('--apply') == 1 and calls.count('module') == (not preloaded), calls
    # A viewer which took the intro marker but exited before Home must
    # release the wait. A hung live process still has a six-second bound.
    rcs = (PROFILE / 'init.d/rcS').read_text()
    wait = rcs[rcs.index('i=0\nwhile [ ! -e /run/luxmenu.intro-done ]'):rcs.index('echo "$(up) intro gate"')]
    wait += '\necho "sleeps=$i"'
    script('bin/pidof', f'test -e "{root}/live"')
    script('bin/sleep', f'if test -e "{root}/interrupt"; then rm -f "{root}/live"; fi')
    (root / 'run/luxmenu.intro').unlink(missing_ok=True)
    assert run(wait).stdout.strip() == 'sleeps=0'
    (root / 'live').touch()
    assert run(wait).stdout.strip() == 'sleeps=30'
    (root / 'interrupt').touch()
    assert run(wait).stdout.strip() == 'sleeps=1'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--runner', default='')
    parser.add_argument('--shell', default='sh')
    parser.add_argument('--display', type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        menu_cases(Path(tmp), args.cc, args.runner)
        shell_cases(Path(tmp), args.shell)
        if args.display:
            root = Path(tmp) / 'display-root'
            subprocess.run(['sh', str(HERE/'sim/mkroot.sh'), str(root)], check=True)
            for case in ('normal', 'skip', 'fallback'):
                env = dict(os.environ, CASE=case, LUXMENU_LOADER_FRAME=str(Path(tmp)/'frame.yuv'))
                command = shlex.split(args.runner) + [str(args.display.resolve()), '--intro', '--root',
                          str(root), '--assets', str(HERE/'luxmenu.dat'), '--out', tmp]
                subprocess.run(command, env=env, check=True)
    print('PASS intro first-frame handoff, skip, chime deadline, sound readiness and bounded init handoff')
