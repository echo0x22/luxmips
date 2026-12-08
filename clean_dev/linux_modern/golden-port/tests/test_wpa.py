#!/usr/bin/env python3
"""Real UNIX-datagram integration; never opens a host/device wireless interface."""
import argparse
import json
import os
import pathlib
import socket
import subprocess
import tempfile
import threading
import time


class Supplicant:
    def __init__(self, directory, mode="normal"):
        self.path = str(pathlib.Path(directory) / "supplicant")
        self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.socket.bind(self.path)
        self.socket.settimeout(0.05)
        self.mode, self.stopping = mode, False
        self.monitors, self.commands, self.timers = set(), [], []
        self.selected, self.status_calls, self.ssid = 7, 0, "Fixture"
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def send(self, data, address):
        try:
            self.socket.sendto(data.encode() if isinstance(data, str) else data, address)
        except OSError:
            pass  # The timeout test deliberately retires a client endpoint.

    def event(self, data):
        for address in tuple(self.monitors):
            self.send(data, address)

    def later(self, seconds, data, address):
        timer = threading.Timer(seconds, self.send, (data, address))
        self.timers.append(timer)
        timer.start()

    def run(self):
        while not self.stopping:
            try:
                raw, address = self.socket.recvfrom(8192)
            except socket.timeout:
                continue
            command = raw.decode()
            self.commands.append(command)
            if command == "ATTACH":
                self.monitors.add(address)
                self.send("OK\n", address)
            elif command == "DETACH":
                self.monitors.discard(address)
            elif command == "STATUS":
                self.status_calls += 1
                if self.mode == "late":
                    delay = 0.12 if self.status_calls == 1 else 0.06
                    identifier = 1 if self.status_calls == 1 else 9
                    self.later(delay, f"wpa_state=COMPLETED\nid={identifier}\n", address)
                elif self.mode == "oversize":
                    self.send(b"x" * 5000, address)
                elif self.mode == "nul":
                    self.send(b"wpa_state=COMPLETED\0\n", address)
                else:
                    state = "ASSOCIATING" if self.mode in ("auth_fail", "connect_timeout") and self.selected == 13 else "COMPLETED"
                    # An event on a command socket must not be mistaken for its response.
                    self.send("<3>CTRL-EVENT-SCAN-RESULTS\n", address)
                    self.send(f"wpa_state={state}\nid={self.selected}\nssid={self.ssid}\nip_address=192.0.2.2\n", address)
            elif command == "SCAN":
                self.send("OK\n", address)
                self.event("IFNAME=wlan0 <3>CTRL-EVENT-SCAN-STARTED\n")
                self.event("<3>CTRL-EVENT-SCAN-FAILED ret=-1\n" if self.mode == "scan_fail" else "<3>CTRL-EVENT-SCAN-RESULTS\n")
            elif command == "SCAN_RESULTS":
                self.send("bssid / frequency / signal level / flags / ssid\n"
                          "00:11:22:33:44:55\t2412\t-42\t[WPA2-PSK-CCMP][ESS]\tLab\\x00One\n"
                          "aa:bb:cc:dd:ee:ff\t5180\t-71\t[ESS]\t\n", address)
            elif command == "ADD_NETWORK":
                self.send("13\n", address)
            elif command.startswith("SET_NETWORK "):
                self.send("FAIL\n" if self.mode == "set_fail" and " psk " in command else "OK\n", address)
            elif command.startswith("SELECT_NETWORK "):
                self.selected = int(command.split()[-1])
                self.send("OK\n", address)
                if self.selected == 13 and self.mode == "auth_fail":
                    self.event("<3>CTRL-EVENT-SSID-TEMP-DISABLED id=13 reason=WRONG_KEY\n")
                elif self.mode != "connect_timeout":
                    self.event(f"<3>CTRL-EVENT-CONNECTED - Connection completed [id={self.selected} id_str=]\n")
            elif command.startswith("REMOVE_NETWORK ") or command in ("SAVE_CONFIG", "DISCONNECT", "RECONNECT"):
                self.send("OK\n", address)
            else:
                self.send("UNKNOWN COMMAND\n", address)

    def close(self):
        self.stopping = True
        self.thread.join(timeout=1)
        for timer in self.timers:
            timer.join(timeout=1)
        self.socket.close()


def run(binary, recovery, prefix=()):
    def invoke(mode, action, arguments=(), secret=None):
        with tempfile.TemporaryDirectory(prefix="vfnet-") as directory:
            server = Supplicant(directory, mode)
            descriptors = []
            try:
                args = [*prefix, str(binary), "--control", server.path, "--timeout-ms", "300", "--wait-ms", "700", *arguments, action]
                if secret is not None:
                    reader, writer = os.pipe()
                    descriptors.append(reader)
                    os.write(writer, secret)
                    os.close(writer)
                    args[-1:-1] = ["--secret-fd", str(reader)]
                result = subprocess.run(args, capture_output=True, text=True, timeout=5, pass_fds=descriptors,
                                        env=os.environ | {"UBSAN_OPTIONS": "halt_on_error=1"})
                return result, list(server.commands), server.status_calls
            finally:
                for fd in descriptors:
                    os.close(fd)
                server.close()

    process, commands, _ = invoke("normal", "status")
    assert process.returncode == 0, process.stderr
    assert json.loads(process.stdout)["state"] == "connected"
    process, commands, _ = invoke("normal", "scan")
    assert process.returncode == 0, process.stderr
    scan = json.loads(process.stdout)
    assert len(scan["access_points"]) == 2 and scan["access_points"][0]["ssid_hex"] == "4c6162004f6e65"
    secret = b'test"\\passphrase'
    arguments = ["--ssid", 'a"\\lab', "--mode", "psk", "--hidden"]
    process, commands, _ = invoke("normal", "connect", arguments, secret)
    assert process.returncode == 0, process.stderr
    assert json.loads(process.stdout)["network_id"] == 13
    assert 'SET_NETWORK 13 ssid 61225c6c6162' in commands
    assert ('SET_NETWORK 13 psk "' + secret.decode() + '"') in commands
    assert "SET_NETWORK 13 scan_ssid 1" in commands and "SAVE_CONFIG" not in commands
    assert secret.decode() not in process.stdout + process.stderr
    process, commands, _ = invoke("normal", "connect", ["--ssid", "test", "--mode", "sae", "--save"], b"sae-test")
    assert process.returncode == 0 and "SET_NETWORK 13 ieee80211w 2" in commands and "SAVE_CONFIG" in commands, process.stderr
    process, commands, _ = invoke("set_fail", "connect", arguments, secret)
    assert process.returncode == 1 and "REMOVE_NETWORK 13" in commands and "SELECT_NETWORK 13" not in commands
    assert "REMOVE_NETWORK all" not in commands and secret.decode() not in process.stderr
    process, commands, calls = invoke("auth_fail", "connect", arguments, secret)
    assert process.returncode == 1 and "REMOVE_NETWORK 13" in commands and "SELECT_NETWORK 7" in commands
    assert calls == 1, "A terminal authentication failure must not be overwritten by STATUS before it is consumed"
    process, commands, _ = invoke("connect_timeout", "connect", arguments, secret)
    assert process.returncode == 1 and "REMOVE_NETWORK 13" in commands and "SELECT_NETWORK 7" in commands
    process, commands, _ = invoke("scan_fail", "scan")
    assert process.returncode == 1 and "SCAN_RESULTS" not in commands
    for mode in ("oversize", "nul"):
        process, _, _ = invoke(mode, "status")
        assert process.returncode == 1, (mode, process.stdout, process.stderr)
    with tempfile.TemporaryDirectory(prefix="vfnet-") as directory:
        server = Supplicant(directory, "late")
        try:
            process = subprocess.run([*prefix, str(recovery), server.path], capture_output=True, text=True, timeout=5,
                                     env=os.environ | {"UBSAN_OPTIONS": "halt_on_error=1"})
            assert process.returncode == 0, process.stderr
        finally:
            server.close()
    print("supplicant transport: separate events, scan, PSK/SAE quoting, rollback, auth/deadline failure, malformed/stale replies passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=pathlib.Path)
    parser.add_argument("recovery", type=pathlib.Path)
    parser.add_argument("--qemu", type=pathlib.Path)
    args = parser.parse_args()
    run(args.binary.resolve(), args.recovery.resolve(), (str(args.qemu),) if args.qemu else ())
