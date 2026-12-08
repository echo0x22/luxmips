#!/usr/bin/env python3
"""luxspd: install dist/ onto the projector over SSH (the repository's SSH transport).
Only /usr/local/bin/luxspd*, /usr/share/games/luxspd/ and /usr/share/luxmips/apps/spd.app.
usage: VF320_HOST=ip deploy.py [--bin-only] [--part SUBDIR ...]
  --part: replace only these directories of /usr/share/games/luxspd (e.g. splashes)"""
import os, subprocess, sys, tarfile, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(HERE + "/../../../..")
sys.path.insert(0, ROOT + "/scripts")
import vf320sh
H = os.environ["VF320_HOST"]

def ssh(cmd, t=120):
    return vf320sh._ssh_retry(vf320sh.ssh_checked_command, H, cmd, timeout=t, attempts=6).stdout

def put(local, remote):
    vf320sh._ssh_retry(vf320sh.ssh_verified_put_file, H, local, remote, timeout=600, attempts=6)

dist = HERE + "/../dist/usr"
bin_only = "--bin-only" in sys.argv
parts = [sys.argv[i + 1] for i, a in enumerate(sys.argv[:-1]) if a == "--part"]
put(dist + "/local/bin/luxspd-bin", "/usr/local/bin/luxspd-bin")
put(dist + "/local/bin/luxspd", "/usr/local/bin/luxspd")
ssh("chmod 755 /usr/local/bin/luxspd-bin /usr/local/bin/luxspd")
for part in parts:
    with tempfile.TemporaryDirectory() as d:
        t = d + "/luxspd-part.tar"
        with tarfile.open(t, "w") as tf:
            tf.add(dist + "/share/games/luxspd/" + part, arcname=part)
        put(t, "/tmp/luxspd-part.tar")
    ssh("cd /usr/share/games/luxspd && rm -rf '{p}.new' && mkdir '{p}.new' && tar xf /tmp/luxspd-part.tar -C '{p}.new' && "
        "rm -f /tmp/luxspd-part.tar && rm -rf '{p}' && mv '{p}.new/{p}' '{p}' && rm -rf '{p}.new'".format(p=part), 300)
if not bin_only and not parts:
    put(dist + "/share/luxmips/apps/spd.app", "/usr/share/luxmips/apps/spd.app")
    with tempfile.TemporaryDirectory() as d:
        t = d + "/luxspd-share.tar"
        with tarfile.open(t, "w") as tf:
            tf.add(dist + "/share/games/luxspd", arcname="luxspd")
        put(t, "/tmp/luxspd-share.tar")
    ssh("rm -rf /usr/share/games/luxspd.new && mkdir -p /usr/share/games/luxspd.new && "
        "tar xf /tmp/luxspd-share.tar -C /usr/share/games/luxspd.new && rm -f /tmp/luxspd-share.tar && "
        "rm -rf /usr/share/games/luxspd && mv /usr/share/games/luxspd.new/luxspd /usr/share/games/luxspd && "
        "rmdir /usr/share/games/luxspd.new && du -sh /usr/share/games/luxspd", 600)
print(ssh("ls -l /usr/local/bin/luxspd* /usr/share/luxmips/apps/spd.app; du -sh /usr/share/games/luxspd"))
