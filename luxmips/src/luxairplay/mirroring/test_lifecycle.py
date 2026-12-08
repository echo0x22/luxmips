"""Under ../test-net.sh, run with a finished MIPS build and an LXRX_SIM LUXMIRROR_RENDERER."""
import os
from pathlib import Path
import re
import shlex
import signal
import stat
import subprocess
import sys
import tempfile
import time

here = Path(__file__).resolve().parent
engine = Path(sys.argv[1]).resolve() / "obj-engine"
flags = (engine / "uxplay/lib/CMakeFiles/airplay.dir/flags.make").read_text()
ux = Path(re.search(r"^UXPLAY:[^=]+=(.+)$", (engine/"CMakeCache.txt").read_text(), re.M)[1])
link = shlex.split((engine/"CMakeFiles/luxmirror.dir/link.txt").read_text())
link = [word for word in link if not word.startswith("-Wl,--dependency-file=")]
expect = {
    "full": ("reset_rtp_shutdown", "teardown_full", "none"),
    "video": ("reset_rtp_shutdown", "teardown_110", "none"),
    "fin": ("video_flush_owner", "control_peer_fin", "none"),
    "timeout": ("video_flush_owner", "control_idle_timeout", "none"),
    "parse": ("video_flush_owner", "control_parse", "none"),
    "mirror_fin": ("video_flush_owner", "control_peer_fin", "mirror_header_fin"),
    "mirror_payload_fin": ("video_flush_owner", "control_peer_fin", "mirror_payload_fin"),
    "mirror_reset": ("conn_reset_mirror", "mirror_tcp_reset", "mirror_tcp_reset"),
}
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    extra = []
    for var in ("C_INCLUDES", "C_DEFINES", "C_FLAGS"):
        extra += shlex.split(re.search(r"^"+var+r" = (.*)$",flags,re.M)[1])
    idx = link.index("CMakeFiles/luxmirror.dir/receiver.c.o")
    link[idx:idx+3] = [*extra,"-UNDEBUG","-I"+str(ux/"lib"),str(here/"test_lifecycle.c"),"-o",str(root/"test")]
    subprocess.run(link,cwd=engine,check=True)
    frame = subprocess.check_output(["ffmpeg","-v","error","-f","lavfi","-i","testsrc2=s=160x96",
        "-frames:v","1","-c:v","libx264","-tune","zerolatency","-f","h264","pipe:1"])
    for name, expected in expect.items():
        d = root/name
        d.mkdir()
        # Give the fixture the same private group FD contract as the installed receiver.
        r,w = os.pipe()
        os.write(w,b"0123\n")
        os.close(w)
        setup = 'import os,sys; fd=int(sys.argv[1]);os.dup2(fd,3);os.set_inheritable(3,True);fd!=3 and os.close(fd);os.execvp(sys.argv[2],sys.argv[2:])'
        env = dict(os.environ,LUXAIR_PIN_FD="3",LUXMIRROR_RUN=str(d),QEMU_CPU="74Kf")
        with subprocess.Popen([sys.executable,"-c",setup,str(r),"qemu-mipsel","-cpu","74Kf",
                root/"test",d,name],stdin=subprocess.PIPE,pass_fds=(r,),env=env,cwd=d) as p:
            os.close(r)
            p.stdin.write(frame)
            p.stdin.close()
            try:
                for _ in range(250):
                    state = d/"state"
                    if state.exists() and "state=starting\n" in state.read_text():break
                    assert p.poll() is None
                    time.sleep(.01)
                else: raise RuntimeError("no projected session")
                p.send_signal(signal.SIGUSR1)
                assert p.wait(timeout=8) == 0
            finally:
                if p.poll() is None: p.kill()
        receipt = d/"receipt"
        assert stat.S_IMODE(receipt.stat().st_mode)==0o600
        fields = dict(row.split("=",1) for row in receipt.read_text().splitlines())
        actual = tuple(fields[k] for k in ("end_callback","end_cause","mirror_io"))
        assert actual == expected, (name,actual)
        assert fields["ended_session"] == "1"
        print("PASS",name,*actual,flush=True)
