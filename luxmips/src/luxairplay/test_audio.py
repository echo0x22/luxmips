"""Exercise the foreground receiver with a real RAOP client on an isolated WLAN."""
import asyncio
from array import array
from contextlib import contextmanager
import math
from pathlib import Path
import re
import shlex
import signal
import subprocess
import sys
import tempfile
import time
import wave

from pyatv.exceptions import AuthenticationError

from send_audio import send

HERE = Path(__file__).resolve().parent
HOST = '192.0.2.10'
RATE = 44100


def tone(path):
    with wave.open(str(path), 'wb') as stream:
        stream.setparams((2, 2, RATE, 0, 'NONE', ''))
        samples = array('h', (round(1100 * math.sin(2 * math.pi * hz * i / RATE))
                              for i in range(RATE * 3) for hz in (997, 1511)))
        stream.writeframes(samples.tobytes())


def wait_until(condition, seconds, detail):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if condition():
            return
        time.sleep(.05)
    raise AssertionError(detail)


def check_pcm(raw):
    assert raw[:4] == b'RIFF' and raw[8:12] == b'WAVE'
    assert int.from_bytes(raw[24:28], 'little') == RATE
    pcm = array('h')
    pcm.frombytes(raw[44:len(raw) - (len(raw) - 44) % 4])
    start = next(i for i in range(0, len(pcm), 2) if abs(pcm[i]) > 3)

    for channel, hz in enumerate((997, 1511)):
        offset = start + 2000 + channel
        samples = pcm[offset:offset + 2 * RATE:2]
        assert len(samples) == RATE
        re_part = sum(x * math.cos(2 * math.pi * hz * i / RATE) for i, x in enumerate(samples))
        im_part = sum(x * math.sin(2 * math.pi * hz * i / RATE) for i, x in enumerate(samples))
        peak = 2 * math.hypot(re_part, im_part) / RATE
        rms = math.sqrt(sum(x * x for x in samples) / RATE)
        assert peak > 4 and (peak / math.sqrt(2)) / rms > .8, (channel, hz, peak, rms)
        print(f'channel {channel + 1}, {hz} Hz, recovered amplitude {peak:.1f}, RMS {rms:.1f}')
    print(f'{len(pcm) // 2} decoded stereo frames', flush=True)


@contextmanager
def foreground(service, directory, stalled=False):
    sink = directory / 'vf-play'
    player_pid = shlex.quote(str(directory / 'player.pid'))
    output = shlex.quote(str(directory / 'captured.wav'))
    action = 'exec sleep 120' if stalled else f'exec cat >{output}'
    sink.write_text(f'#!/bin/sh\necho $$ >{player_pid}\n{action}\n')
    sink.chmod(0o700)
    argv = [HERE / 'build/luxairplay-host', service, sink, directory, '5000']
    config = directory / 'luxairplay.conf'
    log = directory / 'receiver.log'
    with log.open('w') as handle:
        proc = subprocess.Popen(argv, stdout=handle, stderr=handle)
        try:
            wait_until(lambda: config.exists() and 'stdout =' in config.read_text(), 6, 'receiver config')
            assert config.stat().st_mode & 0o777 == 0o600
            pin = re.search('password="([0-9]{6})"', config.read_text())[1]
            wait_until(lambda: bool(child_pids(proc.pid)), 2, 'receiver daemon')
            yield proc, pin, argv
        except BaseException:
            print(log.read_text(), file=sys.stderr)
            raise
        finally:
            if proc.poll() is None:
                proc.send_signal(signal.SIGTERM)
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                    raise
    assert not config.exists()


def child_pids(pid):
    return [int(s) for s in Path(f'/proc/{pid}/task/{pid}/children').read_text().split()]


def normal(service, directory, wav):
    captured = directory / 'captured.wav'
    pidfile = directory / 'player.pid'
    with foreground(service, directory) as (proc, pin, argv):
        daemon, = child_pids(proc.pid)
        assert not captured.exists()
        duplicate = subprocess.run(argv, timeout=2)
        assert duplicate.returncode != 0 and proc.poll() is None
        try:
            asyncio.run(send(HOST, wav, '111111' if pin != '111111' else '333333', 4))
        except AuthenticationError:
            pass
        else:
            raise AssertionError('incorrect password accepted')
        assert not captured.exists()
        for session in range(2):
            asyncio.run(send(HOST, wav, pin, 4))
            assert proc.poll() is None
            wait_until(lambda: pidfile.exists(), 4, 'no player for confirmed session')
            player = int(pidfile.read_text().strip())
            wait_until(lambda: not Path(f'/proc/{player}').exists(), 8, 'player stayed open at EOF')
            assert daemon in child_pids(proc.pid)
            check_pcm(captured.read_bytes())
            pidfile.unlink()
            print(f'session {session + 1} released playback at EOF', flush=True)
    assert proc.returncode == 0 and not Path(f'/proc/{daemon}').exists()


def interrupted(service, directory, wav, stalled):
    """Stop the foreground app during PCM, or let a sink that never reads trigger its deadline."""
    with foreground(service, directory, stalled) as (proc, pin, _):
        pinfile = directory / 'sender.pin'
        pinfile.write_text(pin)
        pinfile.chmod(0o600)
        with (directory / 'sender.log').open('w') as log:
            sender = subprocess.Popen([sys.executable, HERE / 'send_audio.py', '--host', HOST,
                                       '--pin-file', pinfile, wav], stdout=log, stderr=log)
            try:
                pidfile = directory / 'player.pid'
                wait_until(lambda: pidfile.exists() and bool(pidfile.read_text().strip()), 10, 'PCM never started')
                assert sender.poll() is None
                children = child_pids(proc.pid)
                assert len(children) == 2 and int(pidfile.read_text()) in children
                started = time.monotonic()
                if not stalled:
                    proc.send_signal(signal.SIGTERM)
                result = proc.wait(timeout=6 if stalled else 3)
                elapsed = time.monotonic() - started
                if stalled:
                    assert result != 0 and 'playback pipe stalled' in (directory / 'receiver.log').read_text()
                else:
                    assert result == 0
                assert all(not Path(f'/proc/{child}').exists() for child in children)
                print(f'{"stalled playback" if stalled else "foreground exit during playback"}: '
                      f'children reaped in {elapsed:.2f}s', flush=True)
            finally:
                if sender.poll() is None:
                    sender.terminate()
                    try:
                        sender.wait(timeout=2)
                    except subprocess.TimeoutExpired:
                        sender.kill()
                        sender.wait()


def fixture(service):
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        wav = root / 'source.wav'
        tone(wav)
        for mode in ('normal', 'stop', 'stall'):
            directory = root / mode
            directory.mkdir()
            if mode == 'normal':
                normal(service, directory, wav)
            else:
                interrupted(service, directory, wav, mode == 'stall')


if __name__ == '__main__':
    fixture(Path(sys.argv[1]).resolve())
