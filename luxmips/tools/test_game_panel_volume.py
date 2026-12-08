"""Run the four built MIPS games' volume handlers against a private volume file.

Requires their normal make outputs (including link symbols), QEMU user-static,
Bubblewrap and the repo's cross-GDB. No input, mixer or framebuffer is mounted.
"""
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile
import time


WORK = Path(__file__).resolve().parents[2]
GDB = WORK / "clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-gdb"
GAMES = ("luxspd", "luxcube", "luxdoom", "luxanti")
# Linux key codes for Doom; the other games share the RK_* enum ordering.
DOOM_KEYS = dict(left=105, right=106, ok=0x160, down=114, up=115, mute=113)
REMOTE_KEYS = dict(left=2, right=3, ok=4, down=9, up=10, mute=11)


def check_game(game, tmp):
    base = WORK / "luxmips/src" / game
    binary = base / game
    doom = game == "luxdoom"
    symbols = binary if doom else base / "build/mips" / (game + ".unstripped")
    names = {}
    for line in subprocess.check_output(["nm", "-n", symbols], text=True).splitlines():
        parts = line.split()
        if len(parts) == 3:
            names[parts[2]] = int(parts[0], 16)

    def address(name):
        # Internal C++ symbols in Luanti have local Itanium names.
        if game == "luxanti" and name not in names:
            name = "_ZL" + str(len(name)) + name + ("iij" if name == "remote_event" else "")
        return hex(names[name])

    state = tmp / "volume"
    sock = tmp / "gdb.sock"
    peak = tmp / "peak"
    peak.touch()
    commands = ["set confirm off", "set pagination off", f"target remote {sock}",
                f"break *{address('main')}", "continue"]

    def local(name, value):
        commands.append(f"set {{int}}{address(name)} = {value}")

    def persisted(level, muted):
        commands.append(f"python state.write_text('{level} {muted}\\n')")

    def press(key, value=1):
        if doom:
            commands.append(f"call ((void (*)(unsigned)){address('panel_key')})({DOOM_KEYS[key]})")
        else:
            commands.append(f"call ((void (*)(int,int,unsigned)){address('remote_event')})"
                            f"({REMOTE_KEYS[key]},{value},1000)")

    def expect(level, muted, saved=None):
        pair = saved or (level, muted)
        commands.append(f"python assert state.read_text().split() == ['{pair[0]}', '{pair[1]}'], state.read_text()")
        for name, value in (("vol_level", level), ("vol_muted", muted)):
            commands.append(f"python assert int(gdb.parse_and_eval('*(int*){address(name)}')) == {value}")

    commands.extend(["python from pathlib import Path", f"python state = Path({str(state)!r})"])
    local("panel_open", 1)
    local("panel_sel", 0)
    local("vol_level", 15)
    local("vol_muted", 0)
    # The physical VOL- keys belong to LuxMenu. These are its three completed writes.
    for level in (14, 13, 12):
        persisted(level, 0)
    press("left")
    expect(11, 0)
    persisted(21, 1)
    press("mute")
    expect(21, 0)
    persisted(8, 0)
    press("ok")
    expect(8, 1)
    persisted(6, 1)
    press("right")
    expect(7, 0)
    local("panel_sel", 3 if game == "luxcube" else 1)  # Resume
    press("left")
    expect(7, 0)
    persisted(0, 1)
    press("down")
    expect(0, 0)
    persisted(30, 1)
    press("up")
    expect(30, 0)
    if not doom:
        # A stand-in changes only its own display; repeated keys accumulate there.
        local({"luxspd": "ls_standin", "luxcube": "lc_standin", "luxanti": "la_standin"}[game], 1)
        local("panel_sel", 0)
        persisted(4, 1)
        press("left")
        press("left", 2)
        press("mute")
        press("mute", 2)
        expect(28, 1, saved=(4, 1))
    commands.append("kill")
    script = tmp / "commands.gdb"
    script.write_text("\n".join(commands) + "\n")
    guest = ["bwrap", "--unshare-all", "--die-with-parent",
             "--ro-bind", shutil.which("qemu-mipsel-static"), "/qemu",
             "--ro-bind", binary, "/game", "--bind", tmp, "/test",
             "--bind", tmp, "/var/lib/luxmips", "--bind", peak, "/sys/module/snd_vf320/parameters/peak",
             "/qemu", "-cpu", "74Kf", "-g", "/test/gdb.sock", "/game"]
    with subprocess.Popen(guest) as proc:
        try:
            until = time.monotonic() + 10
            while not sock.is_socket():
                if proc.poll() is not None or time.monotonic() > until:
                    raise RuntimeError(f"{game}: QEMU failed to open the private debug socket")
                time.sleep(.02)
            result = subprocess.run([GDB, "-nx", "-batch", symbols, "-x", script],
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=30)
            if result.returncode:
                raise RuntimeError(result.stdout)
        finally:
            if proc.poll() is None:
                proc.kill()
    print(f"PASS {game}  {hashlib.sha256(binary.read_bytes()).hexdigest()}", flush=True)


if __name__ == "__main__":
    for game in GAMES:
        with tempfile.TemporaryDirectory(prefix="game-vol-") as directory:
            check_game(game, Path(directory))
