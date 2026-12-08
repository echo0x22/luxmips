#!/usr/bin/env python3
"""Install LuxTerm on the projector over SSH (through scripts/vf320sh.py: verified uploads,
atomic renames). Restarts luxtermd; adds the guarded line to /etc/profile once.
Usage: VF320_HOST=luxmips.local install/deploy.py [--no-profile] [--no-restart]"""
import os, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(SRC, "../../../scripts"))
import vf320sh as v  # noqa: E402

H = os.environ.get("VF320_HOST", "luxmips.local")
HOOK = ("# LuxTerm: mirror interactive SSH logins on the wall (off: touch /etc/luxterm.disable)\n"
        "[ -r /usr/share/luxterm/login.sh ] && . /usr/share/luxterm/login.sh\n")

def sh(cmd, t=60):
    return v._ssh_retry(v.ssh_checked_command, H, cmd, timeout=t, attempts=6).stdout.decode()

def put(local, remote, mode):
    v._ssh_retry(v.ssh_verified_put_file, H, local, remote, timeout=300, attempts=6)
    sh("chmod %s %s" % (mode, remote))
    name = os.path.relpath(local, SRC) if local.startswith(SRC) else "(edited copy)"
    print("  %-34s -> %s" % (name, remote))

def main():
    games = sh("pidof luxcube luxdoom luxplay luxpad luxterm luxanti luxspd luxcube-test || true").strip()
    if games:
        sys.exit("a game is running (%s): someone is playing, not now" % games)
    sh("mkdir -p /usr/share/luxterm")
    for f in ("luxtermd", "luxterm", "luxterm-relay"):
        put(os.path.join(SRC, f), "/usr/local/bin/" + f, "755")
    put(os.path.join(SRC, "luxterm.dat"), "/usr/share/luxterm/luxterm.dat", "644")
    sh("mkdir -p /usr/share/luxmips/lang/luxterm")         # the words on the wall, every language (luxi18n.h)
    for f in sorted(os.listdir(os.path.join(SRC, "lang"))):
        if f.endswith(".lang"):
            put(os.path.join(SRC, "lang", f), "/usr/share/luxmips/lang/luxterm/" + f, "644")
    put(os.path.join(HERE, "login.sh"), "/usr/share/luxterm/login.sh", "644")
    put(os.path.join(HERE, "58-luxterm.sh"), "/etc/lux.d/58-luxterm.sh", "755")
    put(os.path.join(HERE, "terminal.app"), "/usr/share/luxmips/apps/terminal.app", "644")
    print(sh("sh -n /usr/share/luxterm/login.sh && sh -n /etc/lux.d/58-luxterm.sh && echo '  scripts parse'").rstrip())
    if "--no-restart" not in sys.argv:
        print(sh("p=$(pidof luxtermd); [ -n \"$p\" ] && kill $p; i=0; while pidof luxtermd >/dev/null && [ $i -lt 30 ]; do sleep 0.1; i=$((i+1)); done; "
                 "/etc/lux.d/58-luxterm.sh; sleep 1; pidof luxtermd && tail -2 /run/luxterm.log").rstrip())
    if "--no-profile" not in sys.argv:
        prof = sh("cat /etc/profile")
        if "luxterm/login.sh" in prof:
            print("  /etc/profile already has the hook")
        else:
            anchor = "# show the badge on interactive logins"
            new = prof.replace(anchor, HOOK + "\n" + anchor, 1) if anchor in prof else prof.rstrip("\n") + "\n\n" + HOOK
            with tempfile.NamedTemporaryFile("w", delete=False, suffix=".profile") as f:
                f.write(new)
            keep = os.path.normpath(os.path.join(SRC, "../../../scratchpad/luxterm-test/etc-profile.before-luxterm"))
            os.makedirs(os.path.dirname(keep), exist_ok=True)
            open(keep, "w").write(prof)
            print("  previous /etc/profile kept on this laptop:", keep)
            put(f.name, "/etc/profile", "644")
            os.unlink(f.name)
            print(sh("sh -n /etc/profile && echo '  /etc/profile parses'").rstrip())

if __name__ == "__main__":
    main()
