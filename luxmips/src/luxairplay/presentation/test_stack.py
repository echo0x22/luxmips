#!/usr/bin/env python3
"""Probe real MIPS services across a private veth. No projector interfaces or audio."""
from pathlib import Path
import asyncio, hashlib, os, sys, tempfile, shutil, subprocess, time, signal, plistlib, socket, http.client
from contextlib import closing
from zeroconf import Zeroconf, IPVersion

here=Path(__file__).resolve().parent
os.chdir(here)
sys.path.insert(0,str(here.parent/"video/tests"))
import sender
sender_path=Path(os.environ.get("CLASSIC_SENDER",sender.DEFAULT_CACHE)).resolve()
if "--isolated" not in sys.argv:
    # Fetch and verify the pinned sender while the host network is available.
    sender.client(sender_path)
    # /run is hard-coded by the production audio receiver. Mount it privately
    # before launching any process, even when this script is invoked directly.
    script='mount --make-rprivate / && mount -t tmpfs -o size=8m luxairgroup-test /run && ip link set lo up && exec "$@"'
    os.execvp("unshare",["unshare","-Urnm","sh","-ec",script,"sh",
                         sys.executable,"-u",str(Path(__file__).resolve()),"--isolated",*sys.argv[1:]])
if not any(" /run " in line and " - tmpfs luxairgroup-test " in line for line in Path("/proc/self/mountinfo").read_text().splitlines()):
    sys.exit("private /run required")
sys.path.insert(0,str(here.parent))
import test_discovery as network
def wait(f,t=8):
    end=time.monotonic()+t
    while time.monotonic()<end:
        if f():return
        time.sleep(.03)
    raise AssertionError(f.__code__.co_firstlineno)
def view():
    p=Path("/run/luxairgroup.state")
    return dict(l.split("=",1) for l in p.read_text().splitlines()) if p.exists() else {}


from pyatv.protocols.airplay.auth import AuthenticationType, pair_setup, pair_verify
from pyatv.support.http import http_connect
from pyatv.exceptions import HttpError, ConnectionLostError

class RTSP:
    def __init__(self, conn):
        self.conn=conn
        self.seq=0
    async def post(self,path,headers=None,body=None):
        self.seq+=1
        h=dict(headers or {}, CSeq=str(self.seq))
        if path=="/pair-setup-pin":
            h["Content-Type"]="application/x-apple-binary-plist"
        return await self.conn.send_and_receive("POST",path,headers=h,body=body,protocol="RTSP/1.0",timeout=5)

def mirror_pid():
    st=Path("/run/luxairmirror.lock").stat()
    token=f"{os.major(st.st_dev):02x}:{os.minor(st.st_dev):02x}:{st.st_ino}"
    for line in Path("/proc/locks").read_text().splitlines():
        fields=line.split()
        if fields[5]==token:return int(fields[4])
    raise AssertionError("mirror lock missing")

async def audio_auth(port, password):
    conn=await http_connect(network.HOST,port)
    try:
        opts=dict(protocol="RTSP/1.0",allow_error=True,timeout=4)
        challenge=await conn.send_and_receive("OPTIONS","*",headers={"CSeq":"1"},**opts)
        assert challenge.code==401
        header=req._digest_header("OPTIONS","*",challenge.headers["WWW-Authenticate"],password)
        result=await conn.send_and_receive("OPTIONS","*",headers={"CSeq":"2","Authorization":header},**opts)
        return result.code
    finally:
        conn.close()

async def pin_trial(port, group_pin, rejected_pin):
    original=mirror_pid()
    for attempt in range(3):
        conn=await http_connect(network.HOST,port)
        try:
            rtsp=RTSP(conn)
            auth=pair_setup(AuthenticationType.Legacy,rtsp)
            await auth.start_pairing()
            def active():
                m=dict(l.split("=",1) for l in Path("/run/luxairmirror.state").read_text().splitlines())
                return m["pin"] if m["state"]=="asking" and len(m["pin"])==4 else ""
            wait(lambda: active() and view().get("pin")==active())
            displayed=view()["pin"]
            for sample in range(50):
                assert active()==displayed==view()["pin"]==group_pin,"PIN mismatch before submit"
                await asyncio.sleep(.012)
            if attempt<2:
                try: await auth.finish_pairing("",rejected_pin, "QA")
                except HttpError as e: assert e.status_code==470
                else: raise AssertionError("wrong PIN accepted")
            else:
                credentials=await auth.finish_pairing("",displayed,"QA")
                if "--paired-mirror" in sys.argv:
                    conn.close()
                    await asyncio.sleep(.1)
                    conn=await http_connect(network.HOST,port)
                    rtsp=RTSP(conn)
                await pair_verify(credentials,rtsp).verify_credentials()
                if "--paired-mirror" in sys.argv:
                    print("PASS registration survives a fresh TCP socket for pair-verify",flush=True)
            assert mirror_pid()==original
        finally:
            conn.close()
            await asyncio.sleep(.15)
    print("PASS 3 fresh mirror connections, 150 exact pre-submit PIN comparisons, 2 wrong PINs rejected, displayed PIN accepted and verified; receiver PID unchanged",flush=True)

with tempfile.TemporaryDirectory(dir=here/"build") as work,network.receiver_network() as ns:
    subprocess.run([*ns,"ip","link","delete","decoy0"],check=True)
    subprocess.run([*ns,"ip","route","add","224.0.0.0/4","dev","wlan0"],check=True)
    d=Path(work);lib=d/"lib";lib.mkdir()
    stage=os.environ.get("MIRROR_STAGE")
    shipped=Path(stage)/"usr/local/lib/luxairplay" if stage else here.parent/"mirroring/build"
    for name,source in [
        ("luxairplay",here.parent/"build"),("shairport-sync",here.parent/"build"),
        ("luxairannounce",here.parent/"build"),("luxairvideo",here.parent/"video/build"),
        ("luxairvideo-player",here.parent/"video/build/mips-sim"),
        ("luxairmirror",shipped),
        ("luxairmirror-render",shipped)]:
        shutil.copy2(source/name,lib/name)
    env=dict(os.environ,LUXAIRGROUP_LIB=str(lib),LUXAIRGROUP_SPOOL=str(d/"spool"),
             LUXMIRROR_DATA=str(d/"mirror"),LUXMIRROR_RENDERER=str(lib/"luxairmirror-render"),
             QEMU_CPU="74Kf",LUXPLAY_NULL_AUDIO="1",LXRX_NULL_AUDIO="1")
    req=sender.client(sender_path)
    with open(here/"build/live-stack-services.log","w") as log:
        proc=subprocess.Popen([*ns,here/"build/luxairgroup","--headless"],env=env,stderr=log)
        try:
            wait(lambda: view().get("mirror")=="ready" and len(view().get("pin",""))==4)
            def serv(name,kind):
                info=z.get_service_info(kind,name+"."+kind,timeout=5000)
                assert info and network.HOST in info.parsed_addresses(), name
                print("resolved",name,"port",info.port,flush=True)
                did=info.properties.get(b"deviceid")
                if did:
                    print("deviceid",name,did.decode(),flush=True)
                if name=="LuxMIPS Video":
                    h=http.client.HTTPConnection(network.HOST,info.port,timeout=2)
                    h.request("GET","/server-info")
                    assert plistlib.loads(h.getresponse().read())["deviceid"]==did.decode()=="02:AB:CD:4C:73:71"
                    h.close()
                if name=="LuxMIPS Screen Mirroring":
                    identity=did.decode().upper()
                    assert identity!="02:AB:CD:4C:73:71"
                    if "--paired-mirror" in sys.argv:
                        assert identity!="02:AB:CD:01:23:45"
                        mirror_raop=identity.replace(":","")+"@"+name+"._raop._tcp.local."
                        related=z.get_service_info("_raop._tcp.local.",mirror_raop,timeout=5000)
                        assert related and related.port==info.port and network.HOST in related.parsed_addresses()
                        assert related.properties.get(b"pk") and related.properties[b"pk"]==info.properties[b"pk"]
                        print("PASS mirror RAOP/AirPlay announce same identity, public key and listening port",flush=True)
                return info.port
            code=view()["pin"]
            wrong=f"{(int(code)+1)%10000:04}"
            with Zeroconf(interfaces=[network.CLIENT],ip_version=IPVersion.V4Only) as z:
                raop_id=hashlib.md5(b"LuxMIPS Audio"+bytes.fromhex("02abcd0123450000")).hexdigest()[:12].upper()
                audio=serv(raop_id+"@LuxMIPS Audio","_raop._tcp.local.")
                video=serv("LuxMIPS Video","_airplay._tcp.local.")
                mirror=serv("LuxMIPS Screen Mirroring","_airplay._tcp.local.")
                assert (audio,video,mirror)==(5000,7000,7100)
                assert asyncio.run(audio_auth(audio,wrong))==401
                assert asyncio.run(audio_auth(audio,code))==200
                req.airplay_request.password=wrong
                assert req.airplay_request(network.HOST,video,"GET","/playback-info")[0]==401
                req.airplay_request.password=code
                print("PASS wrong PIN rejected by Shairport and Classic, shared PIN authorized by Shairport",flush=True)
                for port in [audio,mirror]:
                    with closing(socket.create_connection((network.HOST,port),timeout=2)):pass
                with sender.serve_clip(here.parent/"video/build/silent.mp4",network.CLIENT,network.HOST) as (url,fetched):
                    req.play(network.HOST,video,url)
                    wait(lambda: view().get("state")=="ask")
                    proc.send_signal(signal.SIGUSR1)
                    wait(lambda: view().get("state")=="starting")
                    assert not fetched.wait(.2)
                    Path("/run/luxmenu.front").write_text(f"state=app\npid={proc.pid}\n")
                    assert fetched.wait(3)
                    def playing():
                        status,text,_=req.airplay_request(network.HOST,video,"GET","/playback-info")
                        return status==200 and plistlib.loads(text.encode()).get("readyToPlay")
                    wait(playing)
                    wait(lambda:view().get("state")=="waiting")
                    print("PASS real MIPS stack: HTTP Digest, local approval, screen handoff, silent MP4 played to EOF",flush=True)
                asyncio.run(pin_trial(mirror,code,wrong))
                proc.terminate()
                assert proc.wait(timeout=1)==0 and not view()
                proc=subprocess.Popen([*ns,here/"build/luxairgroup","--headless"],env=env,stderr=log)
                wait(lambda: view().get("mirror")=="ready" and view().get("pin")!=code)
                next_code=view()["pin"]
                # A bound socket may precede Shairport's startup DNS probes.
                # Wait for an actual Digest exchange. A wrong result fails at once.
                def audio_reopened():
                    try:
                        status=asyncio.run(audio_auth(audio,code))
                    except (ConnectionError,ConnectionLostError):
                        return False
                    assert status==401, "expired PIN accepted by audio"
                    return True
                wait(audio_reopened)
                assert asyncio.run(audio_auth(audio,next_code))==200
                req.airplay_request.password=code
                assert req.airplay_request(network.HOST,video,"GET","/playback-info")[0]==401
                req.airplay_request.password=next_code
                assert req.airplay_request(network.HOST,video,"GET","/playback-info")[0]==200
                asyncio.run(pin_trial(mirror,next_code,code))
                print("PASS re-entry: expired PIN rejected remotely by all three protocols, fresh PIN accepted by all three",flush=True)
        finally:
            t=time.monotonic()
            proc.terminate();rc=proc.wait(timeout=1.5)
            elapsed=time.monotonic()-t
            print("group exit",rc,"in",round(elapsed,3),"s",flush=True)
            assert rc==0 and elapsed<1 and not Path("/run/luxairgroup.state").exists()
