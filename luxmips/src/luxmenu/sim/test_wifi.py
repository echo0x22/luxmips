#!/usr/bin/env python3
"""Drive the real menu and its supplicant worker via the simulator and a private Unix socket."""
import argparse
from pathlib import Path
import socket
import subprocess
import tempfile
import threading

MENU = Path(__file__).resolve().parents[1]


class Supplicant:
    def __init__(self, root, outcome):
        path = root / 'run/wpa_supplicant/wlan0'
        path.parent.mkdir(parents=True)
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.sock.bind(str(path))
        self.sock.settimeout(.1)
        self.clients = set()
        self.commands = []
        self.outcome = outcome
        self.profiles = {7: ['Old', 'WPA-PSK', True], 9: ['Saved', 'NONE', True],
                         11: ['Disabled', 'WPA-PSK', False]}
        self.selected = 7
        self.connected = True
        self.stopped = False
        self.thread = threading.Thread(target=self.run)
        self.thread.start()

    def reply(self, message, address):
        try:
            self.sock.sendto(message.encode(), address)
        except (FileNotFoundError, ConnectionRefusedError):
            pass

    def event(self, message):
        for address in self.clients:
            self.reply('<3>' + message + '\n', address)

    def run(self):
        while not self.stopped:
            try:
                data, address = self.sock.recvfrom(4096)
            except socket.timeout:
                continue
            cmd = data.decode()
            self.commands.append(cmd)
            parts = cmd.split()
            reply = 'OK\n'
            if cmd == 'ATTACH':
                self.clients.add(address)
            elif cmd == 'DETACH':
                self.clients.discard(address)
                continue
            elif cmd == 'STATUS':
                if self.connected and self.selected in self.profiles:
                    reply = f'wpa_state=COMPLETED\nid={self.selected}\n'
                else:
                    reply = 'wpa_state=DISCONNECTED\n'
            elif cmd == 'DISCONNECT':
                self.connected = False
            elif cmd == 'LIST_NETWORKS':
                reply = 'network id / ssid / bssid / flags\n'
                for i, (ssid, _, enabled) in self.profiles.items():
                    flags = '[CURRENT]' if self.connected and self.selected == i else '' if enabled else '[DISABLED]'
                    reply += f'{i}\t{ssid}\tany\t{flags}\n'
            elif parts[0] == 'GET_NETWORK':
                reply = self.profiles[int(parts[1])][1]
            elif cmd == 'SCAN':
                self.event('CTRL-EVENT-SCAN-RESULTS')
            elif cmd == 'SCAN_RESULTS':
                reply = 'bssid / frequency / signal level / flags / ssid\n'
                aps = [
                    ('Studio', -40, '[WPA2-PSK-CCMP]'), ('Studio', -60, '[WPA2-PSK-CCMP]'),
                    ('Open', -44, ''), ('SAE', -49, '[WPA2-SAE-CCMP]'), ('Saved', -56, ''),
                    ('Enterprise', -70, '[WPA2-EAP-CCMP]')]
                if self.outcome in ('disconnect', 'change-pass', 'change-pass-bad'):
                    aps.append(('Old', -52, '[WPA2-PSK-CCMP]'))
                for i, (name, signal, flags) in enumerate(aps):
                    reply += f'00:22:33:44:55:{i:02x}\t2412\t{signal}\t{flags}[ESS]\t{name}\n'
            elif cmd == 'ADD_NETWORK':
                self.profiles[13] = ['', '', False]
                reply = '13\n'
            elif parts[0] == 'SET_NETWORK':
                profile = self.profiles[int(parts[1])]
                if parts[2] == 'ssid':
                    profile[0] = bytes.fromhex(parts[3]).decode()
                elif parts[2] == 'key_mgmt':
                    profile[1] = parts[3]
            elif parts[0] == 'SELECT_NETWORK':
                i = int(parts[1])
                for j in self.profiles:
                    self.profiles[j][2] = i == j
                if self.outcome in ('bad-key', 'change-pass-bad') and i == 13:
                    self.event('CTRL-EVENT-SSID-TEMP-DISABLED id=13 reason=WRONG_KEY')
                else:
                    self.selected = i
                    self.connected = True
                    self.event(f'CTRL-EVENT-CONNECTED - Connection completed [id={i} id_str=]')
            elif parts[0] == 'ENABLE_NETWORK':
                assert parts[2:] == ['no-connect']
                self.profiles[int(parts[1])][2] = True
            elif parts[0] == 'REMOVE_NETWORK':
                rid = int(parts[1])
                del self.profiles[rid]
                if self.selected == rid:
                    self.connected = False
            elif cmd == 'SAVE_CONFIG':
                if self.outcome == 'save-fail':
                    reply = 'FAIL\n'
            else:
                reply = 'UNKNOWN COMMAND\n'
            self.reply(reply, address)

    def close(self):
        self.stopped = True
        self.thread.join()
        self.sock.close()


def scenario(temp, shots, case, runner, suffix):
    root = temp / 'root'
    subprocess.run(['sh', str(MENU / 'sim/mkroot.sh'), str(root)], check=True, capture_output=True)
    server = Supplicant(root, case)
    out = shots.resolve() / case
    out.mkdir(parents=True, exist_ok=True)
    # Frame dumps also give the worker real wall-clock time under the virtual clock.
    # Entering Wi-Fi category starts a background scan automatically; OK/Right opens the list.
    actions = ['wait 1300', 'key down', 'key ok', 'wait 350', 'key up', 'wait 350', 'shot address',
               'key right', 'wait 500', 'shot networks']
    if case == 'details-qr':
        # 5 scanned networks + Rescan + Details & Phone QR (row 6)
        actions += ['key down'] * 6 + ['key ok', 'wait 150', 'shot details-qr', 'key back', 'wait 150', 'shot networks-back']
    else:
        # Sort order: connected -> saved -> signal strength.
        # Normal: 0=Saved, 1=Studio (-40), 2=Open (-44), 3=SAE (-49), 4=Enterprise (-70).
        # With Old (connected): 0=Old, 1=Saved, 2=Studio, ...
        row = {'saved': 0, 'forget': 0, 'disconnect': 0, 'change-pass': 0, 'change-pass-bad': 0,
               'psk': 1, 'bad-key': 1, 'save-fail': 1,
               'open': 2, 'sae': 3, 'unsupported': 4}[case]
        actions += ['key down'] * row + ['key ok', 'wait 100', 'shot chosen']
        if case in ('open', 'saved', 'disconnect'):
            # Action 0: Connect (open/saved) or Disconnect (connected Old)
            actions += ['key ok']
        elif case == 'forget':
            # Saved (Open): Action 0=Connect, Action 1=Forget network
            actions += ['key down', 'key ok']
        elif case in ('change-pass', 'change-pass-bad'):
            # Connected Old (PSK): Action 0=Disconnect, Action 1=Change password
            actions += ['key down', 'key ok', 'wait 100', 'shot password-ui', 'key right']
            for _ in range(8):
                actions += ['key ok', 'key right']
            actions += ['key play']
        elif case != 'unsupported':
            # Reject an empty password without leaving the keyboard. Then type a fixture password.
            actions += ['key play', 'shot validation', 'key right']
            for i in range(8):
                actions += ['key ok']
                if i == 1 and case == 'psk':
                    actions += ['shot last-visible', 'wait 1600', 'shot still-visible',
                                'wait 500', 'shot masked', 'wait 1200', 'shot masked-idle']
                actions += ['key right']
            actions += ['key play']
        actions += ['wait 800', 'shot result', 'wait 600', 'shot settled', 'key back', 'shot address-again']
    script = temp / 'keys.txt'
    script.write_text('\n'.join(actions) + '\n')
    try:
        proc = subprocess.run([*runner, '--root', str(root), '--script', str(script),
                               '--assets', str(MENU / 'luxmenu.dat'), '--out', str(out), '--verify'],
                              cwd=MENU, capture_output=True, text=True, timeout=90)
        assert proc.returncode == 0, proc.stdout + proc.stderr
        if case == 'details-qr':
            assert (out / ('details-qr' + suffix)).is_file() and (out / ('networks-back' + suffix)).is_file()
        else:
            assert (out / ('settled' + suffix)).is_file() and (out / ('address-again' + suffix)).is_file()
        if case == 'psk':
            from PIL import Image, ImageChops
            def field(name):
                with Image.open(out / (name + suffix)) as image:
                    return image.crop((100, 174, 280, 215)).convert('RGB')
            assert not ImageChops.difference(field('last-visible'), field('still-visible')).getbbox()
            assert ImageChops.difference(field('last-visible'), field('masked')).getbbox()
            assert not ImageChops.difference(field('masked'), field('masked-idle')).getbbox()
    finally:
        server.close()
    commands = server.commands
    assert 'SCAN_RESULTS' in commands and 'GET_NETWORK 9 key_mgmt' in commands, (case, commands)
    if case in ('unsupported', 'details-qr'):
        assert 'ADD_NETWORK' not in commands and not any(c.startswith('SELECT_NETWORK') for c in commands)
        return
    if case == 'disconnect':
        assert 'DISCONNECT' in commands and not server.connected, commands
        return
    if case == 'forget':
        assert 'REMOVE_NETWORK 9' in commands and 'SAVE_CONFIG' in commands and 9 not in server.profiles, commands
        return
    if case == 'saved':
        assert 'ADD_NETWORK' not in commands and server.selected == 9 and 'SAVE_CONFIG' in commands, commands
    elif case == 'change-pass':
        assert commands.count('ADD_NETWORK') == 1 and 'SELECT_NETWORK 13' in commands, commands
        assert 'REMOVE_NETWORK 7' in commands and 7 not in server.profiles and 'SAVE_CONFIG' in commands and server.selected == 13, commands
        assert 'SET_NETWORK 13 psk "23456789"' in commands, commands
        assert server.profiles[9][2] and not server.profiles[11][2]
        return
    elif case == 'change-pass-bad':
        assert commands.count('ADD_NETWORK') == 1 and 'SELECT_NETWORK 13' in commands, commands
        assert 'REMOVE_NETWORK 13' in commands and 7 in server.profiles and 'SAVE_CONFIG' not in commands and server.selected == 7, commands
    else:
        assert commands.count('ADD_NETWORK') == 1 and 'SELECT_NETWORK 13' in commands, (case, commands)
        if case == 'bad-key':
            assert 'REMOVE_NETWORK 13' in commands and 'SAVE_CONFIG' not in commands and server.selected == 7
        else:
            assert 'SAVE_CONFIG' in commands and server.selected == 13
        if case == 'sae':
            assert 'SET_NETWORK 13 sae_password "23456789"' in commands and 'SET_NETWORK 13 ieee80211w 2' in commands
        elif case == 'open':
            assert 'SET_NETWORK 13 key_mgmt NONE' in commands and not any(' psk ' in c for c in commands)
        else:
            assert 'SET_NETWORK 13 psk "23456789"' in commands
    assert server.profiles[7][2] and server.profiles[9][2] and not server.profiles[11][2]


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--binary', type=Path)
    parser.add_argument('--qemu', action='store_true', help='run the MIPS simulator')
    parser.add_argument('--shots', type=Path)
    args = parser.parse_args()
    binary = args.binary or MENU / ('luxmenu-sim-mips' if args.qemu else 'luxmenu-sim')
    runner = (['qemu-mipsel-static', '-cpu', '74Kf'] if args.qemu else []) + [binary.resolve()]
    with tempfile.TemporaryDirectory(prefix='luxwifi-') as folder:
        temp = Path(folder)
        cases = ['psk', 'open', 'sae', 'saved', 'bad-key', 'save-fail', 'unsupported',
                 'forget', 'change-pass', 'change-pass-bad', 'disconnect', 'details-qr']
        for case in cases:
            scenario(temp, args.shots or temp / 'shots', case, runner, '.ppm' if args.qemu else '.png')
            print(case, 'passed', flush=True)
