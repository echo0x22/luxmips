#!/usr/bin/env python3
"""
vf320sh — unified VF320 debug terminal (Telnet + UART).

A single TUI client for the VF320 device shell over either WiFi/Telnet or
USB-UART serial.  Adds command history (prompt_toolkit), directory tab-completion, colours,
always-on session logging, and WiFi-OTA `push`.

Usage:
  ./vf320sh.py                          # telnet, auto-detect using VF320_MAC or the local wifi.mac via ARP
  ./vf320sh.py --uart                   # auto-detect /dev/ttyUSB* or /dev/ttyACM*
  ./vf320sh.py --uart --raw             # real interactive Linux shell (Ctrl-] returns)
  ./vf320sh.py --uart /dev/ttyACM0      # explicit serial port
  ./vf320sh.py --baud 9600              # custom baud rate
  ./vf320sh.py --host "$VF320_IP"       # custom telnet host
  ./vf320sh.py --discover --interface wlan0  # find VF320 on this LAN; no console opened
  ./vf320sh.py --port 2323              # custom telnet port
  ./vf320sh.py --no-color               # disable ANSI (for pipe / agent)
  ./vf320sh.py --log /tmp/my.log        # explicit log path

Agent / batch mode (NON-interactive — scripts & AI agents MUST use this, never a
hand-rolled os.open()/termios harness; it handles the DTR/RTS-safe open + burst-send):
  ./vf320sh.py --uart --no-color --exec "uname -a"          # run one cmd, print output
  ./vf320sh.py --uart --exec "mount -t f2fs /dev/sda3 /mnt" --exec "ls /mnt"  # chain
  echo -e "cmd1\\ncmd2" | ./vf320sh.py --uart --stdin       # commands from stdin
  ./vf320sh.py --uart --listen 30                           # passive boot-log capture
  ./vf320sh.py --uart --listen 90 --follow-reenumeration    # same adapter by-id after USB reconnect
  ./vf320sh.py --uart --reset --listen 35                   # reboot + capture boot log
  ./vf320sh.py --uart --tx-hex "03 0d"                      # send raw bytes (Ctrl-C, Enter)
  ./vf320sh.py --host "$VF320_IP" --put-file dtb.bin --remote-path /media/sda1/dtb.bin
  # tune with --cmd-timeout S / --settle S / --no-prompt (e.g. for `reboot`).

Runtime commands (colon-prefixed to avoid device-command conflicts):
  :uart [port] [baud]    switch to UART transport
  :telnet [host] [port]  switch to Telnet transport
  :raw                   byte-for-byte passthrough (Ctrl-] exits raw mode)
  :status                connection info
  :log                   show log file path
  push [file]            WiFi-OTA flash (telnet only)
  mon                    live key-event stream (Ctrl-C stops)
  q / quit               exit
"""

import argparse
import atexit
import base64
import hashlib
import http.client
import ipaddress
import json
import errno
import glob
import math
import os
import posixpath
import re
import secrets
import shlex
import shutil
from pathlib import Path
import signal
import stat
import subprocess
try:
    from prompt_toolkit import PromptSession
    from prompt_toolkit.history import FileHistory
    from prompt_toolkit.patch_stdout import patch_stdout
    from prompt_toolkit.completion import Completer, Completion
    from prompt_toolkit.formatted_text import ANSI
except ImportError:
    # Only the interactive terminal needs it: batch mode, discovery, transfers, FOTA and the
    # tools that import this module (ultraupgrade, flash_fw, vf320-clock) work without.
    PromptSession = None
    Completer = object
import threading
import select
import socket
import sys
import tempfile
import termios
import tty
import time
import zlib
from abc import ABC, abstractmethod
from datetime import datetime
from urllib.parse import urlsplit
from xml.etree import ElementTree

# ---------------------------------------------------------------------------
# Project paths
# ---------------------------------------------------------------------------
_SELF    = os.path.abspath(__file__)
_SCRIPTS = os.path.dirname(_SELF)
_PROJECT = os.path.dirname(_SCRIPTS)
_PRIVATE_DIR = Path(os.environ.get("VF320_CONFIG_DIR") or
                    Path(os.environ.get("XDG_CONFIG_HOME") or Path.home() / ".config") / "vf320")
_LOG_DIR = str(_PRIVATE_DIR / "captures")
_IMG     = os.path.join(_PROJECT, "images", "HCFOTA.bin")
_HIST    = os.path.expanduser("~/.vf320sh_history")

# ---------------------------------------------------------------------------
# Defaults
# ---------------------------------------------------------------------------
def configured_mac():
    value = os.environ.get("VF320_MAC")
    if value is None:
        try:
            value = (_PRIVATE_DIR / "wifi.mac").read_text().strip()
        except FileNotFoundError:
            return None
    if not re.fullmatch(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}", value):
        raise ValueError("VF320_MAC or the local wifi.mac must contain a six-byte MAC address")
    return value.lower()


DEF_HOST  = None                   # telnet host: None -> auto-detect the configured MAC via ARP
DEF_PORT  = 23
AUTO_DEV  = "auto"
DEF_DEV   = AUTO_DEV
DEF_BAUD  = 115200
PROMPT_RE = b"vf320> "


def http_request(host, path, *, body=None, port=80, timeout=20, headers=None):
    """Projector HTTP transport for downloads, binary uploads and UPnP SOAP."""
    if not path.startswith('/') or path.startswith('//') or any(c in path for c in '\r\n'):
        raise ValueError('HTTP path must be local to the specified projector')
    connection = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        request_headers = {'Content-Type': 'application/octet-stream'} if body is not None else {}
        request_headers.update(headers or {})
        connection.request('POST' if body is not None else 'GET', path, body=body, headers=request_headers)
        response = connection.getresponse()
        data = response.read(1024 * 1024 + 1)
        if len(data) > 1024 * 1024:
            raise ValueError('HTTP response exceeds 1 MiB')
        if not 200 <= response.status < 300:
            if len(data) <= 8192 and any(key.lower() == 'soapaction' for key in request_headers):
                try:
                    fault = ElementTree.fromstring(data).find('.//{urn:schemas-upnp-org:control-1-0}UPnPError')
                except ElementTree.ParseError:
                    fault = None
                if fault is not None:
                    code = fault.findtext('{*}errorCode', '')
                    reason = fault.findtext('{*}errorDescription', '')[:160]
                    if code.isdigit() and len(code) <= 4:
                        raise ValueError(f'HTTP {response.status}: UPnP {code} {reason!r}')
            raise ValueError(f'HTTP {response.status}: {data[:256]!r}')
        return data
    finally:
        connection.close()


def discover_media_renderer(host, timeout=4):
    """Return the MediaRenderer description advertised by this projector on its LAN."""
    target = socket.gethostbyname(host)
    service = 'urn:schemas-upnp-org:device:MediaRenderer:1'
    query = (f'M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n'
             f'MAN: "ssdp:discover"\r\nMX: 2\r\nST: {service}\r\n\r\n').encode('ascii')
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as route:
        route.connect((target, 1900))
        local = route.getsockname()[0]
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as search:
        search.bind((local, 0))
        search.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(local))
        deadline = time.monotonic() + timeout
        attempts = 0
        next_request = 0
        while time.monotonic() < deadline:
            now = time.monotonic()
            if attempts < 3 and now >= next_request:
                search.sendto(query, ('239.255.255.250', 1900))
                attempts += 1
                next_request = now + 0.8 if attempts < 3 else deadline
            search.settimeout(max(0.001, min(next_request, deadline) - now))
            try:
                packet, source = search.recvfrom(8192)
            except TimeoutError:
                continue
            if source[0] != target:
                continue
            lines = packet.decode('latin1').split('\r\n')
            if not lines[0].startswith('HTTP/1.1 200 '):
                continue
            fields = dict((k.lower(), v.strip()) for k, sep, v in
                          (line.partition(':') for line in lines[1:]) if sep)
            if fields.get('st') == service and fields.get('location'):
                try:
                    location = urlsplit(fields['location'])
                    if location.scheme == 'http' and location.hostname in {host, target} and location.path:
                        return fields['location']
                except ValueError:
                    continue
    return None


def redact_settings(value):
    if isinstance(value, dict):
        return {k: ('<redacted>' if any(s in k.lower() for s in ('password', 'passwd', 'psk'))
                    else redact_settings(v)) for k, v in value.items()}
    if isinstance(value, list):
        return [redact_settings(v) for v in value]
    return value


def detect_device_ip(mac=None):
    """Resolve the VF320's current IP from the host ARP/neighbour table by its MAC.
    The MAC identifies the projector across DHCP changes. Returns an IP str or None.
    Never pokes UART for the IP (opening the serial line would reset the device)."""
    mac = mac or configured_mac()
    if not mac:
        return None
    mac = mac.lower()
    try:
        out = subprocess.run(["ip", "-4", "neigh", "show"], capture_output=True,
                             text=True, timeout=3).stdout
        for ln in out.splitlines():
            fields = ln.lower().split()
            if "lladdr" not in fields:
                continue
            index = fields.index("lladdr") + 1
            if index >= len(fields) or fields[index] != mac:
                continue
            try:
                return str(ipaddress.IPv4Address(fields[0]))
            except ipaddress.AddressValueError:
                continue
    except Exception:
        pass
    try:
        with open("/proc/net/arp") as f:
            for ln in f.read().splitlines()[1:]:
                parts = ln.split()
                if len(parts) >= 4 and parts[3].lower() == mac:
                    return parts[0]
    except Exception:
        pass
    return None


def discover_device_ip(interface, mac=None):
    """Find the exact VF320 MAC with a bounded ARP scan on an explicit interface.

    This opens no device transport. Non-root callers use sudo -A and inherit the
    caller's SUDO_ASKPASS; scanner output is kept out of the console/session log.
    """
    if not interface or not re.fullmatch(r"[A-Za-z0-9_.:-]{1,15}", interface):
        raise ValueError("an explicit network interface is required")
    try:
        socket.if_nametoindex(interface)
    except OSError as exc:
        raise ValueError(f"network interface {interface!r} is unavailable") from exc
    mac = mac or configured_mac()
    if not mac:
        raise ValueError("set VF320_MAC or save the projector MAC in the local wifi.mac file")
    scanner = shutil.which("arp-scan")
    if not scanner:
        raise RuntimeError("arp-scan is not installed")
    argv = [scanner, "--interface", interface, "--localnet", "--retry=2",
            "--timeout=300", "--plain", "--quiet"]
    if os.geteuid() != 0:
        argv = ["sudo", "-A", *argv]
    # File-backed output bounds memory even if the scanner misbehaves. Only a
    # limited result is read, and stderr (which may include sudo details) is omitted.
    limit = 1024 * 1024
    with tempfile.TemporaryFile() as output:
        try:
            completed = subprocess.run(argv, stdout=output, stderr=subprocess.DEVNULL,
                                       timeout=30)
        except subprocess.TimeoutExpired as exc:
            raise RuntimeError("arp-scan timed out after 30 seconds") from exc
        except OSError as exc:
            raise RuntimeError("could not start arp-scan (check sudo -A)") from exc
        if completed.returncode:
            raise RuntimeError(f"arp-scan failed with status {completed.returncode} "
                               "(check interface and sudo -A access)")
        output.seek(0)
        data = output.read(limit + 1)
    if len(data) > limit:
        raise RuntimeError("arp-scan output exceeds 1 MiB")
    matches = set()
    for line in data.decode("utf-8", "replace").splitlines():
        fields = line.split()
        if len(fields) < 2 or fields[1].lower() != mac.lower():
            continue
        try:
            matches.add(str(ipaddress.IPv4Address(fields[0])))
        except ipaddress.AddressValueError:
            continue
    if len(matches) > 1:
        raise RuntimeError(f"ambiguous discovery: MAC {mac} replied at multiple IPs")
    return next(iter(matches), None)


UART_PATTERNS = ("/dev/ttyUSB*", "/dev/ttyACM*")
UART_BY_ID_DIR = "/dev/serial/by-id"

CMDS = [
    "help", "mon", "wifi", "uname", "uptime", "ver", "vsh",
    "cat ", "ls ", "ls", "touch ", "rm ", "mkdir ",
    "mem ", "poke ", "reboot", "wipepm",
    "cd ", "pwd",
    "mb ", "mh ", "mw ", "hexdump ", "dd ",
    "mount", "umount ", "mv ", "cp ",
    "date", "echo ", "cmp ", "exit",
    "push", "push ",
    "quit", "q",
    ":uart", ":uart ", ":telnet", ":telnet ", ":status", ":log",
    ":raw",
]

# ---------------------------------------------------------------------------
# Colour helpers
# ---------------------------------------------------------------------------
_NO_COLOR = False

def _c(code):
    """Return ANSI escape or empty string when colours are off."""
    return "" if _NO_COLOR else code

def col(s, c):
    _map = {
        "cyan":  "\033[96m", "grn":  "\033[92m", "red":  "\033[91m",
        "yel":   "\033[93m", "dim":  "\033[2m",  "rst":  "\033[0m",
        "bold":  "\033[1m",  "mag":  "\033[95m",  "blu":  "\033[94m",
    }
    return _c(_map.get(c, "")) + s + _c("\033[0m")

# ---------------------------------------------------------------------------
# Session Logger — always on
# ---------------------------------------------------------------------------
class SessionLog:
    """Append-only log that captures everything (commands, output, errors)."""

    def __init__(self, path=None):
        if path is None:
            os.makedirs(_LOG_DIR, mode=0o700, exist_ok=True)
            ts = datetime.now().strftime("%Y%m%d_%H%M%S")
            path = os.path.join(_LOG_DIR, f"session_{ts}.log")
        path = os.path.abspath(os.path.expanduser(path))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        self.path = path
        self._f = open(path, "a", encoding="utf-8", errors="replace",
                       opener=lambda name, flags: os.open(name, flags, 0o600))
        self._write(f"=== session started {datetime.now().isoformat()} ===\n")

    def _write(self, s):
        self._f.write(s)
        self._f.flush()

    def info(self, msg):
        self._write(f"[INFO]  {msg}\n")

    def cmd(self, line):
        self._write(f"[CMD]   {line}\n")

    def recv(self, data):
        if isinstance(data, bytes):
            data = data.decode("utf-8", "replace")
        # strip carriage returns and NULL bytes for cleaner logs
        data = data.replace("\r\n", "\n").replace("\r", "").replace("\x00", "")
        self._write(data)
        if not data.endswith("\n") and data:
            self._write("\n")

    def err(self, msg):
        self._write(f"[ERROR] {msg}\n")

    def close(self):
        self._write(f"=== session ended {datetime.now().isoformat()} ===\n")
        self._f.close()


# ---------------------------------------------------------------------------
# Transport abstraction
# ---------------------------------------------------------------------------
class Disconnected(Exception):
    pass


class Transport(ABC):
    """Abstract byte-stream transport to the device."""
    name = "none"
    _silence = None   # subclasses override: None=marker-based, float=silence-based

    @abstractmethod
    def connect(self):
        ...

    @abstractmethod
    def send(self, data: bytes):
        ...

    @abstractmethod
    def recv(self, timeout: float = 0.3) -> bytes:
        """Non-blocking receive; returns b'' if nothing available within *timeout*."""
        ...

    @abstractmethod
    def close(self):
        ...

    @abstractmethod
    def label(self) -> str:
        """Human-readable connection label for the status bar."""
        ...

    def recv_until(self, marker=PROMPT_RE, timeout=8.0, silence=...) -> bytes:
        """Read until *marker* is seen or silence; raise Disconnected on EOF.

        For UART (no known prompt), pass silence=0.5 to stop after 0.5s of
        no new data instead of waiting for a marker that will never come.
        """
        if silence is ...:
            silence = self._silence
        buf = b""
        deadline = time.time() + timeout
        last_data = time.time()
        try:
            while time.time() < deadline:
                with transport_lock:
                    chunk = self.recv(timeout=0.15)
                if chunk is None:
                    raise Disconnected
                if chunk:
                    buf += chunk
                    last_data = time.time()
                    deadline = time.time() + timeout   # reset on activity
                elif silence and buf and (time.time() - last_data) >= silence:
                    break  # got data, then silence — we're done
                if marker and buf.rstrip().endswith(marker.rstrip()):
                    break
        except KeyboardInterrupt:
            pass
        return buf

    def fileno(self):
        return None



class TelnetTransport(Transport):
    name = "telnet"
    _silence = None  # wait for vf320> prompt marker

    def __init__(self, host=DEF_HOST, port=DEF_PORT):
        self.host = host
        self.port = port
        self._sock = None

    def connect(self):
        self._sock = socket.create_connection((self.host, self.port), timeout=5)
        self._sock.settimeout(None)

    def send(self, data: bytes):
        self._sock.sendall(data)

    def send_bounded(self, data: bytes, timeout: float):
        """Send every byte with an explicit deadline for bulk binary transfers."""
        view = memoryview(data)
        deadline = time.monotonic() + timeout
        while view:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("Telnet send timed out")
            _, writable, _ = select.select([], [self._sock], [], remaining)
            if not writable:
                raise TimeoutError("Telnet send timed out")
            try:
                sent = self._sock.send(view, socket.MSG_DONTWAIT)
            except (BlockingIOError, InterruptedError):
                continue
            if sent <= 0:
                raise Disconnected
            view = view[sent:]

    def recv(self, timeout=0.3) -> bytes:
        r, _, _ = select.select([self._sock], [], [], timeout)
        if r:
            chunk = self._sock.recv(4096)
            if not chunk:
                return None   # EOF
            return chunk
        return b""

    def close(self):
        if self._sock:
            try:
                self._sock.close()
            except Exception:
                pass
            self._sock = None

    def fileno(self):
        return self._sock.fileno() if self._sock else None

    def label(self):
        return f"{self.host}:{self.port}"


def _uart_sort_key(path):
    name = os.path.basename(path)
    for order, prefix in enumerate(("ttyUSB", "ttyACM")):
        if name.startswith(prefix):
            try:
                return (order, int(name[len(prefix):]), name)
            except ValueError:
                return (order, 9999, name)
    return (99, 9999, name)


def detect_uart_ports():
    ports = []
    for pat in UART_PATTERNS:
        ports.extend(glob.glob(pat))
    return sorted(set(ports), key=_uart_sort_key)


def _proc_cmd(pid):
    try:
        with open(f"/proc/{pid}/cmdline", "rb") as f:
            raw = f.read().replace(b"\x00", b" ").strip()
        if raw:
            return raw.decode("utf-8", "replace")
    except OSError:
        pass
    try:
        with open(f"/proc/{pid}/comm", "r", encoding="utf-8", errors="replace") as f:
            return f.read().strip()
    except OSError:
        return "?"


def tty_owners(port):
    owners = []
    try:
        target = os.path.realpath(port)
    except OSError:
        return owners
    my_pid = os.getpid()

    for proc in glob.glob("/proc/[0-9]*"):
        try:
            pid = int(os.path.basename(proc))
        except ValueError:
            continue
        if pid == my_pid:
            continue

        fd_dir = os.path.join(proc, "fd")
        try:
            fds = os.listdir(fd_dir)
        except OSError:
            continue

        for fd in fds:
            fd_path = os.path.join(fd_dir, fd)
            try:
                link = os.readlink(fd_path)
            except OSError:
                continue
            if os.path.realpath(link) == target:
                owners.append((pid, _proc_cmd(pid)))
                break

    return sorted(owners)


def _print_tty_owners(port, owners):
    print(col(f"{port} is already open by:", "yel"))
    for pid, cmd in owners:
        print(col(f"  pid {pid}: {cmd}", "dim"))


def _answer_yes(s):
    return s.strip().lower() in ("y", "yes")


def release_tty_owners(port, owners, log):
    for pid, cmd in owners:
        try:
            os.kill(pid, signal.SIGTERM)
            log.info(f"sent SIGTERM to pid {pid}: {cmd}")
        except ProcessLookupError:
            pass
        except PermissionError as e:
            msg = f"cannot terminate pid {pid}: {e}"
            print(col(msg, "red"))
            log.err(msg)

    deadline = time.time() + 1.5
    while time.time() < deadline:
        if not tty_owners(port):
            return True
        time.sleep(0.1)

    remaining = tty_owners(port)
    for pid, cmd in remaining:
        try:
            os.kill(pid, signal.SIGKILL)
            log.info(f"sent SIGKILL to pid {pid}: {cmd}")
        except ProcessLookupError:
            pass
        except PermissionError as e:
            msg = f"cannot kill pid {pid}: {e}"
            print(col(msg, "red"))
            log.err(msg)

    deadline = time.time() + 0.8
    while time.time() < deadline:
        if not tty_owners(port):
            return True
        time.sleep(0.1)

    remaining = tty_owners(port)
    if remaining:
        _print_tty_owners(port, remaining)
        log.err(f"{port} is still busy after release attempt")
        return False
    return True


def choose_uart_port(port, log):
    if port and port != AUTO_DEV:
        return port

    ports = detect_uart_ports()
    if not ports:
        raise RuntimeError("no UART device found (/dev/ttyUSB* or /dev/ttyACM*)")

    if len(ports) == 1:
        print(col(f"auto UART: {ports[0]}", "dim"))
        log.info(f"auto UART selected {ports[0]}")
        return ports[0]

    print(col("UART devices:", "yel"))
    for i, candidate in enumerate(ports, 1):
        owners = tty_owners(candidate)
        busy = " busy" if owners else ""
        print(col(f"  {i}) {candidate}{busy}", "dim"))

    if sys.stdin.isatty():
        ans = input(col("select UART [1]: ", "yel")).strip()
        if ans:
            if ans.isdigit() and 1 <= int(ans) <= len(ports):
                port = ports[int(ans) - 1]
            elif os.path.exists(ans):
                port = ans
            else:
                raise RuntimeError(f"invalid UART selection: {ans}")
        else:
            port = ports[0]
    else:
        port = ports[0]

    print(col(f"auto UART: {port}", "dim"))
    log.info(f"auto UART selected {port}")
    return port


def ensure_uart_available(port, log):
    owners = tty_owners(port)
    if not owners:
        return True

    _print_tty_owners(port, owners)
    if not sys.stdin.isatty():
        log.err(f"{port} is busy and stdin is not interactive")
        return False

    ans = input(col(f"free {port}? [y/N] ", "yel"))
    if not _answer_yes(ans):
        log.err(f"{port} busy; user declined release")
        return False

    ok = release_tty_owners(port, owners, log)
    if ok:
        print(col(f"{port} released", "grn"))
        log.info(f"{port} released")
    return ok


class UartTransport(Transport):
    name = "uart"
    _silence = 0.3   # Balanced silence timeout

    def __init__(self, port=DEF_DEV, baud=DEF_BAUD):
        self.port = port
        self.baud = baud
        self._fd = None

    def connect(self):
        try:
            import os, fcntl, struct, termios
        except ImportError as e:
            raise RuntimeError(f"UART setup requires a POSIX termios platform: {e}")

        speed_name = f"B{self.baud}"
        if not hasattr(termios, speed_name):
            raise RuntimeError(f"unsupported UART baud rate: {self.baud}")
        speed = getattr(termios, speed_name)

        # Open manually so PySerial never asserts DTR/RTS; VF320 can halt/reset on those lines.
        fd = os.open(self.port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        try:
            self._clear_dtr_rts(fd, fcntl, struct, termios)

            attrs = termios.tcgetattr(fd)
            attrs[0] = 0  # raw input: no CR/LF conversion, no IXON/XOFF
            attrs[1] = 0  # raw output
            attrs[3] = 0  # no canonical mode, echo, or signal chars

            cflag = attrs[2]
            cflag &= ~(termios.PARENB | termios.CSTOPB | termios.CSIZE)
            cflag |= termios.CS8 | termios.CREAD | termios.CLOCAL
            for opt in ("CRTSCTS", "HUPCL"):
                if hasattr(termios, opt):
                    cflag &= ~getattr(termios, opt)
            attrs[2] = cflag

            attrs[4] = speed
            attrs[5] = speed
            attrs[6][termios.VMIN] = 0
            attrs[6][termios.VTIME] = 0

            termios.tcsetattr(fd, termios.TCSANOW, attrs)
            self._clear_dtr_rts(fd, fcntl, struct, termios)
            termios.tcflush(fd, termios.TCIFLUSH)
        except Exception:
            os.close(fd)
            raise

        self._fd = fd

    @staticmethod
    def _clear_dtr_rts(fd, fcntl, struct, termios):
        bits = 0
        for opt in ("TIOCM_DTR", "TIOCM_RTS"):
            if hasattr(termios, opt):
                bits |= getattr(termios, opt)
        if bits and hasattr(termios, "TIOCMBIC"):
            fcntl.ioctl(fd, termios.TIOCMBIC, struct.pack("I", bits))

    def reset_pulse(self, hold=0.35):
        """Deliberately reboot the VF320 by pulsing DTR+RTS. The SoC halts/resets on
        these lines: assert (hold ~0.35s) then release -> the device reboots. Use ONLY
        when you WANT a fresh boot (e.g. to capture a boot log). connect() already
        clears DTR/RTS; never assert them by accident — an accidental assert HALTS the
        SoC and looks exactly like a dead UART."""
        import fcntl, struct
        bits = 0
        for opt in ("TIOCM_DTR", "TIOCM_RTS"):
            if hasattr(termios, opt):
                bits |= getattr(termios, opt)
        if not bits or self._fd is None:
            return
        fcntl.ioctl(self._fd, termios.TIOCMBIS, struct.pack("I", bits))
        time.sleep(hold)
        fcntl.ioctl(self._fd, termios.TIOCMBIC, struct.pack("I", bits))

    def send(self, data: bytes):
        os.write(self._fd, data)

    def send_break(self, duration=0.25):
        """Hold TX low briefly, always releasing BREAK; never change DTR/RTS.

        The wait leaves transport_lock free so another transport can sample the
        board while BREAK is active. Keep this UART open until the call returns.
        """
        if (isinstance(duration, bool) or not isinstance(duration, (int, float))
                or not 0 < duration <= 5):
            raise ValueError("UART BREAK duration must be finite and between 0 and 5 seconds")
        if self._fd is None:
            raise Disconnected("UART BREAK requires a connected transport")
        import fcntl

        assert_break = getattr(termios, "TIOCSBRK", None)
        clear_break = getattr(termios, "TIOCCBRK", None)
        if assert_break is None or clear_break is None:
            # Python omits these on this Linux x86_64 host. Values verified in
            # /usr/include/asm-generic/ioctls.h; other ABIs must expose constants.
            if sys.platform == "linux" and os.uname().machine == "x86_64":
                assert_break, clear_break = 0x5427, 0x5428
            else:
                raise RuntimeError("UART BREAK ioctls are unsupported on this platform")

        fd = self._fd
        try:
            with transport_lock:
                fcntl.ioctl(fd, assert_break)
            time.sleep(duration)
        finally:
            with transport_lock:
                fcntl.ioctl(fd, clear_break)

    def recv(self, timeout=0.3) -> bytes:
        if timeout <= 0:
            try:
                chunk = os.read(self._fd, 4096)
                return chunk or b""
            except BlockingIOError:
                return b""
            except Exception as e:
                print(f"\n[UART Read Crash] {repr(e)}")
                return None

        deadline = time.monotonic() + timeout
        buf = b""
        try:
            while time.monotonic() < deadline:
                wait = max(0, min(0.05, deadline - time.monotonic()))
                r, _, _ = select.select([self._fd], [], [], wait)
                if not r:
                    continue
                try:
                    chunk = os.read(self._fd, 4096)
                    if not chunk:
                        continue
                    buf += chunk
                except BlockingIOError:
                    continue
            return buf
        except Exception as e:
            # Surface the error instead of dying silently
            print(f"\n[UART Read Crash] {repr(e)}")
            return None

    def close(self):
        if self._fd is not None:
            try:
                os.close(self._fd)
            except Exception:
                pass
            self._fd = None

    def fileno(self):
        return self._fd

    def is_disconnected(self):
        """Check kernel hangup/error without consuming input or treating idle as loss."""
        if self._fd is None:
            return True
        flags = select.POLLHUP | select.POLLERR | select.POLLNVAL
        poller = select.poll()
        poller.register(self._fd, flags)
        return any(events & flags for _, events in poller.poll(0))

    def label(self):
        return f"{self.port} @ {self.baud}"


# ---------------------------------------------------------------------------
# Shell logic
# ---------------------------------------------------------------------------
g_dir = []   # cached directory listing for TAB completion
g_prompt = "vf320> " # dynamic device prompt

bg_run = True
bg_pause = threading.Event()
transport_lock = threading.RLock()



def show(data, log):
    """Pretty-print device output, extracting and stripping the prompt."""
    global g_prompt
    txt = data.decode("utf-8", "replace").replace("\r\n", "\n").replace("\x00", "").rstrip()
    
    lines = txt.split("\n")
    if lines and (lines[-1].endswith("#") or lines[-1].endswith(">")):
        g_prompt = lines[-1].strip() + " "
        txt = "\n".join(lines[:-1]).rstrip()
    elif txt.endswith("vf320>"):
        txt = txt[:-6].rstrip()
        g_prompt = "vf320> "
        
    if txt:
        log.recv(txt)
        for ln in txt.split("\n"):
            bad = ("FAIL" in ln or "error" in ln.lower() or "cannot" in ln)
            print(col(ln, "red") if bad else ln)


def raw_passthrough(transport, log):
    """Interactive byte-for-byte terminal for Linux shells and full-screen tools.

    Ctrl-] returns to the vf320sh line UI. Ctrl-C, Ctrl-D, arrows, backspace,
    and ANSI escape sequences are passed through to the device unchanged.
    """
    fd = transport.fileno()
    if fd is None:
        print(col("raw: current transport has no selectable fd", "red"))
        return

    print(col("raw passthrough active; Ctrl-] returns to vf320sh", "yel"))
    log.info("raw passthrough started")

    old_stdin = None
    if sys.stdin.isatty():
        old_stdin = termios.tcgetattr(sys.stdin.fileno())
        tty.setraw(sys.stdin.fileno())

    try:
        while True:
            r, _, _ = select.select([sys.stdin, fd], [], [], 0.1)
            if sys.stdin in r:
                data = os.read(sys.stdin.fileno(), 1024)
                if not data:
                    break
                if b"\x1d" in data:
                    before, _, after = data.partition(b"\x1d")
                    if before:
                        transport.send(before)
                    if after:
                        log.info(f"raw discarded {len(after)} bytes after Ctrl-]")
                    break
                transport.send(data)
                log.cmd("raw:" + data.decode("utf-8", "replace").replace("\r", "\\r").replace("\n", "\\n"))
            if fd in r:
                chunk = transport.recv(timeout=0)
                if chunk is None:
                    raise Disconnected
                if chunk:
                    os.write(sys.stdout.fileno(), chunk)
                    log.recv(chunk)
    finally:
        if old_stdin is not None:
            termios.tcsetattr(sys.stdin.fileno(), termios.TCSADRAIN, old_stdin)
        print()
        log.info("raw passthrough stopped")



def bg_monitor(transport_ref, log):
    while bg_run:
        if bg_pause.is_set():
            time.sleep(0.05)
            continue
        try:
            t = transport_ref[0]
            if t is not None:
                with transport_lock:
                    chunk = t.recv(timeout=0.1)
                if chunk:
                    show(chunk, log)
        except Disconnected:
            pass
        except Exception:
            pass


def parse_ls(data):
    out = []
    for ln in data.decode("utf-8", "replace").replace("\r\n", "\n").split("\n"):
        ln = ln.strip()
        if ln and not ln.startswith("vf320") and "cannot" not in ln and ": " not in ln:
            out.append(ln)
    return out


def refresh_dir(transport, cwd):
    global g_dir
    bg_pause.set()
    try:
        with transport_lock:
            transport.send(b"ls " + cwd.encode() + b"\n")
        g_dir = parse_ls(transport.recv_until())
    except Disconnected:
        raise
    except Exception:
        g_dir = []
    finally:
        bg_pause.clear()



class Vf320Completer(Completer):
    def get_completions(self, document, complete_event):
        text = document.text_before_cursor
        words = text.lstrip().split()
        is_path = bool(words) and words[0] in ("cat", "ls", "cd") and \
            (len(words) > 1 or text.endswith(" "))
        pool = g_dir if is_path else CMDS
        last_word = words[-1] if words and not text.endswith(" ") else ""
        for item in pool:
            if item.startswith(last_word):
                yield Completion(item, start_position=-len(last_word))


def do_push(transport, path, log):
    bg_pause.set()
    try:
        _do_push(transport, path, log)
    finally:
        bg_pause.clear()    # also after a refused push: device output must show again


def _do_push(transport, path, log):
    if transport.name != "telnet":
        print(col("push: only available over telnet (WiFi)", "red"))
        log.err("push attempted over UART — rejected")
        return
    path = os.path.abspath(os.path.expanduser(path or _IMG))
    if not os.path.isfile(path):
        print(col("push: no such file: " + path, "red"))
        log.err(f"push: file not found: {path}")
        return
    sz = os.path.getsize(path)
    msg = f"push: {path} ({sz} bytes) -> WiFi-OTA..."
    print(col(msg, "yel"))
    log.info(msg)
    transport.send(b"otapush %d\n" % sz)
    time.sleep(0.3)
    with open(path, "rb") as f:
        transport.send(f.read())
    deadline = time.time() + 90
    while time.time() < deadline:
        chunk = transport.recv(timeout=1.0)
        if chunk is None:
            raise Disconnected
        if chunk:
            for ln in chunk.decode("utf-8", "replace").replace("\r\n", "\n").split("\n"):
                if ln.strip():
                    print(col("  " + ln.strip(), "dim"))
                    log.recv(ln)
            if b"OTA OK" in chunk or b"OTA FAILED" in chunk:
                deadline = time.time() + 5


def do_mon(transport, log):
    bg_pause.set()
    print(col("mon: streaming key events — press device keys; Ctrl-C to stop", "yel"))
    log.info("mon: started")
    transport.send(b"mon\n")
    try:
        while True:
            chunk = transport.recv(timeout=0.5)
            if chunk is None:
                raise Disconnected
            if chunk:
                txt = chunk.decode("utf-8", "replace").replace("\r\n", "\n")
                sys.stdout.write(_c("\033[92m") + txt + _c("\033[0m"))
                sys.stdout.flush()
                log.recv(txt)
    except KeyboardInterrupt:
        transport.send(b"\n")
        time.sleep(0.3)
        try:
            transport.recv(timeout=0.3)
        except Exception:
            pass
        print()
        log.info("mon: stopped (Ctrl-C)")


    bg_pause.clear()


def banner(transport, log):
    """Print connection banner."""
    kind = transport.name.upper()
    lbl = transport.label()
    ts = datetime.now().strftime("%H:%M:%S")
    line = f"── {kind} ── {lbl} ── {ts} ──"
    bar = "─" * len(line)
    print(col(bar, "dim"))
    print(col(line, "bold"))
    print(col(bar, "dim"))
    print(col(f"  log: {log.path}", "dim"))
    print()
    log.info(f"connected via {kind} to {lbl}")


def make_prompt(transport, cwd):
    """Build the coloured interactive prompt using the dynamic device prompt."""
    t = transport.name
    c_transport = "mag" if t == "uart" else "cyan"
    
    # The device prompt already names the shell; the Telnet cwd is not repeated here.
    prefix = col(f"[{t}]", c_transport)
    return prefix + " " + col(g_prompt, "grn")


def connect_transport(transport, log):
    """Attempt connection; log errors. Returns True on success."""
    try:
        if transport.name == "uart":
            transport.port = choose_uart_port(transport.port, log)
            if not ensure_uart_available(transport.port, log):
                return False
        transport.connect()
        return True
    except Exception as e:
        if transport.name == "uart" and isinstance(e, OSError) and e.errno == errno.EBUSY:
            owners = tty_owners(transport.port)
            if owners:
                _print_tty_owners(transport.port, owners)
        msg = f"connect failed ({transport.name} {transport.label()}): {e}"
        print(col(msg, "red"))
        log.err(msg)
        return False


# ---------------------------------------------------------------------------
# Agent / batch mode — NON-interactive device driving for scripts & AI agents.
#
# Use THIS (via the CLI flags below), never a hand-rolled os.open()/termios
# harness. It does the DTR/RTS-safe open (UartTransport), burst-sends whole
# command lines (per-char pacing DROPS chars on this SoC -> PS2 hang), and
# captures until the shell prompt / silence. Reinventing it wastes hours and
# will HALT the SoC by fumbling DTR/RTS. See the module docstring for examples.
# ---------------------------------------------------------------------------
def _looks_like_prompt(buf):
    """True if the tail of *buf* is a shell prompt (busybox '/ # ', HCRTOS 'vf320> ')."""
    last = buf.rsplit(b"\n", 1)[-1]
    return last.endswith(b"# ") or last.endswith(b"$ ") or last.endswith(b"> ")


def agent_capture(transport, timeout=20.0, settle=0.4, stop_on_prompt=True):
    """Read until a prompt (if stop_on_prompt), *settle* s of silence, or *timeout*
    s total. Returns raw bytes. Never touches DTR/RTS. Raises Disconnected on EOF."""
    buf = b""
    start = last = time.time()
    while time.time() - start < timeout:
        with transport_lock:
            d = transport.recv(timeout=0.2)
        if d is None:                       # EOF / device rebooted
            raise Disconnected
        if d:
            buf += d
            last = time.time()
            if stop_on_prompt and _looks_like_prompt(buf):
                with transport_lock:        # tiny grace for trailing bytes
                    tail = transport.recv(timeout=0.15)
                if tail:
                    buf += tail
                break
        elif buf and (time.time() - last) >= settle:
            break
    return buf


def _agent_send(transport, data, chunk=12, gap=0.004):
    """Send in small chunks with a short gap so the device's tiny UART RX FIFO does
    not overrun on a burst. The SoC 8250 RX FIFO is 16 bytes; a full-speed burst of
    a long line drops the tail -> the shell hangs on a PS2 '>' prompt. Per-byte
    pacing also drops chars; ~12-byte chunks with a 4 ms gap is the reliable middle."""
    with transport_lock:
        for i in range(0, len(data), chunk):
            transport.send(data[i:i + chunk])
            time.sleep(gap)


def _check_agent_command(cmd):
    # The deployed pre-quiet1 firmware forces volume 100 for these diagnostics.
    # Even "vfaudio play 5" reaches its old atoi-based loud path. New diagnostic
    # names deliberately stay unknown on old firmware; never translate them.
    for line in re.split(r"[\r\n]", cmd):
        match = re.match(r"^\s*(vfaudio|vfpcm|btamp)(?=\s|$)", line)
        if match:
            raise ValueError(
                f"{match.group(1)} is retired after the excessive-volume test; "
                "quiet1 firmware uses the distinct vfquiet/vfpreview commands")


def agent_exec(transport, cmd, timeout=20.0, settle=0.4, stop_on_prompt=True):
    """Chunk-send one command line and capture the reply (FIFO-overrun safe)."""
    _check_agent_command(cmd)
    try:                                    # drain any stale bytes first
        agent_capture(transport, timeout=0.4, settle=0.2, stop_on_prompt=False)
    except Disconnected:
        pass
    _agent_send(transport, cmd.encode() + b"\r")
    return agent_capture(transport, timeout=timeout, settle=settle,
                         stop_on_prompt=stop_on_prompt)


class CheckedResult:
    """Output and remote exit status from a checked shell command."""

    def __init__(self, stdout, returncode):
        self.stdout = stdout
        self.returncode = returncode


class RemoteCommandError(RuntimeError):
    def __init__(self, command, returncode, stdout=b""):
        super().__init__(f"remote command failed with exit status {returncode}: {command}")
        self.command = command
        self.returncode = returncode
        self.stdout = stdout


class RemoteTransferError(RuntimeError):
    pass


class HcrtosReadError(RemoteTransferError):
    """Failed cat framing with an unvalidated received prefix for diagnosis."""

    def __init__(self, message, remote_path, expected_size, partial_data):
        super().__init__(message)
        self.remote_path = remote_path
        self.expected_size = expected_size
        self.partial_data = bytes(partial_data)


class HcrtosChunkedReadError(HcrtosReadError):
    """Aborted chunked read; no prefix is a verified whole-file result."""

    def __init__(self, message, remote_path, expected_size, partial_data,
                 completed_size, scratch_path):
        super().__init__(message, remote_path, expected_size, partial_data)
        self.completed_size = completed_size
        self.scratch_path = scratch_path


class HcrtosFileputResult:
    def __init__(self, remote_path, size, crc32):
        self.remote_path = remote_path
        self.size = size
        self.crc32 = crc32


class HcrtosOtaResult:
    def __init__(self, size, output):
        self.size = size
        self.output = output


def _hcrtos_ota_reply(transport, size, timeout, *, ready):
    data = bytearray()
    deadline = time.monotonic() + timeout
    ready_line = re.compile(
        rb"(?m)^otapush: streaming " + str(size).encode("ascii") +
        rb" bytes into RAM - send the file now\.\.\.\r?$")
    returned = re.compile(rb"(?m)^hcfota returned (-?[0-9]+)\r?$")
    while time.monotonic() < deadline:
        chunk = transport.recv(timeout=min(0.5, max(0.0, deadline - time.monotonic())))
        if chunk is None:
            needed = "streaming readiness" if ready else "hcfota returned 0 and OTA OK"
            raise RemoteTransferError(
                f"HCRTOS OTA connection closed before {needed}")
        if not chunk:
            continue
        data.extend(chunk)
        if len(data) > 1024 * 1024:
            raise RemoteTransferError("HCRTOS OTA response exceeds 1 MiB")
        match = returned.search(data)
        if match and int(match.group(1)) != 0:
            raise RemoteTransferError(
                f"HCRTOS updater returned {match.group(1).decode('ascii')}")
        if re.search(rb"(?m)^OTA FAILED(?:[^\r\n]*)\r?$", data):
            raise RemoteTransferError("HCRTOS updater reported OTA FAILED")
        if ready:
            if ready_line.search(data):
                return bytes(data)
        elif match and int(match.group(1)) == 0 and re.search(rb"(?m)^OTA OK(?:[^\r\n]*)\r?$", data):
            return bytes(data)
    needed = "streaming readiness" if ready else "hcfota returned 0 and OTA OK"
    raise RemoteTransferError(f"timed out waiting for HCRTOS OTA {needed}")


def hcrtos_checked_ota(transport, local_path, *, chunk_bytes=65536,
                       ready_timeout=15.0, send_timeout=180.0, flash_timeout=600.0):
    """Run one HCRTOS native OTA with explicit framing and terminal status.

    The command is issued exactly once. Payload bytes are sent only after the
    size-specific streaming prompt, and success requires both the native updater's
    zero return code and its final OTA OK line. Any ambiguous close or timeout
    aborts the connection and is never retried.
    """
    if getattr(transport, "name", None) != "telnet":
        raise ValueError("HCRTOS OTA requires TelnetTransport")
    if chunk_bytes < 1 or chunk_bytes > 1024 * 1024:
        raise ValueError("chunk_bytes must be between 1 and 1048576")
    if min(ready_timeout, send_timeout, flash_timeout) <= 0:
        raise ValueError("HCRTOS OTA timeouts must be positive")
    send_bounded = getattr(transport, "send_bounded", None)
    if not callable(send_bounded):
        raise ValueError("HCRTOS OTA requires a bounded Telnet sender")
    local_path = Path(local_path)
    if not local_path.is_file():
        raise ValueError(f"local file does not exist: {local_path}")
    size = local_path.stat().st_size
    if size < 1 or size > 16 * 1024 * 1024:
        raise ValueError("HCRTOS OTA size must be between 1 byte and 16 MiB")

    command = f"otapush {size}\n".encode("ascii")
    started = False
    try:
        with transport_lock:
            while True:
                stale = transport.recv(timeout=0)
                if stale is None:
                    raise RemoteTransferError("HCRTOS OTA connection closed before command")
                if not stale:
                    break
            started = True
            send_bounded(command, send_timeout)
            _hcrtos_ota_reply(transport, size, ready_timeout, ready=True)

            sent = 0
            payload_deadline = time.monotonic() + send_timeout
            with local_path.open("rb") as stream:
                while sent < size:
                    chunk = stream.read(min(chunk_bytes, size - sent))
                    if not chunk:
                        raise RemoteTransferError("local file changed during HCRTOS OTA")
                    remaining = payload_deadline - time.monotonic()
                    if remaining <= 0:
                        raise RemoteTransferError("timed out sending HCRTOS OTA payload")
                    send_bounded(chunk, remaining)
                    sent += len(chunk)
                if stream.read(1):
                    raise RemoteTransferError("local file changed during HCRTOS OTA")
            output = _hcrtos_ota_reply(
                transport, size, flash_timeout, ready=False)
    except Exception as exc:
        if started:
            close = getattr(transport, "close", None)
            if close:
                close()
        if isinstance(exc, (RemoteTransferError, ValueError)):
            raise
        raise RemoteTransferError(f"HCRTOS OTA failed: {exc}") from exc
    return HcrtosOtaResult(size, output)


def _checked_shell_command(command, marker):
    if "\r" in command or "\n" in command:
        raise ValueError("checked command must be one shell line")
    return (f"{command}; __vf320_rc=$?; "
            f"printf '\\n{marker}%s\\n' \"$__vf320_rc\"")


def _parse_checked_output(data, marker, command):
    marker_bytes = marker.encode("ascii")
    pattern = re.compile(rb"(?m)^" + re.escape(marker_bytes) + rb"([0-9]+)\r?$")
    matches = list(pattern.finditer(data))
    if not matches:
        raise RemoteTransferError(f"remote command result marker missing: {command}")
    returncode = int(matches[-1].group(1))
    # A UART shell normally echoes the full wrapped command, including the secret
    # marker. Only a marker at the start of a received line is authoritative.
    clean_lines = [line for line in data.splitlines(keepends=True)
                   if marker_bytes not in line]
    stdout = b"".join(clean_lines)
    result = CheckedResult(stdout, returncode)
    if returncode:
        raise RemoteCommandError(command, returncode, stdout)
    return result


def agent_checked_command(transport, command, timeout=20.0, settle=0.4):
    """Run one UART/Telnet shell command and require its actual exit status.

    The random result token must appear at the start of its own received line, so
    an echoed input command cannot be mistaken for successful execution.
    """
    marker = f"__VF320_RC_{secrets.token_hex(4)}__"
    wrapped = _checked_shell_command(command, marker)
    output = agent_exec(transport, wrapped, timeout=timeout, settle=settle)
    return _parse_checked_output(output, marker, command)


def _remote_path(path):
    value = os.fspath(path)
    parts = value.split("/")[1:] if value.startswith("/") else []
    if (not re.fullmatch(r"/[A-Za-z0-9._/-]+", value) or not parts or
            any(part in ("", ".", "..") for part in parts)):
        raise ValueError("remote path must be an absolute safe POSIX path")
    return value


def _hcrtos_fileput_path(path):
    """Validate the intentionally narrow writable destinations in HCRTOS."""
    value = _remote_path(path)
    parts = value.split("/")[1:]
    if len(value) > 180:
        raise ValueError("HCRTOS fileput path is too long")
    if parts[0] == "tmp" and len(parts) >= 2:
        return value
    if parts[0] == "media" and len(parts) >= 3:
        return value
    raise ValueError("HCRTOS fileput path must name a file below /tmp or /media/<mount>")


def _file_crc32(path, chunk_bytes):
    size = 0
    checksum = 0
    with open(path, "rb") as stream:
        while True:
            chunk = stream.read(chunk_bytes)
            if not chunk:
                break
            size += len(chunk)
            checksum = zlib.crc32(chunk, checksum)
    return size, checksum & 0xffffffff


def _fileput_reply(transport, expected, timeout):
    data = bytearray()
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        chunk = transport.recv(timeout=min(0.2, max(0.0, deadline - time.monotonic())))
        if chunk is None:
            raise Disconnected
        if chunk:
            data.extend(chunk)
            if len(data) > 8192:
                raise RemoteTransferError("HCRTOS fileput reply exceeds 8 KiB")
            match = re.search(rb"(?m)^FILEPUT ERROR ([^\r\n]+)\r?$", data)
            if match:
                raise RemoteTransferError(
                    "HCRTOS fileput failed: " + match.group(1).decode("ascii", "replace"))
            if re.search(rb"(?m)^" + re.escape(expected) + rb"\r?$", data):
                return bytes(data)
    raise RemoteTransferError(
        "timed out waiting for HCRTOS fileput response: " + expected.decode("ascii"))


def _hcrtos_sync_prompt(transport, timeout, send_bounded=None):
    """Complete a tokenized no-op and consume its following shell prompt."""
    token = f"__VF320_SYNC_{secrets.token_hex(4)}__".encode("ascii")
    command = b"echo " + token + b"\n"
    if send_bounded:
        send_bounded(command, timeout)
    else:
        transport.send(command)
    data = bytearray()
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        chunk = transport.recv(timeout=min(0.2, max(0.0, deadline - time.monotonic())))
        if chunk is None:
            raise RemoteTransferError("HCRTOS connection closed before shell prompt")
        if not chunk:
            continue
        data.extend(chunk)
        if len(data) > 64 * 1024:
            raise RemoteTransferError("HCRTOS banner exceeds 64 KiB")
        token_line = re.search(
            rb"(?:^|[\r\n]|" + re.escape(PROMPT_RE) + rb")" +
            re.escape(token) + rb"\r?\n", data)
        if token_line and data.endswith(PROMPT_RE):
            return bytes(data)
    raise RemoteTransferError("timed out synchronizing HCRTOS shell prompt")


def _positive_finite(value):
    """A real number (not a bool) above 0 and below infinity; NaN is not."""
    return (isinstance(value, (int, float)) and not isinstance(value, bool) and
            0 < value < float("inf"))


def _hcrtos_read_target(remote_path, expected_size):
    """Argument checks shared by both HCRTOS readers; returns the validated path."""
    remote_path = _remote_path(remote_path)
    if len(remote_path) > 180:
        raise ValueError("HCRTOS file read path is too long")
    if (not isinstance(expected_size, int) or isinstance(expected_size, bool) or
            not 0 <= expected_size <= 32 * 1024 * 1024):
        raise ValueError("HCRTOS expected size must be an integer from 0 to 32 MiB")
    return remote_path


def hcrtos_read_file(transport, remote_path, expected_size, *, timeout=120.0):
    """Read raw HCRTOS cat output with a caller-known size and exact trailer.

    The custom Telnet shell does not echo the command or escape binary output.
    A file may contain NUL, 0xff and even the complete shell prompt, so only
    the bytes after expected_size are interpreted as framing. This checks
    framing, not content integrity; callers should compare a trusted digest or
    independent reads. Any protocol failure closes the connection, never retries.
    HcrtosReadError.partial_data retains an unvalidated prefix for diagnosis;
    it must not be treated as a successful file read.
    """
    if getattr(transport, "name", None) != "telnet":
        raise ValueError("HCRTOS file read requires TelnetTransport")
    remote_path = _hcrtos_read_target(remote_path, expected_size)
    if not _positive_finite(timeout):
        raise ValueError("HCRTOS file read timeout must be positive and finite")
    send_bounded = getattr(transport, "send_bounded", None)
    if not callable(send_bounded):
        raise ValueError("HCRTOS file read requires a bounded Telnet sender")

    trailer = b"\r\n" + PROMPT_RE
    framed_size = expected_size + len(trailer)
    data = bytearray()
    try:
        with transport_lock:
            deadline = time.monotonic() + timeout
            _hcrtos_sync_prompt(transport, min(timeout, 8.0), send_bounded=send_bounded)
            pending = transport.recv(timeout=0)
            if pending is None:
                raise RemoteTransferError("HCRTOS connection closed before file read")
            if pending:
                raise RemoteTransferError("HCRTOS extra bytes after synchronized prompt")
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise RemoteTransferError("timed out before HCRTOS file read")
            send_bounded(f"cat {remote_path}\r".encode("ascii"), remaining)
            while len(data) < framed_size:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise RemoteTransferError(
                        f"timed out on short HCRTOS file reply: {len(data)}/{framed_size} bytes")
                chunk = transport.recv(timeout=min(0.2, remaining))
                if chunk is None:
                    raise RemoteTransferError(
                        f"HCRTOS connection closed during file read: {len(data)}/{framed_size} bytes")
                if len(data) + len(chunk) > framed_size:
                    raise RemoteTransferError("HCRTOS file reply exceeds expected length")
                data.extend(chunk)
            if data[expected_size:] != trailer:
                raise RemoteTransferError("HCRTOS file reply has an invalid trailer")
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise RemoteTransferError("timed out checking HCRTOS file trailer")
            # Catch surplus bytes delivered separately from the completed frame.
            tail = transport.recv(timeout=min(0.1, remaining))
            if tail is None:
                raise RemoteTransferError("HCRTOS connection closed after file trailer")
            if tail:
                raise RemoteTransferError("HCRTOS extra bytes after file trailer")
            return bytes(data[:expected_size])
    except BaseException as exc:
        # A partial cat reply would desynchronize the next command, including
        # when an operator interrupts a large read. Reconnect before trying again.
        try:
            transport.close()
        except Exception:
            pass
        if isinstance(exc, Exception):
            raise HcrtosReadError(str(exc), remote_path, expected_size, data) from exc
        raise


def _hcrtos_chunk_command(transport, command, timeout):
    """Read one bounded text reply; never drain away a failed/stale frame."""
    deadline = time.monotonic() + timeout
    sender = transport.send_bounded
    _hcrtos_sync_prompt(transport, min(timeout, 8.0), send_bounded=sender)
    pending = transport.recv(timeout=0)
    if pending is None or pending:
        raise RemoteTransferError("HCRTOS stale bytes/disconnect before chunk command")
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise RemoteTransferError("timed out before HCRTOS chunk command")
    sender(command.encode('ascii') + b'\r', remaining)
    reply = bytearray()
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise RemoteTransferError("timed out waiting for HCRTOS chunk command prompt")
        part = transport.recv(timeout=min(0.2, remaining))
        if part is None:
            raise RemoteTransferError("HCRTOS disconnected during chunk command")
        reply.extend(part)
        if len(reply) > 8192:
            raise RemoteTransferError("HCRTOS chunk command reply exceeds 8 KiB")
        if reply.endswith(PROMPT_RE):
            body = bytes(reply[:-len(PROMPT_RE)])
            # NSH emits LF for dd statistics; native shell commands use CRLF.
            # With statistics disabled dd can emit no text before its prompt.
            if body and not body.endswith(b'\n'):
                raise RemoteTransferError('HCRTOS chunk command has an invalid text trailer')
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise RemoteTransferError("timed out checking HCRTOS chunk command trailer")
            tail = transport.recv(timeout=min(0.1, remaining))
            if tail is None or tail:
                raise RemoteTransferError("HCRTOS extra bytes/disconnect after chunk command")
            return body.strip(b'\r\n')


def hcrtos_read_file_chunked(transport, remote_path, expected_size, *,
                             chunk_bytes=65536, timeout=600.0, chunk_timeout=30.0):
    """Read a known-size source via bounded dd RAM files and exact cat framing.

    Only a unique /tmp scratch file is written. NSH dd uses O_TRUNC and pads
    partial sectors, so gcd(offset, length, 4096) makes every requested chunk
    exact, including its final tail. Small tail divisors may make NSH's linear
    input skip slow; chunk_timeout can be raised explicitly. timeout bounds the
    complete operation, including successful scratch cleanup.

    A clean dd reply is not an exit-status proof (vsh discards it). The following
    exact-sized cat validates framing, while a trusted caller digest must still
    validate content: dd can pad an unexpectedly short source. No snapshot or
    source-size guarantee is made while another process can change the source.
    On any failure, close without retry or cleanup commands; the error reports
    the completed offset and unvalidated prefix. Reconnect before further I/O.
    """
    if getattr(transport, 'name', None) != 'telnet':
        raise ValueError('HCRTOS chunked read requires TelnetTransport')
    remote_path = _hcrtos_read_target(remote_path, expected_size)
    if (not isinstance(chunk_bytes, int) or isinstance(chunk_bytes, bool) or
            not 1 <= chunk_bytes <= 65536):
        raise ValueError('HCRTOS chunk_bytes must be an integer from 1 to 65536')
    for label, value in (('timeout', timeout), ('chunk_timeout', chunk_timeout)):
        if not _positive_finite(value):
            raise ValueError(f'HCRTOS {label} must be positive and finite')
    if not callable(getattr(transport, 'send_bounded', None)):
        raise ValueError('HCRTOS chunked read requires a bounded Telnet sender')
    scratch = f'/tmp/vf320-read-{secrets.token_hex(12)}.bin'
    if scratch == remote_path:
        raise ValueError('HCRTOS scratch path must differ from source')
    data = bytearray()
    deadline = time.monotonic() + timeout

    def remaining():
        duration = min(chunk_timeout, deadline - time.monotonic())
        if duration <= 0:
            raise RemoteTransferError('HCRTOS chunked read total deadline expired')
        return duration

    try:
        with transport_lock:
            if expected_size == 0:
                return hcrtos_read_file(transport, remote_path, 0, timeout=remaining())
            while len(data) < expected_size:
                offset = len(data)
                length = min(chunk_bytes, expected_size - offset)
                block = math.gcd(offset, length, 4096)
                command = (f'dd if={remote_path} of={scratch} bs={block} '
                           f'skip={offset // block} count={length // block}')
                reply = _hcrtos_chunk_command(transport, command, remaining())
                if reply and not re.fullmatch(
                        rb'[0-9]+ bytes copied, [0-9]+ msec, [0-9]+ KB/s', reply):
                    raise RemoteTransferError(f'HCRTOS dd did not complete cleanly: {reply!r}')
                chunk = hcrtos_read_file(transport, scratch, length, timeout=remaining())
                data.extend(chunk)
            reply = _hcrtos_chunk_command(transport, f'rm {scratch}', remaining())
            if reply != b'ok':
                raise RemoteTransferError(f'HCRTOS scratch cleanup failed: {reply!r}')
            remaining()
            return bytes(data)
    except BaseException as exc:
        try:
            transport.close()
        except Exception:
            pass
        if isinstance(exc, Exception):
            partial = data + getattr(exc, 'partial_data', b'')
            raise HcrtosChunkedReadError(
                f'chunked read stopped at {len(data)}/{expected_size}: {exc}',
                remote_path, expected_size, partial, len(data), scratch) from exc
        raise


def hcrtos_verified_put_file(transport, local_path, remote_path, *, chunk_bytes=65536,
                             timeout=120.0):
    """Stream one file to the HCRTOS Telnet shell and require its verified ACK.

    The firmware consumes exactly the declared byte count in binary mode. Bytes are
    therefore sent raw (including Telnet IAC 0xff), then the firmware fsyncs,
    rereads, checks CRC-32 and atomically renames its same-directory temporary file.
    This function never retries after payload transmission may have begun.
    """
    if getattr(transport, "name", None) != "telnet":
        raise ValueError("HCRTOS fileput requires TelnetTransport")
    if chunk_bytes < 1 or chunk_bytes > 1024 * 1024:
        raise ValueError("chunk_bytes must be between 1 and 1048576")
    remote_path = _hcrtos_fileput_path(remote_path)
    local_path = Path(local_path)
    if not local_path.is_file():
        raise ValueError(f"local file does not exist: {local_path}")
    size, checksum = _file_crc32(local_path, chunk_bytes)
    if size < 1 or size > 32 * 1024 * 1024:
        raise ValueError("HCRTOS fileput size must be between 1 byte and 32 MiB")

    ready = f"FILEPUT READY {size}".encode("ascii")
    complete = f"FILEPUT OK {size} {checksum:08x}".encode("ascii")
    command = f"fileput {remote_path} {size} {checksum:08x}\r".encode("ascii")

    started = False
    try:
        with transport_lock:
            send_bounded = getattr(transport, "send_bounded", None)
            # A random echo token plus its following prompt distinguishes this
            # synchronization point from a delayed initial banner. It also works
            # when a caller consumed the initial prompt or reuses the connection.
            _hcrtos_sync_prompt(
                transport, min(timeout, 8.0), send_bounded=send_bounded)
            while True:
                stale = transport.recv(timeout=0)
                if stale is None:
                    raise Disconnected
                if not stale:
                    break
            if send_bounded:
                send_bounded(command, timeout)
            else:
                transport.send(command)
            started = True
            _fileput_reply(transport, ready, timeout)
            sent = 0
            payload_deadline = time.monotonic() + timeout
            with local_path.open("rb") as stream:
                while sent < size:
                    chunk = stream.read(min(chunk_bytes, size - sent))
                    if not chunk:
                        raise RemoteTransferError("local file changed during HCRTOS fileput")
                    if send_bounded:
                        send_bounded(chunk, max(0.0, payload_deadline - time.monotonic()))
                    else:
                        transport.send(chunk)
                    sent += len(chunk)
                if stream.read(1):
                    raise RemoteTransferError("local file changed during HCRTOS fileput")
            _fileput_reply(transport, complete, timeout)
    except Exception:
        # Once framing begins, closing is the only safe abort: it makes the RTOS
        # receiver remove its temporary file and prevents residual bytes becoming
        # shell input. There is deliberately no automatic retry.
        if started:
            close = getattr(transport, "close", None)
            if close:
                close()
        raise
    return HcrtosFileputResult(remote_path, size, checksum)


def agent_verified_put_file(transport, local_path, remote_path, *, chunk_bytes=384,
                            timeout=20.0):
    """Copy a file through the existing safe transport, verify SHA-256, then rename."""
    if chunk_bytes < 1:
        raise ValueError("chunk_bytes must be positive")
    remote_path = _remote_path(remote_path)
    payload = Path(local_path).read_bytes()
    digest = hashlib.sha256(payload).hexdigest()
    token = secrets.token_hex(4)
    staged = f"{remote_path}.part-{token}"
    encoded = f"{staged}.b64"
    q_encoded = shlex.quote(encoded)
    agent_checked_command(transport, f": > {q_encoded}", timeout=timeout)
    ascii_payload = base64.b64encode(payload).decode("ascii")
    for offset in range(0, len(ascii_payload), chunk_bytes):
        chunk = ascii_payload[offset:offset + chunk_bytes]
        agent_checked_command(
            transport, f"printf %s {shlex.quote(chunk)} >> {q_encoded}", timeout=timeout)
    q_staged = shlex.quote(staged)
    q_remote = shlex.quote(remote_path)
    command = (f"base64 -d {q_encoded} > {q_staged} && "
               f"[ \"$(sha256sum {q_staged} | cut -d' ' -f1)\" = {digest} ] && "
               f"mv {q_staged} {q_remote} && rm -f {q_encoded}")
    try:
        agent_checked_command(transport, command, timeout=max(timeout, 60.0))
    except Exception:
        try:
            agent_checked_command(transport, f"rm -f {q_staged} {q_encoded}", timeout=timeout)
        except Exception:
            pass
        raise


def _openssh_options(port, identity, *, scp=False):
    options = ["-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=accept-new"]
    if identity is not None:
        options += ["-i", os.fspath(identity)]
    options += ["-P" if scp else "-p", str(port)]
    return options


def _validate_ssh_target(host, user):
    if (not host or not re.fullmatch(r"[A-Za-z0-9_.:-]+", host) or
            not user or not re.fullmatch(r"[A-Za-z0-9_.-]+", user)):
        raise ValueError("invalid SSH host or user")


def ssh_checked_command(host, command, *, user="root", port=22, identity=None,
                        ssh_bin="ssh", timeout=30.0):
    """Run a checked command with the system OpenSSH client."""
    _validate_ssh_target(host, user)
    marker = f"__VF320_RC_{secrets.token_hex(4)}__"
    wrapped = _checked_shell_command(command, marker)
    argv = [os.fspath(ssh_bin), *_openssh_options(port, identity),
            f"{user}@{host}", wrapped]
    try:
        completed = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise RemoteTransferError(f"SSH command transport failed: {exc}") from exc
    if completed.returncode:
        detail = completed.stderr.decode("utf-8", "replace").strip()
        raise RemoteTransferError(
            f"SSH transport exited with status {completed.returncode}: {detail}")
    return _parse_checked_output(completed.stdout, marker, command)


def ssh_verified_put_file(host, local_path, remote_path, *, user="root", port=22,
                          identity=None, scp_bin="scp", ssh_bin="ssh", timeout=120.0,
                          legacy_scp=True):
    """SCP to a temporary file, verify SHA-256, then rename.

    Modern OpenSSH defaults to SFTP, which Dropbear installations often omit.
    ``-O`` selects the legacy SCP protocol supported by the VF320 SSH target.
    """
    _validate_ssh_target(host, user)
    remote_path = _remote_path(remote_path)
    digest = hashlib.sha256(Path(local_path).read_bytes()).hexdigest()
    staged = f"{remote_path}.part-{secrets.token_hex(4)}"
    argv = [os.fspath(scp_bin), "-q", *(["-O"] if legacy_scp else []),
            *_openssh_options(port, identity, scp=True),
            os.fspath(local_path), f"{user}@{host}:{shlex.quote(staged)}"]
    q_staged = shlex.quote(staged)
    q_remote = shlex.quote(remote_path)
    command = (f"[ \"$(sha256sum {q_staged} | cut -d' ' -f1)\" = {digest} ] && "
               f"mv {q_staged} {q_remote}")
    try:
        try:
            completed = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                       timeout=timeout)
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise RemoteTransferError(f"SCP transport failed: {exc}") from exc
        if completed.returncode:
            detail = completed.stderr.decode("utf-8", "replace").strip()
            raise RemoteTransferError(
                f"SCP transport exited with status {completed.returncode}: {detail}")
        ssh_checked_command(host, command, user=user, port=port, identity=identity,
                            ssh_bin=ssh_bin, timeout=timeout)
    except Exception:
        try:
            ssh_checked_command(host, f"rm -f {q_staged}", user=user, port=port,
                                identity=identity, ssh_bin=ssh_bin, timeout=min(timeout, 5.0))
        except Exception:
            pass
        raise


# --- dual-OS switch -----------------------------------------------------------
# One contract for both personalities: the bootloader reads VFBOOT:/vf320.boot
# (clean_dev/bootloader/docs/USB_ROLLBACK.md). "linux" is the fail-closed
# one-shot trial; a stale vf320.trial is removed only after the new mode is
# published and read back, so any failure leaves the HCRTOS fallback in place.
BOOT_OS_MODES = {"linux": "trial", "linux-persist": "auto",
                 "hcrtos": "hcrtos", "previous": "previous"}
_BOOT_PAIRS = {"trial": ("vmlinux.uImage", "dtb.bin"), "auto": ("vmlinux.uImage", "dtb.bin"),
               "previous": ("vmlinux.uImage.prev", "dtb_prev.bin")}
VF_BOOT_SCRIPT = Path(__file__).resolve().parents[1] / "luxmips/device/usr/local/bin/vf-boot"


def _shell_lines(data):
    text = data.decode("utf-8", "replace").replace(PROMPT_RE.decode(), "\n")
    return [ln.strip() for ln in text.splitlines() if ln.strip()]


def hcrtos_find_vfboot(transport, timeout=20.0):
    """Return (mount, names) of the /media/sdX partition holding a kernel slot."""
    for part in _shell_lines(agent_exec(transport, "ls /media", timeout)):
        if not re.fullmatch(r"sd[a-z][0-9]*", part):
            continue
        root = f"/media/{part}"
        names = set(_shell_lines(agent_exec(transport, f"ls {root}", timeout)))
        if {"vmlinux.uImage", "vmlinux.uImage.prev"} & names:
            return root, names
    raise RemoteTransferError("no USB partition with a Linux kernel slot under /media")


def hcrtos_select_boot(transport, mode, *, reboot=True, timeout=20.0):
    """From the HCRTOS Telnet shell, choose the next OS and optionally reboot."""
    if mode not in BOOT_OS_MODES:
        raise ValueError(f"unknown boot mode {mode!r}: {', '.join(BOOT_OS_MODES)}")
    word = BOOT_OS_MODES[mode]
    root, names = hcrtos_find_vfboot(transport, timeout)
    missing = [n for n in _BOOT_PAIRS.get(word, ()) if n not in names]
    if missing:
        raise RemoteTransferError(f"{root}: kernel/DTB pair incomplete, missing {missing}")
    with tempfile.TemporaryDirectory(prefix="vf320-boot-") as tmp:
        local = Path(tmp) / "vf320.boot"
        local.write_bytes(word.encode() + b"\n")
        hcrtos_verified_put_file(transport, local, f"{root}/vf320.boot", timeout=timeout)
    if word not in _shell_lines(agent_exec(transport, f"cat {root}/vf320.boot", timeout)):
        raise RemoteTransferError("vf320.boot readback mismatch")
    marker_removed = False
    if "vf320.trial" in names:
        if "ok" not in _shell_lines(agent_exec(transport, f"rm {root}/vf320.trial", timeout)):
            raise RemoteTransferError("published mode but could not remove vf320.trial")
        marker_removed = True
    if reboot:
        try:
            agent_exec(transport, "reboot", timeout=3.0, stop_on_prompt=False)
        except Disconnected:
            pass
    return {"root": root, "mode": word, "marker_removed": marker_removed, "rebooted": reboot}


def linux_select_boot(host, mode, *, reboot=True, user="root", port=22, identity=None,
                      ssh_bin="ssh", timeout=60.0):
    """From the laptop, run the repo's vf-boot over SSH (works before it is installed)."""
    if mode not in BOOT_OS_MODES:
        raise ValueError(f"unknown boot mode {mode!r}: {', '.join(BOOT_OS_MODES)}")
    return _linux_vf_boot(host, [mode] + (["--reboot"] if reboot else []), reboot=reboot,
                          user=user, port=port, identity=identity, ssh_bin=ssh_bin,
                          timeout=timeout, failure="SSH boot switch failed")


FOTA_REMOTE_DIR = "/root/vf320-updates"


# Reboot in the background so the SSH session can return first. The "&" sits inside a subshell:
# ssh_checked_command appends "; __vf320_rc=$?", and "&;" is a shell syntax error.
LINUX_REBOOT_COMMAND = "sync; ( (sleep 1; reboot) >/dev/null 2>&1 </dev/null & )"


def linux_stage_fota(host, package, *, reboot=True, user="root", port=22, identity=None,
                     ssh_bin="ssh", scp_bin="scp", timeout=600.0):
    """Flash an HCFOTA package (bootloader, eromfs or firmware) without HCRTOS.

    Uploads the package to the running Linux with SHA-256 verification, then runs
    the repo's ``vf-boot fota``: it validates the package, copies it to VFBOOT and
    publishes the one-shot request that the bootloader (stickfota or later)
    verifies and flashes on the next boot. The loader only accepts a package whose
    version is newer than the installed one. Check the result afterwards with
    ``linux_fota_status`` / ``--fota-status``.
    """
    package = Path(package)
    if not package.is_file():
        raise ValueError(f"local file does not exist: {package}")
    if not re.fullmatch(r"[A-Za-z0-9._+-]{1,96}", package.name):
        raise ValueError(f"package file name not shell-safe: {package.name!r}")
    remote = f"{FOTA_REMOTE_DIR}/{package.name}"
    data = package.read_bytes()
    expect = f'fota=staged package="{len(data)} {zlib.crc32(data):08x}"'
    ssh = dict(user=user, port=port, identity=identity, ssh_bin=ssh_bin)
    _ssh_retry(ssh_checked_command, host, f"mkdir -p {FOTA_REMOTE_DIR}", timeout=60.0, **ssh)
    _ssh_retry(ssh_verified_put_file, host, package, remote, scp_bin=scp_bin,
               timeout=timeout, **ssh)
    # Staging takes about a minute on the projector and its SSH link drops easily:
    # a lost session is not a failure, the published request is what counts (the
    # script publishes it last, so a killed run leaves nothing half-staged).
    try:
        out = _linux_vf_boot(host, ["fota", remote], reboot=False, timeout=timeout, **ssh)
    except (RemoteTransferError, RemoteCommandError) as exc:
        detail = (getattr(exc, "stdout", b"") or b"").decode("utf-8", "replace")
        if "vf-boot:" in detail and "staged" not in detail:
            raise                       # the script itself refused the package
        out = f"(ssh session lost during staging: {exc})\n"
    status = _ssh_retry(linux_fota_status, host, **ssh)
    if expect not in status:
        raise RemoteCommandError("vf-boot fota", 1,
                                 (out + status + f"expected {expect}\n").encode())
    if reboot:
        try:
            _ssh_retry(ssh_checked_command, host, LINUX_REBOOT_COMMAND, timeout=60.0, **ssh)
        except RemoteCommandError:
            pass                        # the session may die with the reboot
        out += "vf320sh: rebooting; do not cut power until Linux is back\n"
    return out + status


def _ssh_retry(func, *args, attempts=5, delay=6.0, **kwargs):
    """Retry only transport failures (the projector's Wi-Fi SSH drops); a command
    that ran and failed is returned to the caller at once."""
    for attempt in range(attempts):
        try:
            return func(*args, **kwargs)
        except RemoteTransferError:
            if attempt == attempts - 1:
                raise
            time.sleep(delay)


def linux_fota_status(host, *, user="root", port=22, identity=None, ssh_bin="ssh",
                      timeout=60.0):
    """Result of the last ``vf-boot fota`` request: none|staged|interrupted|FAILED|ok."""
    return _linux_vf_boot(host, ["fota-status"], reboot=False, user=user, port=port,
                          identity=identity, ssh_bin=ssh_bin, timeout=timeout)


def _linux_vf_boot(host, vf_args, *, reboot, user, port, identity, ssh_bin, timeout,
                   failure=None):
    """Feed the repo's vf-boot to `sh -s VF_ARGS` on the projector; return its output.
    *failure* names the action in the message of a transport error."""
    _validate_ssh_target(host, user)
    argv = [os.fspath(ssh_bin), *_openssh_options(port, identity), f"{user}@{host}",
            "sh", "-s", *vf_args]
    try:
        done = subprocess.run(argv, input=VF_BOOT_SCRIPT.read_bytes(),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise RemoteTransferError(f"{failure or f'SSH vf-boot {vf_args[0]} failed'}: {exc}") from exc
    out = done.stdout.decode("utf-8", "replace")
    # A reboot can drop the session (ssh 255) after vf-boot already succeeded.
    if done.returncode and not (reboot and "vf-boot: rebooting" in out):
        raise RemoteCommandError(f"vf-boot {vf_args[0]}", done.returncode,
                                 done.stdout + done.stderr)
    return out


def _uart_by_id_path(port):
    """Pin one stable adapter alias; never guess another numbered UART."""
    explicit = os.path.abspath(os.fspath(port))
    if os.path.dirname(explicit) == UART_BY_ID_DIR and os.path.islink(explicit):
        return explicit
    target = os.path.realpath(explicit)
    aliases = [path for path in glob.glob(os.path.join(UART_BY_ID_DIR, '*'))
               if os.path.islink(path) and os.path.realpath(path) == target]
    if len(aliases) != 1:
        raise ValueError('UART follow requires one unambiguous /dev/serial/by-id alias; '
                         'pass that exact by-id path with --uart')
    return aliases[0]


def _uart_node_identity(path):
    """Resolve the alias and detect replacement even at the same ttyUSB name."""
    node = os.stat(path)
    if not stat.S_ISCHR(node.st_mode):
        raise ValueError('UART by-id target is not a character device')
    return (os.path.realpath(path), node.st_dev, node.st_ino, node.st_rdev)


def agent_listen_follow_uart(transport, duration, log, emit):
    """Passive capture across reenumeration of the same pinned by-id adapter.

    Silence never triggers reconnect. A missing/replaced by-id target, EOF or
    read error closes the old fd and retries only that alias through the existing
    UartTransport.connect(), until the original monotonic deadline. It never
    sends bytes, pulses reset/BREAK, selects another adapter or releases an owner.
    """
    if not isinstance(transport, UartTransport):
        raise ValueError('UART follow requires UartTransport')
    if not _positive_finite(duration):
        raise ValueError('UART follow duration must be positive and finite')
    by_id = _uart_by_id_path(transport.port)
    deadline = time.monotonic() + duration
    connected = transport.fileno() is not None
    opened = None
    if connected:
        try:
            current = _uart_node_identity(by_id)
            fd = os.fstat(transport.fileno())
            if current[1:] == (fd.st_dev, fd.st_ino, fd.st_rdev):
                opened = current
        except OSError:
            pass
    gaps = reconnects = 0
    waiting = None

    def note(message):
        log.info(message)
        sys.stderr.write(f'>>> [vf320sh] {message}\n')
        sys.stderr.flush()

    def pause():
        remaining = deadline - time.monotonic()
        if remaining > 0:
            time.sleep(min(0.25, remaining))

    def lose(reason):
        nonlocal connected, opened, gaps, waiting
        with transport_lock:
            transport.close()
        connected, opened = False, None
        gaps += 1
        waiting = None
        note(f'UART capture gap: {reason}; waiting only for {by_id}')

    note(f'UART follow pinned {by_id}; original listen deadline is unchanged')
    while time.monotonic() < deadline:
        try:
            current = _uart_node_identity(by_id)
            unavailable = None
        except (OSError, ValueError) as exc:
            current, unavailable = None, str(exc)
        if connected and (current is None or current != opened):
            lose('adapter path disappeared or its resolved device changed')
        if connected:
            try:
                with transport_lock:
                    hung_up = transport.is_disconnected()
            except OSError:
                hung_up = True
            if hung_up:
                lose('kernel reported UART hangup/error')
        if not connected:
            if current is None:
                detail = f'UART adapter unavailable: {unavailable}'
                if waiting != detail:
                    note(detail)
                    waiting = detail
                pause()
                continue
            owners = tty_owners(by_id)
            if owners:
                detail = f'UART reconnect waiting: {by_id} is owned by another process'
                if waiting != detail:
                    note(detail)
                    waiting = detail
                pause()
                continue
            if time.monotonic() >= deadline:
                break
            try:
                with transport_lock:
                    transport.port = by_id
                    transport.connect()
                    after = _uart_node_identity(by_id)
                    fd = os.fstat(transport.fileno())
                    if after != current or after[1:] != (fd.st_dev, fd.st_ino, fd.st_rdev):
                        raise OSError('UART by-id target changed while reconnecting')
                connected, opened = True, after
                reconnects += 1
                waiting = None
                note(f'UART capture resumed: {by_id} -> {after[0]}')
            except (OSError, ValueError, RuntimeError) as exc:
                with transport_lock:
                    transport.close()
                detail = f'UART reconnect failed: {exc}'
                if waiting != detail:
                    note(detail)
                    waiting = detail
                pause()
                continue
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        try:
            with transport_lock:
                data = transport.recv(timeout=min(0.3, remaining))
        except (OSError, Disconnected):
            data = None
        if data is None:
            lose('UART EOF or read error')
            pause()
        elif data:
            emit(data)
            log.recv(data)
    note(f'UART follow finished: gaps={gaps}, reconnects={reconnects}, '
         f'connected={int(connected)}; capture deadline reached')
    return {'gaps': gaps, 'reconnects': reconnects, 'connected': connected}


def run_agent_batch(transport, args, log):
    """Execute non-interactive agent actions (including verified HCRTOS fileput)
    and return an exit code. Captured device output is written to stdout verbatim."""
    def emit(b):
        sys.stdout.write(b.decode("utf-8", "replace"))
        sys.stdout.flush()

    if args.reset:
        if hasattr(transport, "reset_pulse"):
            transport.reset_pulse(hold=args.reset_hold)
            sys.stderr.write(">>> [vf320sh] DTR/RTS reset pulse sent (hold=%.2fs, device reboots)\n"
                             % args.reset_hold)
        else:
            sys.stderr.write(">>> [vf320sh] --reset is UART-only\n")
        sys.stderr.flush()

    if args.listen is not None:
        sys.stderr.write(">>> [vf320sh] listening %.1fs (passive, no DTR/RTS touch)\n"
                         % args.listen)
        sys.stderr.flush()
        if getattr(args, 'follow_reenumeration', False):
            agent_listen_follow_uart(transport, args.listen, log, emit)
            return 0
        end = time.time() + args.listen
        while time.time() < end:
            with transport_lock:
                d = transport.recv(timeout=0.3)
            if d is None:
                # EOF or a read error (adapter unplugged, Telnet closed). recv() then returns
                # at once every time: without this the loop spins until the deadline.
                raise Disconnected
            if d:
                emit(d)
                log.recv(d)

    if args.tx_hex:
        raw = bytes.fromhex(args.tx_hex.replace(",", " "))
        with transport_lock:
            transport.send(raw)
        log.cmd("tx-hex " + args.tx_hex)
        data = agent_capture(transport, args.cmd_timeout, args.settle,
                             stop_on_prompt=not args.no_prompt)
        emit(data)
        log.recv(data)

    if args.put_file:
        log.cmd(f"fileput {args.remote_path} <- {args.put_file}")
        result = hcrtos_verified_put_file(
            transport, args.put_file, args.remote_path,
            timeout=max(args.cmd_timeout, 120.0))
        line = (f"FILEPUT OK {result.size} {result.crc32:08x} "
                f"{result.remote_path}\n")
        sys.stdout.write(line)
        sys.stdout.flush()
        log.recv(line)

    if args.boot_os:
        log.cmd(f"boot-os {args.boot_os}")
        res = hcrtos_select_boot(transport, args.boot_os, reboot=not args.no_reboot,
                                 timeout=max(args.cmd_timeout, 20.0))
        line = (f"BOOT-OS OK mode={res['mode']} root={res['root']} "
                f"marker_removed={int(res['marker_removed'])} rebooted={int(res['rebooted'])}\n")
        sys.stdout.write(line)
        sys.stdout.flush()
        log.recv(line)
        if res["rebooted"]:
            return 0

    cmds = list(args.exec or [])
    if args.stdin:
        cmds += [ln.rstrip("\n") for ln in sys.stdin if ln.strip()]
    for c in cmds:
        log.cmd(c)
        data = agent_exec(transport, c, args.cmd_timeout, args.settle,
                          stop_on_prompt=not args.no_prompt)
        emit(data)
        if not data.endswith(b"\n"):
            sys.stdout.write("\n")
            sys.stdout.flush()
        log.recv(data)
    return 0


def build_parser():
    """The command line. Scripts and agents depend on every flag: keep it stable."""
    p = argparse.ArgumentParser(
        prog="vf320sh",
        description="Unified VF320 debug terminal — Telnet + UART with TUI, "
                    "colours, tab-completion, and always-on session logging.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=(
            "runtime commands (colon-prefixed):\n"
            "  :uart [port] [baud]    switch to UART\n"
            "  :telnet [host] [port]  switch to Telnet\n"
            "  :raw                   byte passthrough; Ctrl-] returns\n"
            "  :status                connection info\n"
            "  :log                   show log file path\n"
            "  push [file]            WiFi-OTA (telnet only)\n"
            "  mon                    key-event stream\n"
            "  q / quit               exit"
        ),
    )
    p.add_argument("--uart", nargs="?", const=DEF_DEV, default=None, metavar="PORT",
                   help="Use UART serial (no PORT: auto-detect /dev/ttyUSB* or /dev/ttyACM*)")
    p.add_argument("--baud", type=int, default=DEF_BAUD,
                   help=f"UART baud rate (default: {DEF_BAUD})")
    p.add_argument("--host", default=None,
                   help="Telnet host (default: auto-detect using VF320_MAC or the local wifi.mac via ARP/ip-neigh)")
    p.add_argument("--discover", action="store_true",
                   help="Find VF320 by MAC with arp-scan; print its IP without opening a console")
    p.add_argument("--dlna-discover", metavar="HOST",
                   help="Find the projector's open DLNA video app with multicast SSDP")
    p.add_argument("--interface", metavar="IFACE",
                   help="Explicit local interface for --discover (for example wlan0)")
    p.add_argument("--port", type=int, default=DEF_PORT,
                   help=f"Telnet port (default: {DEF_PORT})")
    p.add_argument("--no-color", action="store_true",
                   help="Disable ANSI colours (for pipe / agent)")
    p.add_argument("--raw", action="store_true",
                   help="Start in byte-for-byte passthrough mode (best for Linux shell; Ctrl-] returns)")
    p.add_argument("--log", default=None, metavar="PATH",
                   help="Explicit log file path (default: under the private VF320 config directory)")
    p.add_argument("--http-get", choices=['/setting_get', '/wifi_get'],
                   help="Read factory HCCast settings without a Telnet console")
    p.add_argument("--http-port", type=int, default=80, help="Factory HTTP port")
    # --- agent / batch mode (non-interactive; skips the TUI, prints to stdout) ---
    ag = p.add_argument_group("agent / batch mode (non-interactive — for scripts & AI agents)")
    ag.add_argument("--exec", action="append", metavar="CMD",
                    help="Burst-send CMD, capture until the shell prompt, print it. Repeatable.")
    ag.add_argument("--stdin", action="store_true",
                    help="Read commands from stdin, one per line (runs after any --exec).")
    ag.add_argument("--listen", type=float, metavar="SECS",
                    help="Passively capture SECS seconds (e.g. a boot log). No DTR/RTS touch.")
    ag.add_argument("--follow-reenumeration", action="store_true",
                    help="With passive --uart --listen: follow the same by-id adapter after USB reconnect; no reset.")
    ag.add_argument("--reset", action="store_true",
                    help="UART: pulse DTR/RTS to reboot the device (pair with --listen to catch boot).")
    ag.add_argument("--reset-hold", type=float, default=0.35, metavar="S",
                    help="How long to assert DTR/RTS for --reset (default 0.35s; try 2-3s for a deep-wedged SoC).")
    ag.add_argument("--tx-hex", metavar="HEX",
                    help="Send raw bytes given as hex (e.g. '03 0d' = Ctrl-C, Enter), then capture.")
    ag.add_argument("--put-file", metavar="LOCAL",
                    help="Stream LOCAL to the HCRTOS Telnet shell with CRC/readback verification.")
    ag.add_argument("--remote-path", metavar="PATH",
                    help="Destination for --put-file below /media/<mount>/ or /tmp/.")
    ag.add_argument("--boot-os", choices=list(BOOT_OS_MODES), metavar="MODE",
                    help="Choose the next OS (linux=one-shot trial, linux-persist, hcrtos, "
                         "previous) via VFBOOT:/vf320.boot, then reboot. HCRTOS over "
                         "Telnet by default; Linux with --ssh HOST.")
    ag.add_argument("--fota", metavar="HCFOTA", default=None,
                    help="With --ssh HOST: flash an HCFOTA package (bootloader/eromfs/firmware) "
                         "from Linux, no HCRTOS: upload, vf-boot fota, reboot; the "
                         "bootloader verifies and flashes it once.")
    ag.add_argument("--fota-status", action="store_true",
                    help="With --ssh HOST: show the result of the last --fota.")
    ag.add_argument("--no-reboot", action="store_true",
                    help="With --boot-os/--fota: publish the request but do not reboot.")
    ag.add_argument("--ssh", metavar="HOST", default=None,
                    help="With --boot-os/--fota: the projector is running Linux at HOST (SSH root).")
    ag.add_argument("--identity", metavar="KEY", default=None,
                    help="SSH identity file for --ssh.")
    ag.add_argument("--cmd-timeout", type=float, default=20.0, metavar="S",
                    help="Per-command capture timeout (default 20s).")
    ag.add_argument("--settle", type=float, default=0.4, metavar="S",
                    help="Stop a capture after S seconds of silence (default 0.4).")
    ag.add_argument("--no-prompt", action="store_true",
                    help="Do not stop at a shell prompt (use timeout/settle only; e.g. for reboot).")
    return p


def _switch_transport(transport, new_transport, transport_ref, log, cwd=None):
    """Runtime :uart / :telnet: connect *new_transport* first and close the current one only
    once that worked. Returns the transport to use from now on. Given *cwd* (Telnet), the
    TAB-completion listing is refreshed for it."""
    if not connect_transport(new_transport, log):
        new_transport.close()
        print(col("keeping current connection", "yel"))
        return transport
    transport.close()
    transport_ref[0] = new_transport
    banner(new_transport, log)
    try:
        initial = new_transport.recv_until(timeout=2.0)
        show(initial, log)
        if cwd is not None:
            refresh_dir(new_transport, cwd)
    except Exception:
        pass
    return new_transport


def print_local_help():
    """The vf320sh part of `help`; the device's own help follows it."""
    print(col("\n=== Local Commands (vf320sh) ===", "cyan"))
    print("  :uart [port] [baud]  - Switch to UART")
    print("  :telnet [host] [port]- Switch to Telnet/WiFi")
    print("  :raw                 - Raw passthrough terminal (Ctrl-] returns)")
    print("  :status              - Show connection status")
    print("  :log                 - Show log file path")
    print("  push [file]          - OTA flash firmware (Telnet only)")
    print("  mon                  - Stream key events (Ctrl-C to stop)")
    print("  q / quit / :exit     - Exit terminal")
    print(col("\n=== Device Firmware Commands ===", "cyan"))


def print_status(transport, log, t_start):
    up = int(time.time() - t_start)
    m, s = divmod(up, 60)
    print(col(f"  transport: {transport.name}", "cyan"))
    print(col(f"  target:    {transport.label()}", "cyan"))
    print(col(f"  session:   {m}m {s}s", "dim"))
    print(col(f"  log:       {log.path}", "dim"))


def with_cwd(line, cwd):
    """The device shell has no cwd of its own: a bare `ls`, and `ls`/`cat` of a relative
    path, are rewritten against the terminal's cwd."""
    parts = line.split(None, 1)
    if parts[0] == "ls" and len(parts) == 1:
        return "ls " + cwd
    if parts[0] in ("cat", "ls") and len(parts) == 2 \
            and not parts[1].startswith("/") \
            and not parts[1].startswith("-"):
        return parts[0] + " " + posixpath.normpath(posixpath.join(cwd, parts[1]))
    return line


def interactive_session(transport, args, log):
    """The line-mode terminal (prompt_toolkit): runtime commands, transport switching, and a
    background reader for unsolicited device output. Closes the transport when it ends."""
    global bg_run

    # --- prompt_toolkit setup ---
    if PromptSession is None:
        transport.close()
        print(col("The interactive terminal needs the Python package prompt_toolkit "
                  "(batch mode does not: --exec, --stdin, --listen, ...).", "red"))
        sys.exit(1)
    session = PromptSession(history=FileHistory(_HIST), completer=Vf320Completer())
    transport_ref = [transport]
    t_bg = threading.Thread(target=bg_monitor, args=(transport_ref, log), daemon=True)
    t_bg.start()

    # --- TUI banner ---
    banner(transport, log)

    cwd = "/"
    t_start = time.time()

    try:
        # read initial banner from device and force prompt
        bg_pause.set()
        try:
            transport.send(b"\n")
            initial = transport.recv_until(timeout=1.0)
            show(initial, log)
        except Exception:
            pass
        bg_pause.clear()

        # populate directory cache for tab completion
        if transport.name == "telnet":
            try:
                refresh_dir(transport, cwd)
            except Exception:
                pass

        if args.raw:
            bg_pause.set()
            try:
                raw_passthrough(transport, log)
            finally:
                bg_pause.clear()

        # --- main REPL ---
        while True:
            try:
                with patch_stdout():
                    line = session.prompt(ANSI(make_prompt(transport, cwd)))
            except (EOFError, KeyboardInterrupt):
                print()
                break

            line = line.strip()
            if not line:
                continue

            log.cmd(line)

            # ── exit ──
            if line in ("q", "quit", ":exit"):
                break

            # ── runtime transport switching ──
            if line.startswith(":uart"):
                parts = line.split()
                port = parts[1] if len(parts) > 1 else DEF_DEV
                try:
                    baud = int(parts[2]) if len(parts) > 2 else args.baud
                except ValueError:
                    print(col(f"bad baud rate {parts[2]!r}; use ':uart [PORT [BAUD]]'", "yel"))
                    continue
                transport = _switch_transport(transport, UartTransport(port, baud),
                                              transport_ref, log)
                continue

            if line.startswith(":telnet"):
                parts = line.split()
                host = parts[1] if len(parts) > 1 else (args.host or detect_device_ip())
                if not host:
                    print(col("VF320 not in ARP; use ':telnet <host>' explicitly", "yel"))
                    continue
                try:
                    port = int(parts[2]) if len(parts) > 2 else args.port
                except ValueError:
                    print(col(f"bad port {parts[2]!r}; use ':telnet [HOST [PORT]]'", "yel"))
                    continue
                transport = _switch_transport(transport, TelnetTransport(host, port),
                                              transport_ref, log, cwd=cwd)
                continue

            if line == ":status":
                print_status(transport, log, t_start)
                continue

            if line == ":log":
                print(col(log.path, "dim"))
                continue

            if line == ":raw":
                bg_pause.set()
                try:
                    raw_passthrough(transport, log)
                finally:
                    bg_pause.clear()
                continue

            # ── device commands ──
            if line == "help":
                print_local_help()
                # Fall through to send 'help' to the device natively

            if line == "pwd":
                print(cwd)
                continue

            if line == "cd" or line.startswith("cd "):
                arg = line[2:].strip() or "/"
                cwd = posixpath.normpath(
                    arg if arg.startswith("/") else posixpath.join(cwd, arg)
                )
                if transport.name == "telnet":
                    try:
                        refresh_dir(transport, cwd)
                    except Disconnected:
                        raise
                    except Exception:
                        pass
                continue

            if line.startswith("push"):
                do_push(transport, line[4:].strip(), log)
                if transport.name == "telnet":
                    try:
                        refresh_dir(transport, cwd)
                    except Exception:
                        pass
                continue

            if line == "mon":
                do_mon(transport, log)
                continue

            # ── generic send ──
            line = with_cwd(line, cwd)
            bg_pause.set()
            try:
                with transport_lock:
                    transport.send(line.encode() + b"\n")
                show(transport.recv_until(), log)
            finally:
                bg_pause.clear()

    except Disconnected:
        msg = "\n** device disconnected (rebooted / link dropped) **"
        print(col(msg, "red"))
        log.err(msg.strip())
    except (BrokenPipeError, OSError) as e:
        msg = f"\n** connection lost: {e} **"
        print(col(msg, "red"))
        log.err(msg.strip())
    finally:
        bg_run = False
        transport.close()



def _dlna_query(p, args):
    """--dlna-discover: print the renderer's description URL; a query on its own."""
    if any((args.discover, args.interface, args.uart is not None, args.host, args.raw,
            args.http_get, args.exec, args.stdin, args.listen is not None, args.reset,
            args.tx_hex, args.put_file, args.remote_path, args.boot_os, args.ssh,
            args.fota, args.fota_status, args.no_reboot, args.follow_reenumeration)):
        p.error("--dlna-discover is a standalone query")
    try:
        description_url = discover_media_renderer(args.dlna_discover)
    except OSError as exc:
        p.exit(1, f"DLNA discovery: {exc}\n")
    if not description_url:
        p.exit(1, "DLNA renderer did not answer on this LAN. Open DLNA video on the projector.\n")
    print(description_url)


def _check_follow_and_exec(p, args):
    """--follow-reenumeration is passive only; --exec refuses the retired loud diagnostics."""
    if args.follow_reenumeration:
        if args.uart is None or args.listen is None:
            p.error('--follow-reenumeration requires --uart and --listen SECS')
        if not 0 < args.listen < float('inf'):
            p.error('--follow-reenumeration requires a positive finite listen duration')
        if any((args.exec, args.stdin, args.reset, args.tx_hex, args.put_file,
                args.remote_path, args.boot_os, args.ssh, args.no_reboot,
                args.raw, args.http_get, args.host, args.discover)):
            p.error('--follow-reenumeration is passive-only; omit reset, TX and other device actions')
    try:
        for command in args.exec or []:
            _check_agent_command(command)
    except ValueError as exc:
        p.error(str(exc))


def _discover_query(p, args):
    """--discover: print the projector's address found by its MAC on one interface."""
    if not args.interface:
        p.error("--discover requires --interface IFACE")
    if any((args.uart is not None, args.host, args.raw, args.http_get, args.exec,
            args.stdin, args.listen is not None, args.reset, args.tx_hex,
            args.put_file, args.remote_path, args.boot_os, args.ssh, args.no_reboot)):
        p.error("--discover cannot be combined with device actions")
    try:
        host = discover_device_ip(args.interface)
    except (OSError, ValueError, RuntimeError) as exc:
        p.exit(1, f"vf320sh discovery: {exc}\n")
    if not host:
        p.exit(1, f"vf320sh discovery: MAC {configured_mac()} not found on {args.interface}\n")
    print(host)


def _check_action_flags(p, args):
    """Which transport each action needs, and which actions exclude each other."""
    if bool(args.put_file) != bool(args.remote_path):
        p.error("--put-file and --remote-path must be supplied together")
    if args.put_file and args.uart is not None:
        p.error("--put-file uses the HCRTOS Telnet transport; omit --uart")
    if args.boot_os and args.uart is not None:
        p.error("--boot-os needs Telnet (HCRTOS) or --ssh (Linux), not --uart")
    if (args.fota or args.fota_status) and not args.ssh:
        p.error("--fota/--fota-status need --ssh HOST (the projector running Linux)")
    if sum(map(bool, (args.fota, args.fota_status, args.boot_os))) > 1:
        p.error("--fota, --fota-status and --boot-os are separate actions")
    if (args.ssh or args.no_reboot) and not (args.boot_os or args.fota or args.fota_status):
        p.error("--ssh/--no-reboot are only used with --boot-os or --fota")


def _linux_action(p, log, label, action):
    """Run one SSH action on the projector's Linux side; print its output, or exit 1 with the
    remote output in the message."""
    try:
        out = action()
    except (ValueError, RemoteTransferError, RemoteCommandError) as exc:
        detail = getattr(exc, "stdout", b"") or b""
        log.err(f"{exc} {detail.decode('utf-8', 'replace')}")
        p.exit(1, f"vf320sh {label}: {exc}\n{detail.decode('utf-8', 'replace')}")
    sys.stdout.write(out)
    log.recv(out)


def main():
    global _NO_COLOR

    p = build_parser()
    args = p.parse_args()
    if args.dlna_discover:
        _dlna_query(p, args)
        return
    _check_follow_and_exec(p, args)
    if args.interface and not args.discover:
        p.error("--interface is only used with --discover")
    if args.discover:
        _discover_query(p, args)
        return
    _check_action_flags(p, args)

    _NO_COLOR = args.no_color or not sys.stdout.isatty()

    # --- session log (always on) ---
    log = SessionLog(path=args.log)
    log.info(f"argv: {sys.argv}")
    atexit.register(log.close)

    if args.http_get:
        if not args.host or args.uart is not None:
            p.error('--http-get requires an explicit --host and no --uart')
        try:
            data = http_request(args.host, args.http_get, port=args.http_port,
                                timeout=args.cmd_timeout)
            # Factory settings can contain Wi-Fi/device passwords; omit from logs.
            value = json.loads(data)
            text = json.dumps(redact_settings(value), ensure_ascii=False, indent=2)
            print(text)
            log.recv(text)
            return
        except (OSError, ValueError, http.client.HTTPException) as exc:
            log.err(str(exc))
            p.exit(1, f'vf320sh HTTP: {exc}\n')

    if args.fota:
        _linux_action(p, log, "fota", lambda: linux_stage_fota(
            args.ssh, args.fota, reboot=not args.no_reboot, identity=args.identity))
        return
    if args.fota_status:
        _linux_action(p, log, "fota", lambda: linux_fota_status(args.ssh, identity=args.identity))
        return

    if args.boot_os and args.ssh:
        _linux_action(p, log, "boot-os", lambda: linux_select_boot(
            args.ssh, args.boot_os, reboot=not args.no_reboot,
            identity=args.identity, timeout=max(args.cmd_timeout, 60.0)))
        return

    # --- pick initial transport ---
    if args.uart is not None:
        transport = UartTransport(args.uart, args.baud)
    else:
        host = args.host or detect_device_ip()
        if not host:
            print(col("VF320 address unavailable. Set VF320_MAC, pass --host <address>, or use --uart.", "red"))
            sys.exit(1)
        if not args.host:
            print(col("auto-detected VF320 at %s (MAC %s)" % (host, configured_mac()), "dim"))
        transport = TelnetTransport(host, args.port)

    # --- connect ---
    if not connect_transport(transport, log):
        # if telnet failed, hint about UART
        if transport.name == "telnet":
            print(col("hint: try --uart for serial connection", "dim"))
        sys.exit(1)

    # --- agent / batch mode: non-interactive, skip the TUI entirely ---
    if (args.exec or args.stdin or args.listen is not None or args.reset or
            args.tx_hex or args.put_file or args.boot_os):
        rc = 0
        try:
            rc = run_agent_batch(transport, args, log)
        except Disconnected:
            sys.stderr.write(">>> [vf320sh] device disconnected during batch\n")
            rc = 2
        except KeyboardInterrupt:
            rc = 130
        except ValueError as exc:
            sys.stderr.write(f"vf320sh batch: {exc}\n")
            rc = 2
        except (RemoteTransferError, RemoteCommandError, OSError) as exc:
            log.err(str(exc))
            sys.stderr.write(f"vf320sh batch: {exc}\n")
            rc = 1
        finally:
            transport.close()
        sys.exit(rc)

    interactive_session(transport, args, log)


if __name__ == "__main__":
    main()
