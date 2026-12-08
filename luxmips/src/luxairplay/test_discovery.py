"""Inspect actual IPv4 DNS-SD datagrams from the MIPS receiver across an isolated veth."""
from contextlib import contextmanager
from hashlib import md5
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import sys
import tempfile
import time

from zeroconf import DNSIncoming

HERE = Path(__file__).resolve().parent
GROUP = '224.0.0.251'
PORT = 5353
CLIENT = '198.51.100.1'
HOST = '198.51.100.10'
SERVICE = '_raop._tcp.local.'
PTR, TXT, SRV, A = 12, 16, 33, 1


def run(*args):
    subprocess.run(args, check=True)


@contextmanager
def receiver_network():
    with subprocess.Popen(['unshare', '-n', 'sleep', '300']) as keeper:
        try:
            deadline = time.monotonic() + 3
            while os.stat(f'/proc/{keeper.pid}/ns/net') == os.stat('/proc/self/ns/net'):
                assert time.monotonic() < deadline, 'private receiver namespace'
                time.sleep(.01)
            inside = ['nsenter', '-t', str(keeper.pid), '-n']
            run('ip', 'link', 'add', 'peer0', 'type', 'veth', 'peer', 'name', 'ap0',
                'netns', str(keeper.pid))
            run('ip', 'addr', 'add', CLIENT + '/24', 'dev', 'peer0')
            run('ip', 'link', 'set', 'peer0', 'up')
            run(*inside, 'ip', 'link', 'set', 'lo', 'up')
            run(*inside, 'ip', 'link', 'set', 'ap0', 'name', 'wlan0')
            run(*inside, 'ip', 'link', 'set', 'wlan0', 'address', '02:ab:cd:01:23:45')
            run(*inside, 'ip', 'link', 'set', 'wlan0', 'up')
            run(*inside, 'ip', 'addr', 'add', HOST + '/24', 'dev', 'wlan0')
            # Force INADDR_ANY/default-route responders onto the wrong link.
            run(*inside, 'ip', 'link', 'add', 'decoy0', 'type', 'dummy')
            run(*inside, 'ip', 'link', 'set', 'decoy0', 'multicast', 'on', 'up')
            run(*inside, 'ip', 'addr', 'add', '203.0.113.1/24', 'dev', 'decoy0')
            run(*inside, 'ip', 'route', 'add', '224.0.0.0/4', 'dev', 'decoy0')
            yield inside
        finally:
            keeper.terminate()


def listener(port):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(('', port))
    iface = socket.inet_aton(CLIENT)
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, iface)
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, socket.inet_aton(GROUP) + iface)
    # Linux IP_PKTINFO and IP_RECVTTL (not exported by all Python versions).
    sock.setsockopt(socket.IPPROTO_IP, 8, 1)
    sock.setsockopt(socket.IPPROTO_IP, 12, 1)
    return sock


def query(sock, name, kind, *, qu=False, ident=0):
    labels = b''.join(bytes([len(part)]) + part.encode('ascii') for part in name.rstrip('.').split('.'))
    data = struct.pack('!6H', ident, 0, 1, 0, 0, 0) + labels + b'\0' + struct.pack('!HH', kind, 1 | (qu << 15))
    sock.sendto(data, (GROUP, PORT))


def receive(sock, predicate, detail, timeout=2):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        sock.settimeout(max(.001, until - time.monotonic()))
        try:
            data, meta, _, source = sock.recvmsg(9000, 128)
        except TimeoutError:
            break
        packet = DNSIncoming(data)
        if packet.valid and packet.is_response() and predicate(packet):
            destination = next(socket.inet_ntoa(v[8:12]) for _, k, v in meta if k == 8)
            hops = next(struct.unpack('i', v)[0] for _, k, v in meta if k == socket.IP_TTL)
            return packet, source, destination, hops
    raise TimeoutError('mDNS timed out: ' + detail)


def record(packet, name, kind):
    return next((r for r in packet.answers() if r.key == name.lower() and r.type == kind), None)


def ask(sock, name, kind, *, qu=False, legacy=False):
    ident = 0x4321 if legacy else 0
    # DNS-SD clients retry while individual unique records are still being probed.
    for timeout in (.45, .9, 1.8):
        query(sock, name, kind, qu=qu, ident=ident)
        try:
            return receive(sock, lambda p: record(p, name, kind) and p.id == ident
                           and not record(p, '_services._dns-sd._udp.local.', PTR), name, timeout)
        except TimeoutError:
            pass
    raise TimeoutError(f'no reply for {name} type {kind}')


def resolve(packet, name, kind):
    item = record(packet, name, kind)
    if item is None:  # Additional records may be split across datagrams.
        with listener(0) as client:
            reply = ask(client, name, kind, legacy=True)[0]
            item = record(reply, name, kind)
    return item


@contextmanager
def ready_listener(inside, address, port):
    script = ('import socket, sys, time; s=socket.socket(); '
              's.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1); '
              's.bind((sys.argv[1],int(sys.argv[2]))); s.listen(); '
              'print("READY", flush=True); time.sleep(60)')
    with subprocess.Popen([*inside, sys.executable, '-c', script, address, str(port)],
                          stdout=subprocess.PIPE) as proc:
        try:
            assert proc.stdout.readline() == b'READY\n'
            yield
        finally:
            proc.terminate()


def silence(sock, service):
    query(sock, service, PTR)
    try:
        receive(sock, lambda p: (r := record(p, service, PTR)) and r.ttl > 0,
                service, timeout=.6)
    except TimeoutError:
        return
    raise AssertionError('unexpected live service ' + service)


def properties(txt):
    fields = {}
    while txt:
        size = txt[0]
        key, value = txt[1:1 + size].split(b'=', 1)
        assert key not in fields
        fields[key] = value
        txt = txt[1 + size:]
    return fields


def check_video(inside, binary, browser, audio_instance):
    service = '_airplay._tcp.local.'
    instance = 'LuxMIPS Video.' + service
    silence(browser, service)
    with ready_listener(inside, HOST, 7000):
        with subprocess.Popen([*inside, binary, HOST, '02:ab:cd:01:23:45', '7000']) as publisher:
            try:
                p, source, _, ttl = receive(browser, lambda p: record(p, service, PTR), 'video browse', 5)
                assert source == (HOST, PORT) and ttl == 255 and record(p, service, PTR).alias == instance
                srv = resolve(p, instance, SRV)
                assert srv.port == 7000 and srv.server.lower() == 'lux-video-02abcd012345.local.'
                assert resolve(p, srv.server, A).address == socket.inet_aton(HOST)
                txt = resolve(p, instance, TXT).text
                assert properties(txt) == {
                    b'deviceid': b'02:AB:CD:01:23:45', b'features': b'0x1', b'model': b'LuxMIPS1,1',
                    b'srcvers': b'130.14', b'flags': b'0x80', b'pw': b'true'}
                with listener(0) as client:
                    audio = ask(client, audio_instance, SRV, legacy=True)[0]
                    assert record(audio, audio_instance, SRV).port == 5000
                    video = ask(client, instance, SRV, legacy=True)[0]
                    assert record(video, instance, SRV).port == 7000
            finally:
                publisher.terminate()
                assert publisher.wait(timeout=3) == 0
        receive(browser, lambda p: (r := record(p, service, PTR)) and r.ttl == 0, 'video goodbye')
        silence(browser, service)
        with listener(0) as client:
            assert record(ask(client, SERVICE, PTR, legacy=True)[0], SERVICE, PTR).alias == audio_instance
    print('READY fixture: separate Audio 5000 / Video 7000, exact video TXT, independent goodbye', flush=True)


def exercise(binary):
    with tempfile.TemporaryDirectory() as tmp, receiver_network() as inside, listener(PORT) as browser:
        root = Path(tmp)
        # The actual target launcher stores its PIN under /run. Give it a private /run.
        argv = inside + ['unshare', '-m', '--propagation', 'private', 'sh', '-ec',
                         'mount --bind "$1" /run; exec "$2" --headless', 'sh', root,
                         binary.with_name('luxairplay')]
        run(*inside, 'ip', 'link', 'set', 'wlan0', 'down')
        run(*inside, 'ip', 'link', 'set', 'wlan0', 'name', 'deferred0')
        with subprocess.Popen(argv) as app:
            try:
                silence(browser, SERVICE)
                run(*inside, 'ip', 'link', 'set', 'deferred0', 'name', 'wlan0')
                run(*inside, 'ip', 'link', 'set', 'wlan0', 'up')
                packet, source, dest, ttl = receive(browser, lambda p: record(p, SERVICE, PTR), 'startup after WLAN appears', 6)
                instance = record(packet, SERVICE, PTR).alias
                prefix = md5(b'LuxMIPS Audio' + bytes.fromhex('02abcd0123450000')).hexdigest()[:12].upper()
                assert instance == prefix + '@LuxMIPS Audio.' + SERVICE
                target = resolve(packet, instance, SRV)
                assert target.port == 5000 and resolve(packet, target.server, A).address == socket.inet_aton(HOST)
                assert not any('_airplay._tcp.' in r.key for r in packet.answers())
                conf = root / 'luxairplay.conf'
                pin = re.search(r'password="([0-9]{6})"', conf.read_text())[1].encode()
                state = root / 'luxairplay.state'
                assert all(p.stat().st_mode & 0o777 == 0o600 for p in (conf, state))
                txt = resolve(packet, instance, TXT).text
                assert pin not in txt
                print('Startup: PTR/SRV/TXT/A, TCP 5000, multicast IP TTL', ttl, flush=True)
                assert source == (HOST, PORT) and dest == GROUP
                time.sleep(4)  # let startup announcements and duplicate suppression expire
                answer, _, dest, _ = ask(browser, SERVICE, PTR)
                assert dest == GROUP and resolve(answer, instance, TXT)
                print('QM browse answered', flush=True)
                for name, kind in [(SERVICE.upper(), PTR), (instance.swapcase(), SRV),
                                   (instance, TXT), (target.server.upper(), A)]:
                    _, source, dest, hops = ask(browser, name, kind, qu=True)
                    assert source == (HOST, PORT) and dest in (CLIENT, GROUP) and hops == 255
                assert ttl == 255
                fields = properties(txt)
                assert fields[b'pw'] == b'true' and int(fields[b'sf'], 16) & 0x80
                assert [fields[k] for k in (b'ch', b'ss', b'sr', b'cn')] == [b'2', b'16', b'44100', b'0,1']
                assert b'ft' not in fields and b'features' not in fields
                with listener(0) as legacy:
                    p, _, dest, hops = ask(legacy, SERVICE, PTR, legacy=True)
                    assert dest == CLIENT and hops == 255 and p.num_questions == 1
                    assert p.questions[0].name == SERVICE
                    assert all(r.ttl <= 10 and not r.unique for r in p.answers())
                print('QU and legacy unicast, cache flags, classic password TXT passed', flush=True)
                check_video(inside, binary.with_name('luxairannounce'), browser, instance)
                new_address = '198.51.100.12'
                run(*inside, 'ip', 'addr', 'del', HOST + '/24', 'dev', 'wlan0')
                run(*inside, 'ip', 'addr', 'add', new_address + '/24', 'dev', 'wlan0')
                p, source, _, _ = receive(browser, lambda p: any(
                    r.type == A and r.key == target.server.lower() and r.ttl > 0 and
                    r.address == socket.inet_aton(new_address) for r in p.answers()), 'DHCP update', 6)
                assert source[0] == new_address
                with socket.create_connection((new_address, 5000), timeout=2):
                    pass
                print('Audio SRV hostname followed DHCP; RTSP reachable at new address', flush=True)
            finally:
                app.terminate()
                app.wait(timeout=3)
        receive(browser, lambda p: (r := record(p, SERVICE, PTR)) and r.ttl == 0, 'goodbye')
        assert not conf.exists() and not state.exists()
        print('Foreground exit: TTL-zero goodbye and private files removed', flush=True)
        with ready_listener(inside, '0.0.0.0', 5000):
            assert subprocess.run(argv, timeout=5).returncode != 0
            assert not conf.exists() and not state.exists()
            silence(browser, SERVICE)
        print('Occupied IPv4 TCP 5000: launch failed without advertising', flush=True)
        publisher = binary.with_name('luxairannounce')
        mac = '02:ab:cd:01:23:45'
        assert subprocess.run([*inside, publisher, HOST, mac, '7000']).returncode == 1
        with ready_listener(inside, new_address, 7000):
            with subprocess.Popen([*inside, publisher, new_address, mac, '7000']) as video:
                try:
                    video_service = '_airplay._tcp.local.'
                    receive(browser, lambda p: (r := record(p, video_service, PTR)) and r.ttl > 0,
                            'video at new address', 5)
                    run(*inside, 'ip', 'addr', 'del', new_address + '/24', 'dev', 'wlan0')
                    assert video.wait(timeout=3) == 1
                finally:
                    video.terminate()
        print('Video rejects stale IPv4 on launch and exits when its bound address disappears', flush=True)


if __name__ == '__main__':
    exercise(Path(sys.argv[1]).resolve())
