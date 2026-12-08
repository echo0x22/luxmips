"""Check mDNS replies after wlan0 replacement and address renewal in an isolated Linux netns."""
import argparse
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import sys
import time


def run(*args):
    subprocess.run(args, check=True)


def add_wlan(ip):
    run("ip", "link", "add", "wlan0", "type", "dummy")
    run("ip", "link", "set", "wlan0", "multicast", "on", "up")
    run("ip", "addr", "add", ip + "/24", "dev", "wlan0")
    return socket.if_nametoindex("wlan0")


def query(ip, timeout=9):
    # Query from an ephemeral source port, without joining the multicast
    # group on this socket. Only the responder may put wlan0 in the group.
    ident = os.urandom(2)
    req = ident + bytes.fromhex("00000001000000000000") + b"\x07luxmips\x05local\0\0\1\0\1"
    deadline = time.monotonic() + timeout
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind((ip, 0))
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(ip))
        sock.settimeout(.25)
        while time.monotonic() < deadline:
            sock.sendto(req, ("224.0.0.251", 5353))
            try:
                data, source = sock.recvfrom(2048)
            except TimeoutError:
                continue
            if (source == (ip, 5353) and data[:2] == ident and data[2] & 0x80 and
                    struct.unpack_from("!H", data, 6)[0] == 1 and data[-4:] == socket.inet_aton(ip)):
                print(f"Received {ip} for luxmips.local on ifindex {socket.if_nametoindex('wlan0')}", flush=True)
                return
    raise AssertionError(f"Missing A response for {ip} on ifindex {socket.if_nametoindex('wlan0')}")


def exercise(binary, emulator, parent_net):
    if os.readlink("/proc/self/ns/net") == parent_net or socket.if_nameindex() != [(1, "lo")]:
        raise RuntimeError("The test requires a fresh network namespace")
    run("mount", "-t", "tmpfs", "tmpfs", "/run")
    run("ip", "link", "set", "lo", "up")
    first, renewed = "192.0.2.7", "192.0.2.8"
    index = add_wlan(first)
    command = ([emulator] if emulator else []) + [binary, "luxmips"]
    daemon = subprocess.Popen(command)
    try:
        query(first)
        # Complete the replacement between responder polls, keeping its PID
        # and DHCP address. The original IP-only tracker misses this change.
        daemon.send_signal(signal.SIGSTOP)
        try:
            _, status = os.waitpid(daemon.pid, os.WUNTRACED)
            assert os.WIFSTOPPED(status)
            run("ip", "link", "del", "wlan0")
            new_index = add_wlan(first)
            assert new_index != index
        finally:
            daemon.send_signal(signal.SIGCONT)
        query(first)
        run("ip", "addr", "del", first + "/24", "dev", "wlan0")
        run("ip", "addr", "add", renewed + "/24", "dev", "wlan0")
        assert socket.if_nametoindex("wlan0") == new_index
        query(renewed)
        assert daemon.poll() is None
    finally:
        daemon.terminate()
        daemon.wait(timeout=3)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--emulator")
    parser.add_argument("--parent-net", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.parent_net:
        exercise(str(args.binary), args.emulator, args.parent_net)
    else:
        command = ["unshare", "-Urnm", "--", sys.executable, __file__, str(args.binary.resolve()),
                   "--parent-net", os.readlink("/proc/self/ns/net")]
        if args.emulator:
            command += ["--emulator", args.emulator]
        run(*command)
