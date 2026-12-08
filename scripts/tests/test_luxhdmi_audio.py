"""luxhdmi-audio against a fake sysfs card and a fake pactl: which HDMI sink it loads, adopts or
leaves alone, rollback, and the watch loop across viewer, SSH and cable events."""
import importlib.machinery
import importlib.util
from pathlib import Path
import json
import re
import signal
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

script = Path(__file__).resolve().parents[1] / 'luxhdmi-audio'
loader = importlib.machinery.SourceFileLoader('luxhdmi_audio', str(script))
spec = importlib.util.spec_from_loader(loader.name, loader)
audio = importlib.util.module_from_spec(spec)
loader.exec_module(audio)


def eld(name):
    data = bytearray(36)
    data[0], data[2], data[4], data[5] = 16, 8, len(name), 16
    data[16:20] = bytes.fromhex('32 b8 20 03')
    data[20:20+len(name)] = name.encode()
    data[20+len(name):23+len(name)] = bytes([9, 4, 1])
    return ','.join(hex(b) for b in data)


class Desktop(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.port = root / 'card4'
        self.path = root / 'state.json'
        self.port.mkdir()
        (self.port / 'id').write_text('NVidia')
        for dev, index in [(3, 0), (8, 2)]:
            pcm = self.port / f'pcm{dev}p'
            (pcm / 'sub0').mkdir(parents=True)
            (pcm / 'sub0/status').write_text('closed')
            (pcm / 'info').write_text(f'card: 4\ndevice: {dev}\nstream: PLAYBACK\nid: HDMI {index}\n')
        self.jack = {3:'on', 8:'on'}
        self.eld = {3:eld('Other'), 8:eld('LuxMIPS HDMI')}
        self.sw = 'off'
        self.entries = []
        self.streams = []
        self.moves = []
        self.modules = {}
        self.writes = []
        self.default = 'speakers'
        self.enterContext(patch.object(audio, 'ASOUND', root))
        self.enterContext(patch.object(audio, 'run', self.command))

    def command(self, *args):
        if args[0] == 'amixer':
            if 'cset' in args:
                self.assertEqual(args[-2], "iface=MIXER,name='IEC958 Playback Switch',index=2")
                self.sw = args[-1]
                self.writes.append(('switch', self.sw))
                return ''
            key = args[-1]
            if 'Jack' in key:
                value = self.jack[int(re.search(r'pcm=(\d+)', key)[1])]
            elif 'ELD' in key:
                value = self.eld[int(key.split('device=')[1])]
            else:
                self.assertEqual(key, "iface=MIXER,name='IEC958 Playback Switch',index=2")
                value = self.sw
            return '  : values=' + value
        cmd = args[1:]
        if cmd[:2] == ('-f', 'json'):
            return json.dumps(self.streams if cmd[-1] == 'sink-inputs' else self.entries)
        if cmd[0] == 'move-sink-input':
            stream = next(s for s in self.streams if str(s['index']) == cmd[1])
            target = next(s for s in self.entries if s['name'] == cmd[2])
            stream['sink'] = target['index']
            self.moves.append((stream['index'], cmd[2]))
            return ''
        if cmd == ('list','short','modules'):
            return '\n'.join(f'{mid}\tmodule-alsa-sink\t{params}\t' for mid, params in self.modules.items())
        if cmd == ('get-default-sink',):
            return self.default
        if cmd[0] == 'set-default-sink':
            self.default = cmd[1]
            return ''
        if cmd[0] == 'load-module':
            self.assertIn('device=hw:NVidia,8', cmd)
            self.modules['42'] = ' '.join(cmd[2:])
            token = re.search(r'luxmips.owner=([a-f0-9]+)', cmd[-1])[1]
            self.entries.append({'name': audio.SINK, 'index': 20, 'properties': {
                'api.alsa.path':'hw:NVidia,8', 'luxmips.owner':token, 'object.serial':'232'}})
            self.default = audio.SINK
            self.writes.append(('load','42'))
            return '42'
        if cmd[0] == 'unload-module':
            self.modules.pop(cmd[1]); self.entries = [s for s in self.entries if s['name'] != audio.SINK]
            self.writes.append(('unload', cmd[1]))
            return ''
        raise AssertionError(cmd)

    def call(self, cmd):
        state = json.loads(self.path.read_text()) if self.path.exists() else None
        return audio.action(cmd, state, self.path)

    def test_second_jack_and_default_and_repeated_operations(self):
        self.call('status'); self.assertFalse(self.writes)
        self.call('start'); self.call('start'); self.call('status')
        self.assertEqual(self.default, 'speakers')
        self.assertEqual(self.writes, [('load','42'), ('switch','on')])
        self.jack[8] = 'off'
        self.call('stop'); self.call('stop')
        self.assertEqual(self.writes[-2:], [('unload','42'), ('switch','off')])
        self.assertFalse(self.path.exists())

    def test_foreign_owner_and_busy_pcm(self):
        self.entries = [{'name':'external', 'properties':{'alsa.card':'4','alsa.device':'8'}}]
        self.call('start'); self.call('stop'); self.assertFalse(self.writes)
        self.entries.clear()
        (self.port / 'pcm8p/sub0/status').write_text('state: RUNNING')
        with self.assertRaisesRegex(RuntimeError,'already in use'):
            self.call('start')
        self.assertFalse(self.writes)

    def test_reused_module_id_and_changed_monitor(self):
        self.call('start')
        self.modules['42'] = 'device=hw:NVidia,8 sink_name=luxmips_hdmi'
        self.eld[8] = eld('New screen')
        self.call('stop')
        self.assertIn('42', self.modules)
        self.assertEqual(self.writes, [('load','42'), ('switch','on')])

    def test_reject_wrong_eld_and_no_lpcm(self):
        self.jack[8] = 'off'
        self.assertEqual(self.call('start'), 1)
        self.jack[8] = 'on'
        self.eld[8] = self.eld[8].replace(',0x9,0x4,0x1', ',0x9,0x2,0x1')
        self.assertEqual(self.call('start'), 1)
        self.assertFalse(self.writes)

    def test_display_changed_during_load(self):
        def unplug(*cmd):
            response = self.command(*cmd)
            if cmd[:2] == ('pactl', 'load-module'):
                self.eld[8] = eld('New screen')
            return response
        with patch.object(audio, 'run', unplug):
            with self.assertRaisesRegex(RuntimeError, 'display changed'):
                self.call('start')
        self.assertEqual(self.writes, [('load', '42'), ('unload', '42')])
        self.assertEqual(self.default, 'speakers')
        self.assertFalse(self.path.exists())

    def routing_fixture(self):
        self.entries = [dict(name='speakers', index=5, properties={}), dict(name='usb', index=6, properties={})]
        self.streams = [dict(index=i, sink=dest, client=12, corked=False, properties={'object.serial': str(100 + i)})
                        for i, dest in [(30, 5), (31, 5), (32, 6), (33, 5), (34, 5)]]
        self.streams[3]['corked'] = True

    def test_default_stream_moves_user_reroute_and_id_reuse(self):
        self.routing_fixture()
        self.call('start'); self.call('use'); self.call('use')
        self.assertEqual(self.default, audio.SINK)
        self.assertEqual(self.moves, [(30, audio.SINK), (31, audio.SINK), (34, audio.SINK)])
        self.streams[1]['sink'] = 6
        self.streams[4]['properties']['object.serial'] = '700'
        self.call('stop')
        self.assertEqual(self.default, 'speakers')
        self.assertEqual(self.moves[3:], [(30, 'speakers')])

    def test_use_existing_sink_without_unloading_it(self):
        self.routing_fixture()
        self.entries.append({'name':'native','index':20,'properties':{'alsa.card':'4','alsa.device':'8',
                                                                     'object.serial':'553'}})
        self.call('use')
        self.assertEqual(self.default, 'native')
        self.default = 'usb'
        self.streams = []
        self.call('stop')
        self.assertEqual(self.default, 'usb')
        self.assertEqual(self.writes, [('switch','on'), ('switch','off')])
        self.assertTrue(any(s['name'] == 'native' for s in self.entries))

    def test_rollback_if_an_application_cannot_move(self):
        self.routing_fixture()
        def fail(*args):
            if args == ('pactl', 'move-sink-input', '31', audio.SINK):
                raise RuntimeError('application refused')
            return self.command(*args)
        with patch.object(audio, 'run', fail):
            with self.assertRaisesRegex(RuntimeError, 'application refused'):
                self.call('use')
        self.assertEqual(self.default, 'speakers')
        self.assertEqual(self.streams[0]['sink'], 5)
        self.assertFalse(self.modules)
        self.assertFalse(self.path.exists())

    def test_watch_viewer_close_manual_override_and_reopen(self):
        self.routing_fixture()
        latched = audio.watch_transition(self.path, False, False)
        self.assertFalse(self.path.exists())
        latched = audio.watch_transition(self.path, True, latched)
        self.assertEqual(self.default, audio.SINK)
        self.call('stop')
        latched = audio.watch_transition(self.path, True, latched)
        self.assertEqual(self.default, 'speakers')
        latched = audio.watch_transition(self.path, False, latched)
        latched = audio.watch_transition(self.path, True, latched)
        self.assertEqual(self.default, audio.SINK)
        audio.watch_transition(self.path, False, latched)
        self.assertEqual(self.default, 'speakers')
        self.assertFalse(self.modules)
        self.call('start')
        audio.watch_transition(self.path, True, False)
        audio.watch_transition(self.path, False, True)
        self.assertTrue(self.modules)
        self.assertEqual(self.default, 'speakers')

    def test_watch_long_ssh_outage_then_cable_unplug(self):
        self.routing_fixture()
        handlers = {}
        samples = []
        def probe(board, ssh_bin):
            samples.append(self.default)
            if len(samples) == 1:
                return True
            if len(samples) == 52:
                self.jack[8] = 'off'
            raise RuntimeError('offline')
        def tick(_):
            if self.jack[8] == 'off' and self.default == 'speakers':
                handlers[signal.SIGTERM]()
        with patch.object(audio, 'capture_active', probe), patch.object(audio.time, 'sleep', tick), \
             patch.object(audio.signal, 'signal', lambda sig, fn: handlers.update({sig:fn})):
            audio.watch(self.path, 'board', 'ssh', False)
        self.assertEqual(samples, ['speakers'] + [audio.SINK] * 51)
        self.assertEqual(self.default, 'speakers')
        self.assertFalse(self.modules)

    def test_adopt_manual_use_preserves_speaker_and_stream_receipts(self):
        self.routing_fixture()
        self.call('use')
        original = json.loads(self.path.read_text())['route']
        audio.adopt_route(self.path)
        state = json.loads(self.path.read_text())
        self.assertTrue(state['watch'])
        self.assertEqual(state['route'], original)
        audio.watch_transition(self.path, None, False)
        self.assertEqual(self.default, audio.SINK)
        self.streams[1]['sink'] = 6
        audio.watch_transition(self.path, False, False)
        self.assertEqual(self.default, 'speakers')
        self.assertEqual([s['sink'] for s in self.streams], [5, 6, 6, 5, 5])
        self.call('start')
        audio.adopt_route(self.path)
        self.assertFalse(json.loads(self.path.read_text()).get('watch'))

    def test_watch_capture_confirmed_off_vs_transient(self):
        for rows, expected in [(b'state=locked\nvin=1', True), (b'state=off\nvin=0', False),
                               (b'state=relocking\nvin=0', None), (b'vin=0', None)]:
            vf320sh = SimpleNamespace(ssh_checked_command=lambda *a, **kw: SimpleNamespace(stdout=rows))
            with patch.dict(sys.modules, vf320sh=vf320sh):
                self.assertIs(audio.capture_active('board', 'ssh'), expected)


if __name__ == '__main__':
    unittest.main()
