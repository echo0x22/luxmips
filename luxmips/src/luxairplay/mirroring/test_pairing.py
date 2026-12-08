"""Run in an isolated netns with the project's test-net.sh, pyatv and zeroconf.

Argument list is the receiver command, optionally prefixed with qemu-mipsel -cpu
74Kf. LUXMIRROR_RENDERER must point to its sibling executable. No media keys,
PINs, client identifiers, public keys, or network packet bodies are logged.
"""
import asyncio
import os
import plistlib
import secrets
import stat
import sys
import tempfile
from pathlib import Path

from pyatv.exceptions import HttpError
from pyatv.protocols.airplay.auth import AuthenticationType, pair_setup, pair_verify
from pyatv.protocols.airplay.srp import new_credentials
from pyatv.support.http import http_connect
from zeroconf import IPVersion, Zeroconf

ADDRESS = "192.0.2.10"
NAME = "LuxMIPS Screen Mirroring"
PLIST = "application/x-apple-binary-plist"
COUNTERS = set("""pin_start pin_challenge pin_proof_ok pin_setup_ok pin_failed trust_hit
trust_miss verify_failed verify_ok setup_request setup_denied setup_reply timing_setup
mirror_listening record closed busy other_pair_transport""".split())


def fields(file):
    assert stat.S_IMODE(file.stat().st_mode) == 0o600
    return dict(line.split("=", 1) for line in file.read_text().splitlines())


def discover():
    service = "_airplay._tcp.local."
    with Zeroconf(interfaces=[ADDRESS], ip_version=IPVersion.V4Only) as dns:
        ap = dns.get_service_info(service, NAME + "." + service, timeout=6000)
        assert ap and ADDRESS in ap.parsed_addresses()
        props = ap.properties
        mac = props[b"deviceid"].decode()
        addr = bytes.fromhex(mac.replace(":", ""))
        physical = bytes.fromhex(Path("/sys/class/net/wlan0/address").read_text().strip().replace(":", ""))
        assert addr != physical and addr[0] & 3 == 2
        service = "_raop._tcp.local."
        companion = dns.get_service_info(service, addr.hex().upper() + "@" + NAME + "." + service, timeout=6000)
        assert companion and ADDRESS in companion.parsed_addresses()
        assert companion.port == ap.port == 7100 and companion.server == ap.server
        other = companion.properties
        assert props[b"pk"] == other[b"pk"] and len(props[b"pk"]) == 64
        assert props[b"features"] == other[b"ft"]
        assert props[b"pw"] == other[b"pw"] == b"true" and other[b"sf"] == b"0x8c"
        mask = int(props[b"features"].split(b",")[0],16)
        assert mask & 128 and mask & 512 and not mask & (1|4|16)
        assert mask & (1 << 21) and not mask & (7 << 18)
        assert other[b"cn"] == b"3"
        return ap.port, mac, bytes.fromhex(props[b"pk"].decode())


class Control:
    def __init__(self, conn):
        self.conn = conn
        self.sequence = 0
        self.after_challenge = None

    async def request(self, method, uri, body=None, headers=None):
        self.sequence += 1
        return await self.conn.send_and_receive(method, uri, protocol="RTSP/1.0",
            headers={**(headers or {}), "CSeq": str(self.sequence)}, body=body, timeout=5)

    async def post(self, path, headers=None, body=None):
        if path == "/pair-setup-pin":
            headers = {**(headers or {}), "Content-Type": PLIST}
        reply = await self.request("POST", path, body, headers)
        if path == "/pair-setup-pin" and self.after_challenge:
            callback, self.after_challenge = self.after_challenge, None
            await callback()
        if path == "/pair-verify":
            if body[0] == 1:
                assert isinstance(reply.body, bytes) and len(reply.body) == 96
            else:
                assert reply.headers.get("Content-Type") == "application/octet-stream"
        return reply


async def rejected(operation):
    try:
        await operation
    except HttpError as error:
        assert error.status_code == 470
    else:
        raise AssertionError("receiver did not reject the request")


async def run():
    with tempfile.TemporaryDirectory(dir=os.getenv("TMPDIR")) as tmp:
        base = Path(tmp)
        state = base / "luxairmirror.state"
        diag = base / "luxairmirror.diag"
        env = dict(os.environ, LUXMIRROR_RUN=tmp, LUXMIRROR_DATA=str(base/"data"), QEMU_CPU="74Kf")
        command = sys.argv[1:]
        group_pin = "0" + f"{secrets.randbelow(1000):03d}" if command[:1] == ["--group"] else None
        if group_pin: command = command[1:]
        assert command and env.get("LUXMIRROR_RENDERER")
        async def start():
            cmd = command
            fds = ()
            if group_pin:
                read_fd, write_fd = os.pipe()
                os.write(write_fd, group_pin.encode() + b"\n")
                os.close(write_fd)
                fds = (read_fd,)
                env["LUXAIR_PIN_FD"] = "3"
                transfer = ("import os, sys; fd=int(sys.argv[1]); os.dup2(fd,3); "
                            "os.set_inheritable(3,True); fd!=3 and os.close(fd); "
                            "os.execvp(sys.argv[2],sys.argv[2:])")
                cmd = [sys.executable, "-c", transfer, str(read_fd), *command]
            try:
                p = await asyncio.create_subprocess_exec(*cmd, env=env, pass_fds=fds,
                        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE)
            finally:
                for fd in fds: os.close(fd)
            for _ in range(200):
                if p.returncode is not None: raise RuntimeError("receiver exited")
                if state.exists() and fields(state)["state"] == "waiting":
                    assert fields(state)["pin"] == (group_pin or "")
                    return p
                await asyncio.sleep(.025)
            raise RuntimeError("discovery did not start")

        async def halt(p):
            if p.returncode is None: p.terminate()
            stdout, stderr = await asyncio.wait_for(p.communicate(), 6)
            assert p.returncode == 0 and not state.exists() and not stdout and not stderr
            assert fields(diag)["running"] == "0"

        def counts():
            got = fields(diag)
            assert set(got) == COUNTERS | {"running", "last", "aac_eld_44100_stereo", "audio_format_rejected",
                "media_session", "ended_session", "end_callback", "end_cause", "owner_close",
                "other_close", "teardown", "mirror_io"}
            assert got["end_callback"] == got["end_cause"] == "none"
            assert got["media_session"] == got["ended_session"] == "0"
            assert got["last"] in COUNTERS|{"start"}
            return {key:int(got[key]) for key in COUNTERS}

        async def connect(port):
            return Control(await http_connect(ADDRESS,port))

        async def pin_start(port):
            control = await connect(port)
            await control.post("/pair-pin-start")
            s = fields(state)
            assert s["state"] == "asking" and len(s["pin"]) == 4 and s["pin"].isascii() and s["pin"].isdigit()
            if group_pin: assert s["pin"] == group_pin
            return control, s["pin"]

        async def control_session(port, credentials, device, key):
            socket = await connect(port)
            try:
                await pair_verify(credentials, socket).verify_credentials()
                reply = await socket.request("GET", "/info")
                info = plistlib.loads(reply.body)
                assert info["features"] & (1 << 21)
                assert info["initialVolume"] == 0.0
                assert info["audioFormats"] == [
                    {"type":100, "audioInputFormats":0, "audioOutputFormats":0x1000000}]
                assert info["pk"] == key and info["deviceID"].lower() == device.lower()
                assert info["macAddress"].lower() == device.lower()
                # This fixture negotiates an empty set of streams to exercise the
                # RTSP control cycle without synthesizing a media key exchange.
                body = plistlib.dumps({"streams":[]}, fmt=plistlib.FMT_BINARY)
                reply = await socket.request("SETUP", "/stream", body, {"Content-Type":PLIST})
                assert plistlib.loads(reply.body)["streams"] == []
                await socket.request("RECORD","/stream")
                feedback = await connect(port)
                try:
                    await pair_verify(credentials, feedback).verify_credentials()
                    assert (await feedback.request("POST", "/feedback")).code == 200
                    try:
                        await feedback.request("SETUP", "/stream", body, {"Content-Type":PLIST})
                    except HttpError as error:
                        assert error.status_code == 409
                    else:
                        raise AssertionError("feedback socket claimed the active media session")
                finally:
                    feedback.conn.close()
                assert (await socket.request("POST", "/feedback")).code == 200
                for kinds, label in [([96], "teardown_96"), ([110], "teardown_110"),
                                     ([96,110], "teardown_96_110"), ([], "teardown_full")]:
                    request = plistlib.dumps({"streams":[{"type":k} for k in kinds]},fmt=plistlib.FMT_BINARY)
                    reply = await socket.request("TEARDOWN","/stream",request,{"Content-Type":PLIST})
                    if kinds == [96]:
                        assert reply.headers.get("Connection", "").lower() != "close", "audio stop would close the mirror control socket"
                        await socket.request("POST", "/feedback")
                    assert fields(diag)["teardown"] == label
                    assert not (base/"luxairmirror.last-end").exists()
            finally:
                socket.conn.close()

        p = await start()
        try:
            port, device, key = await asyncio.to_thread(discover)
            wrong, digits = await pin_start(port)
            procedure = pair_setup(AuthenticationType.Legacy, wrong)
            await rejected(procedure.finish_pairing("", f"{(int(digits)+1)%10000:04d}", "QA"))
            wrong.conn.close()
            assert not (base/"data"/"clients").exists()
            print("Paired DNS-SD records agree; wrong PIN rejected without enrollment.",flush=True)
            prompt, digits = await pin_start(port)
            setup = await connect(port)
            async def close_prompt():
                prompt.conn.close()
                await asyncio.sleep(.1)
                assert fields(state)["pin"] == digits
            setup.after_challenge = close_prompt
            procedure = pair_setup(AuthenticationType.Legacy, setup)
            credentials = await procedure.finish_pairing("", digits, "QA")
            assert fields(state)["pin"] == (group_pin or "")
            assert (base/"data"/"clients").stat().st_size > 0
            untrusted = await connect(port)
            await rejected(pair_verify(new_credentials(), untrusted).verify_credentials())
            untrusted.conn.close()
            await control_session(port, credentials, device, key)
            setup.conn.close()
            c = counts()
            assert c["pin_proof_ok"] == c["pin_setup_ok"] == c["setup_reply"] == c["record"] == 1
            assert c["verify_ok"] == 2 and c["pin_failed"] == c["trust_miss"] == c["busy"] == 1 and c["setup_denied"] == 0
            print("Prompt and SRP used overlapping sockets. Fresh socket completed signed verify, SETUP, RECORD and TEARDOWN; unknown key rejected.",flush=True)
        finally:
            await halt(p)

        p = await start()
        try:
            port, next_device, next_key = await asyncio.to_thread(discover)
            assert (device,key) == (next_device,next_key)
            await control_session(port, credentials, device, key)
            c = counts()
            assert c["trust_hit"] == c["verify_ok"] == 2 and c["setup_reply"] == c["busy"] == 1
            assert c["pin_start"] == c["pin_setup_ok"] == 0
            print("After restart the same enrolled client passed signed verify and the control session without another PIN.",flush=True)
        finally:
            await halt(p)

asyncio.run(run())
