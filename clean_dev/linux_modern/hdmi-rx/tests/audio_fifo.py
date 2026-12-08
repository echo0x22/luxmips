"""Exercise the real receiver request and service functions against a simulated FIFO."""
import argparse
from pathlib import Path
import shlex
import subprocess
import tempfile

here = Path(__file__).resolve().parent
cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument('--cc', default='cc')
cli.add_argument('--runner', default='')
args = cli.parse_args()
source = (here.parent / 'hdmirx_main.c').read_text()
service = source[source.index('static void service_audio_fifo('):source.index('static void sample_audio(')]
request = source[source.index('static int request_audio_fifo('):source.index('static long session_ioctl(')]
ioctls = source[source.index('case HRX_AUDIO_RESYNC:'):source.index('case HRX_PRESENT_ENABLE:')]
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    (root / 'service.inc').write_text(service)
    (root / 'request.inc').write_text(request)
    (root / 'ioctls.inc').write_text(ioctls)
    exe = root / 'fifo'
    subprocess.run(shlex.split(args.cc) + ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O2',
                   '-I', tmp, str(here / 'audio_fifo.c'), '-o', str(exe)], check=True)
    subprocess.run(shlex.split(args.runner) + [str(exe)], check=True)
