#!/usr/bin/env python3
"""vf-companiond's owner process (owner_fixture) against newly allocated host PTYs.

Never opens a real tty, board or disk.
"""
import argparse
import errno
import json
import os
from pathlib import Path
import pty
import select
import signal
import socket
import subprocess
import tempfile
import termios
import threading
import time
import unittest


def packet(command, data=b"\0"):
    size = len(data) + 9
    body = bytes([0xac, 0x69, size, 0, 0, command, len(data)]) + data
    return body + sum(body).to_bytes(2, "little")


class OwnerPTY(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="vfco-")
        self.addCleanup(self.temp.cleanup)
        self.run = Path(self.temp.name) / "run"
        self.master, self.slave = pty.openpty()
        self.tty = os.ttyname(self.slave)
        os.set_blocking(self.master, False)
        self.addCleanup(os.close, self.master)
        self.addCleanup(os.close, self.slave)
        self.procs = []
        self.addCleanup(self.stop_all)

    def stop_all(self):
        for proc in self.procs:
            if proc.poll() is None:
                proc.send_signal(signal.SIGTERM)
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
            out, err = proc.communicate()
            self.assertNotIn("AddressSanitizer", err, err)
            self.assertNotIn("runtime error:", err, err)

    def start(self, fresh=False, mute_result=0):
        proc = subprocess.Popen(COMMAND + [self.tty, str(self.run), str(int(fresh)), str(mute_result)],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.procs.append(proc)
        deadline = time.monotonic() + 3
        while not (self.run / "control.sock").exists():
            if proc.poll() is not None:
                self.fail(proc.communicate())
            if time.monotonic() >= deadline:
                self.fail("socket not created")
            time.sleep(0.01)
        return proc

    def request(self, text="status", raw=None):
        with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
            client.settimeout(3)
            client.connect(str(self.run / "control.sock"))
            client.sendall(raw if raw is not None else ("VFCP/1 " + text).encode())
            return json.loads(client.recv(4096))

    def read_frame(self, timeout=1):
        end = time.monotonic() + timeout
        data = b""
        while time.monotonic() < end:
            readable, _, _ = select.select([self.master], [], [], max(0, end-time.monotonic()))
            if readable:
                data += os.read(self.master, 256)
                if len(data) >= 4 and len(data) >= int.from_bytes(data[2:4], "little"):
                    return data
        return data

    def transaction(self, operation, ack=True):
        result = {}
        def client():
            result.update(self.request(operation))
        thread = threading.Thread(target=client)
        thread.start()
        frame = self.read_frame()
        if ack:
            os.write(self.master, packet(0))
        thread.join(timeout=3)
        self.assertFalse(thread.is_alive())
        return frame, result

    def test_quarantine_passive_events_and_no_tx(self):
        self.start()
        actual = termios.tcgetattr(self.slave)
        self.assertEqual(actual[4:6], [termios.B115200, termios.B115200])
        self.assertEqual(actual[0], 0)
        self.assertFalse(actual[2] & (termios.HUPCL | termios.CRTSCTS | termios.PARENB | termios.CSTOPB))
        initial = self.request()
        self.assertEqual(initial["epoch"], "unresolved-hardware-epoch")
        self.assertEqual(initial["companion_muted"], -1)
        os.write(self.master, packet(0) + packet(0x45, b"\x01"))
        time.sleep(0.03)
        state = self.request()
        self.assertEqual(state["unsolicited_acks"], 1)
        self.assertEqual(state["events"], 1)
        for operation in ("mute", "select-fiber", "select-aux", "unmute"):
            response = self.request(operation)
            self.assertEqual(response["error"], "epoch-unverified")
            self.assertEqual(response["companion_muted"], -1)
            self.assertEqual(response["local_mute_result"], 0)
        self.assertEqual(self.read_frame(0.05), b"")

    def test_duplicate_owner_rejected_before_tty_access(self):
        self.start()
        result = subprocess.run(COMMAND + [self.tty, str(self.run), "0", "0"],
                                capture_output=True, text=True, timeout=3)
        self.assertEqual(result.returncode, 3, result.stderr)
        self.assertIn("runtime-lock", result.stderr)
        self.assertEqual(self.request()["result"], 0)
        self.assertEqual(self.read_frame(0.03), b"")

    def test_actual_client_status_and_quarantine_result(self):
        self.start()
        client = COMMAND[:-1] + [str(Path(COMMAND[-1]).with_name("vf-companionctl")),
                                  "--socket", str(self.run / "control.sock")]
        status = subprocess.run(client + ["status"], capture_output=True, text=True, timeout=4)
        self.assertEqual(status.returncode, 0, status.stderr)
        self.assertEqual(json.loads(status.stdout)["epoch"], "unresolved-hardware-epoch")
        mute = subprocess.run(client + ["mute"], capture_output=True, text=True, timeout=4)
        self.assertEqual(mute.returncode, 1)
        self.assertEqual(json.loads(mute.stdout)["error"], "epoch-unverified")

    def test_simulated_epoch_control_order_and_timeout_poison(self):
        self.start(fresh=True)
        self.assertEqual(self.request("unmute")["error"], "sequence-required")
        frame, reply = self.transaction("mute")
        self.assertEqual(frame, packet(0xc7, b"\x01"))
        self.assertEqual(reply["companion_muted"], 1)
        frame, reply = self.transaction("select-fiber")
        self.assertEqual(frame, packet(0xc8, b"\x01"))
        self.assertEqual(reply["source"], "fiber")
        frame, reply = self.transaction("unmute")
        self.assertEqual(frame, packet(0xc7, b"\x00"))
        self.assertEqual(reply["companion_muted"], 0)
        frame, reply = self.transaction("mute", ack=False)
        self.assertEqual(reply["error"], "deadline")
        self.assertEqual(reply["epoch"], "poisoned")
        os.write(self.master, packet(0))  # late reply cannot repair the epoch
        self.assertEqual(self.request("mute")["error"], "epoch-poisoned")
        self.assertEqual(self.request()["companion_muted"], -1)
        self.assertEqual(self.read_frame(0.05), b"")

    def test_bad_ipc_packets_and_explicit_fallback_failure(self):
        self.start(mute_result=-errno.ENODEV)
        for payload in (b"", b"raw c7 0", b"VFCP/1 status\0junk", b"x" * 200):
            if not payload:
                continue  # zero-byte seqpacket means orderly peer close
            result = self.request(raw=payload)
            self.assertLess(result["result"], 0)
            self.assertEqual(result["local_mute_result"], -errno.ENODEV)
        self.assertEqual(self.request("local-mute")["result"], -errno.ENODEV)
        self.assertEqual(self.read_frame(0.03), b"")

    def test_uart_hangup_poison_keeps_status_available(self):
        self.start()
        # Duplicate master cleanup descriptor then close the last live endpoint.
        master = self.master
        os.close(master)
        self.master = os.open(os.devnull, os.O_RDONLY)
        self.assertEqual(self.master, master)  # cleanup still closes the same fd
        time.sleep(0.05)
        state = self.request()
        self.assertEqual(state["epoch"], "poisoned")
        self.assertEqual(state["local_mute_result"], 0)

    def test_restart_does_not_inherit_verified_epoch(self):
        proc = self.start(fresh=True)
        proc.send_signal(signal.SIGTERM)
        proc.wait(timeout=3)
        self.assertFalse((self.run / "control.sock").exists())
        self.start(fresh=False)
        os.write(self.master, packet(0))
        time.sleep(0.03)
        self.assertEqual(self.request()["epoch"], "unresolved-hardware-epoch")
        self.assertEqual(self.request("mute")["error"], "epoch-unverified")

    def test_disconnected_unmute_request_remutes_with_independent_ack(self):
        self.start(fresh=True)
        self.transaction("mute")
        self.transaction("select-fiber")
        client = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        client.connect(str(self.run / "control.sock"))
        client.sendall(b"VFCP/1 unmute")
        self.assertEqual(self.read_frame(), packet(0xc7, b"\x00"))
        client.close()
        os.write(self.master, packet(0))
        self.assertEqual(self.read_frame(), packet(0xc7, b"\x01"))
        os.write(self.master, packet(0))
        state = self.request()
        self.assertEqual(state["companion_muted"], 1)
        self.assertEqual(state["local_mute_result"], 0)

    def test_sigterm_after_unmute_runs_bounded_mute_cleanup(self):
        proc = self.start(fresh=True)
        self.transaction("mute")
        self.transaction("select-fiber")
        self.transaction("unmute")
        proc.send_signal(signal.SIGTERM)
        self.assertEqual(self.read_frame(), packet(0xc7, b"\x01"))
        os.write(self.master, packet(0))
        self.assertEqual(proc.wait(timeout=2), 0)
        self.assertFalse((self.run / "control.sock").exists())

    def test_expired_client_request_is_not_executed_after_scheduler_pause(self):
        proc = self.start()
        with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
            client.settimeout(2)
            client.connect(str(self.run / "control.sock"))
            # FIFO accept + a second replied request establish first acceptance.
            self.request()
            proc.send_signal(signal.SIGSTOP)
            os.waitpid(proc.pid, os.WUNTRACED)
            try:
                time.sleep(0.35)
                client.sendall(b"VFCP/1 local-mute")
            finally:
                proc.send_signal(signal.SIGCONT)
            result = json.loads(client.recv(4096))
            self.assertEqual(result["error"], "deadline")
        self.assertEqual(self.request()["epoch"], "unresolved-hardware-epoch")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--fixture", required=True)
    parser.add_argument("--runner", default="")
    args = parser.parse_args()
    COMMAND = ([args.runner] if args.runner else []) + [str(Path(args.fixture).resolve())]
    unittest.main(argv=[__file__], verbosity=2)
