#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Games > Luanti and its store in the simulation (DESIGN-content.md 17.3), on x86 and, with --mips,
the simulation built for MIPS under qemu. A stand-in luxcdb (a shell script) answers from canned
TSV files and logs every command and job; scripted keys walk the category, the New-world box,
the store, Details, an install, Downloads and the launch of a world.
usage: test_luanti.py OUTDIR [--mips]"""
import os, shutil, struct, subprocess, sys, tempfile
from pathlib import Path

src = Path(__file__).resolve().parents[1]
work = Path(sys.argv[1]).resolve()
work.mkdir(parents=True, exist_ok=True)
fails = []


def check(cond, what):
    if not cond:
        fails.append(what)
        print("FAIL", what)


STUB = r"""#!/bin/sh
# luxcdb stand-in for the LuxMenu simulation
root=${0%/usr/local/bin/luxcdb}
c=$root/root/.local/share/luxanti/cache/luxcdb
echo "$*" >> "$root/luxcdb.log"
case "$1" in
scan)	# what luxcdb scan finds: the canned files (none when $root/scan-fails exists)
	[ -e "$root/scan-fails" ] && exit 1
	mkdir -p "$c"
	cp "$root/canned/installed.tsv" "$root/canned/worlds.tsv" "$c/" 2>/dev/null
	exit 0 ;;
serve)
	for j in "$root"/run/luxcdb/queue/*.job; do
		[ -f "$j" ] || continue
		n=${j##*/}
		{ cat "$j"; echo --; } >> "$root/luxcdb.jobs"
		op=$(sed -n 's/^op=//p' "$j"); key=$(sed -n 's/^key=//p' "$j")
		mkdir -p "$root/run/luxcdb/done"
		if [ "$op" = install ] && [ "$key" = Tester/slow ] && [ -e "$root/fail-http" ]; then
			echo "err http server answered 503" > "$root/run/luxcdb/done/$n"
		elif [ "$op" = install ] && [ "$key" = Tester/slow ]; then
			echo "err net No connection" > "$root/run/luxcdb/done/$n"
		else
			if [ "$op" = install ]; then
				name=${key#*/}
				printf 'game\t%s\t%s\t%s\t101\t\t0\t%s\tA\tsinglenode\tsurvival\n' "$key" "$name" "$name game" "$name" >> "$c/installed.tsv"
			fi
			echo ok > "$root/run/luxcdb/done/$n"
		fi
		rm -f "$j"
	done ;;
world)
	case "$2" in
	new)
		shift 2; game=; title=
		while [ $# -gt 1 ]; do case "$1" in --game) game=$2;; --title) title=$2;; esac; shift 2; done
		f=$(echo "$title" | tr 'A-Z ' 'a-z_' | tr -cd 'a-z0-9_')
		printf '%s\t%s\t%s\t%s\t%s\t1\tA\tsurvival\tsinglenode\t0\n' "$f" "$title" "$game" "$game game" "Tester/$game" >> "$c/worlds.tsv"
		echo "$f" ;;
	rename|delete) ;;
	esac ;;
esac
exit 0
"""

TSV = "#luxcdb-tsv 1 "


def argb(path, w, h):
    with open(path, "wb") as f:
        f.write(b"LXA1" + struct.pack("<III", w, h, 0))
        f.write(b"".join(struct.pack("<I", 0xFF000000 | ((x * 3) & 255) << 16 | ((y * 5) & 255) << 8 | 0x60)
                         for y in range(h) for x in range(w)))


def make_root(root, mode=""):
    subprocess.run(["sh", src / "sim/mkroot.sh", root], check=True, stdout=subprocess.DEVNULL)
    b = root / "usr/local/bin"
    (b / "luxanti").write_text("#!/bin/sh\nexit 0\n")
    (b / "luxcdb").write_text(STUB)
    os.chmod(b / "luxanti", 0o755)
    os.chmod(b / "luxcdb", 0o755)
    (root / "usr/share/luxmips/apps/luanti.app").write_text(
        "Name=Luanti\nExec=/usr/local/bin/luxanti-run\nCategory=Games\nRemote=yes\nLeave=hold-menu\nNeeds=/usr/local/bin/luxanti\n")
    (b / "luxanti-run").write_text("#!/bin/sh\nexit 0\n")
    os.chmod(b / "luxanti-run", 0o755)
    c = root / "root/.local/share/luxanti/cache/luxcdb"
    (c / "thumb").mkdir(parents=True)
    (c / "info").mkdir()
    (c / "desc").mkdir()
    games = [
        ("Tester/tutorial", "Tutorial", "Wuzzy", "Learn how to play.", 28723, 28723, "A", "-1.4", "6.0", "singlenode", "", "", "Learn the basics", "", 1),
        ("Tester/backcountry", "Backcountry", "maccam", "A survival game.", 39839, 39839, "A", "-1.6", "2.2", "v7", "", "beta", "", "", 0),
        ("Tester/slow", "Slow Game", "someone", "Always fails to download.", 5, 5, "A", "-1.0", "1.0", "", "", "", "", "", 0),
        ("Tester/nodecore", "NodeCore", "Warr1024", "Discover and invent.", 39685, 39685, "B", "+8.3", "1.4", "v6", "", "cpu", "Server CPU", "", 0),
        ("Tester/unknown", "Unknown Game", "x", "Not in the catalogue.", 7, 0, "?", "", "", "", "", "", "", "", 0),
        ("Tester/mineclonia", "Mineclonia", "ryvnf", "Survival sandbox.", 39595, 39595, "C", "+193.7", "30.4", "v7", "cap256", "", "", "", 0),
        ("Tester/subway", "Subway Miner", "AFCM", "Crashes.", 24722, 24722, "X", "", "12.2", "", "", "", "Crashes on 5.18", "", 0),
        ("Luanti/minetest_game", "Minetest Game", "Luanti", "Built in.", 38214, 0, "I", "", "", "", "", "", "Built in", "", 0),
    ]
    (c / "games.tsv").write_text(TSV + "key\ttitle\tauthor\tdescription\tlive\tpinned\tclass\tdelta_mb\tzip_mb\tmapgen\tfixes\tflags\tnote\tinstalled\tthumb\n" +
                                 "".join("\t".join(str(x) for x in g) + "\n" for g in games))
    (c / "installed.tsv").write_text(TSV + "type\tkey\tfolder\ttitle\trelease\tfixes\tbroken\tgameid\tclass\tmapgens\tmodes\n" +
                                     "builtin\tLuanti/minetest_game\tminetest_lite\tMinetest Game (lite)\t\t\t0\tminetest_lite\tI\t\tboth\n" +
                                     "game\tTester/backcountry\tbackcountry\tBackcountry\t39839\t\t0\tbackcountry\tA\tv7,flat,v6\tboth\n")
    (c / "worlds.tsv").write_text(TSV + "folder\tname\tgameid\tgame_title\tgame_key\tgame_present\tclass\tmode\tmapgen\tmods\n" +
                                  "world\tworld\tminetest_lite\tMinetest Game (lite)\tLuanti/minetest_game\t1\tI\tcreative\t\t0\n" +
                                  "camp\tCamp \"O'Neil\"\tbackcountry\tBackcountry\tTester/backcountry\t1\tA\tsurvival\tv7\t0\n" +
                                  "lost\tLost world\tgone\tgone\tTester/gone\t0\t?\tsurvival\tv7\t0\n")
    (c / "downloads.tsv").write_text(TSV + "key\trelease\ttitle\thave\tsize\n")
    canned = root / "canned"   # what the stand-in's "scan" writes back
    canned.mkdir()
    for n in ("installed.tsv", "worlds.tsv"):
        (canned / n).write_bytes((c / n).read_bytes())
    (c / "info/Tester__tutorial.tsv").write_text(TSV + "name\tvalue\nlicense\tGPL-2.0-only\nmedia_license\tCC-BY-SA-3.0\nwarnings\t\ntags\tsingleplayer\ndev_state\tAS_IS\n")
    (c / "desc/Tester__tutorial.txt").write_text("In the Tutorial, you start in a castle.\n\n• one\n• two\n")
    argb(c / "thumb/Tester__tutorial.argb", 270, 180)
    os.utime(c / "games.tsv")
    if mode in ("firstrun", "nogame", "fallback"):   # after an install: luxcdb has not scanned yet
        (c / "installed.tsv").unlink()
        (c / "worlds.tsv").unlink()
    if mode in ("nogame", "fallback"):               # and its scan cannot run
        (root / "scan-fails").write_text("")
    if mode == "fallback":                           # the built-in game and a world made by luxanti-run
        g = root / "usr/share/games/luxanti/games/minetest_lite"
        g.mkdir(parents=True)
        (g / "game.conf").write_text("title = Minetest Game (lite)\n")
        w = root / "root/.local/share/luxanti/worlds/world"
        w.mkdir(parents=True)
        (w / "world.mt").write_text("world_name = world\ngameid = minetest_lite\n")
    if mode == "http":
        (root / "fail-http").write_text("")


HUB = ["wait 1500", "key ok", "key ok"] + ["key down"] * 9          # Home > Apps > Games > Luanti
STORE = HUB + ["key right", "key ok", "wait 400"]                     # > Get games... > the store

SCENES = {
    "category": HUB + [
        "shot 01-luanti-category", "key right", "shot 02-luanti-get-games", "key down", "shot 03-new-world-row",
        "key ok", "shot 04-new-world-box", "key right", "key down", "key right", "shot 05-new-world-mode",
        "key back", "key down", "shot 06-world-row", "key right", "shot 07-world-card-buttons",
        "key down", "key down", "shot 08-world-delete-focused", "key left"],
    "store": STORE + [
        "shot 01-store-recommended", "key right", "wait 600", "shot 02-store-tutorial-thumb", "key ok",
        "shot 03-store-card-buttons", "key down", "key ok", "wait 300", "shot 04-details", "key back",
        "key up", "key ok", "wait 1200", "shot 05-installed-toast", "key back", "key back",
        "key down", "key down", "key down", "key down", "shot 06-downloads", "key up", "key right",
        "shot 07-installed-list"],
    "toobig": STORE + [
        "key down", "key down", "key right", "key ok", "shot 01-too-big-card", "key ok", "wait 300",
        "shot 02-too-big-short-press", "down ok 2300", "wait 2600", "shot 03-too-big-held"],
    "fail": STORE + [
        "key right", "key down", "key down", "key ok", "key ok", "wait 1200", "shot 01-failed-toast",
        "key back", "key back", "key down", "key down", "key down", "key down", "key right", "shot 02-downloads-failed"],
    "find": STORE + ["key right", "key play", "wait 300", "shot 01-find-keyboard", "key back"],
    "nogame": HUB + ["key right", "key down", "key ok", "key down", "key down", "key down", "key down", "wait 200",
                     "shot 01-create", "key ok", "wait 300", "shot 02-after-create"],
    "fallback": HUB + ["key right", "key down", "key down", "shot 01-world-row", "key ok", "wait 300"],
    "idle": STORE + ["key right", "wait 1500", "label idle", "wait 6000", "label end", "shot 01-idle"],
    "launch": HUB + [
        "key right", "key down", "key ok", "key down", "key down", "key down", "key down", "wait 200",
        "shot 01-create", "key ok", "wait 500", "shot 02-after-create", "key down", "key ok", "wait 500",
        "shot 03-after-play"],
}


def run(name, scene, runner, binary, mode=""):
    dest = work / name / (scene + ("-" + mode if mode else ""))
    shutil.rmtree(dest, ignore_errors=True)
    dest.mkdir(parents=True)
    with tempfile.TemporaryDirectory(prefix="luxmenu-luanti-") as tmp:
        root = Path(tmp) / "root"
        make_root(root, mode)
        (dest / "script.txt").write_text("\n".join(SCENES[scene]) + "\n")
        env = dict(os.environ, LUXMENU_TIME="2026-11-23 18:47")
        p = subprocess.run(runner + [str(binary), "--root", str(root), "--script", str(dest / "script.txt"),
                                     "--out", str(dest)], env=env, capture_output=True, text=True, timeout=900)
        (dest / "stderr.txt").write_text(p.stderr)
        log = (root / "luxcdb.log").read_text() if (root / "luxcdb.log").exists() else ""
        jobs = (root / "luxcdb.jobs").read_text() if (root / "luxcdb.jobs").exists() else ""
        (dest / "luxcdb.log").write_text(log)
        (dest / "luxcdb.jobs").write_text(jobs)
        want = sum(1 for k in SCENES[scene] if k.startswith("shot "))
        shots = [x for x in dest.iterdir() if x.suffix in (".png", ".ppm")]
        check(p.returncode == 0, "%s/%s: luxmenu-sim exit %d: %s" % (name, scene, p.returncode, p.stderr[-300:]))
        check(len(shots) == want, "%s/%s: %d of %d shots" % (name, scene, len(shots), want))
        stats = "".join(x.read_text() for x in dest.glob("stats-*.txt"))
        return log, jobs, p.stderr + stats


def says(err):
    return [l.split("say ", 1)[1].strip('"') for l in err.splitlines() if "luxmenu-sim: say " in l]


def check_all(name, runner, binary):
    log, jobs, err = run(name, "category", runner, binary)
    check("would run" not in err, "%s/category: something was launched" % name)
    log, jobs, err = run(name, "store", runner, binary)
    check("serve --detach" in log, "%s/store: luxcdb serve was not started (%r)" % (name, log))
    check("op=info\nkey=Tester/tutorial" in jobs, "%s/store: Details asked for no info job" % name)
    check("op=install\nkey=Tester/tutorial\nreason=new\nrelease=28723" in jobs, "%s/store: install job %r" % (name, jobs))
    log, jobs, err = run(name, "toobig", runner, binary)
    check("op=install\nkey=Tester/mineclonia\nreason=new\nunfit=1\nrelease=39595" in jobs,
          "%s/toobig: the 2 s hold did not install it: %r" % (name, jobs))
    check(jobs.count("op=install\nkey=Tester/mineclonia") == 1, "%s/toobig: the short press installed it" % name)
    log, jobs, err = run(name, "fail", runner, binary)
    check("op=install\nkey=Tester/slow" in jobs, "%s/fail: no install job" % name)
    check("Slow Game: No connection" in says(err), "%s/fail: message %s" % (name, says(err)))
    log, jobs, err = run(name, "fail", runner, binary, "http")   # a 503: plain words, no status code
    check("Slow Game: ContentDB is busy: try later" in says(err), "%s/fail-http: message %s" % (name, says(err)))
    # first start after an install: no TSVs yet; LuxMenu runs "luxcdb scan" and shows the worlds
    log, jobs, err = run(name, "launch", runner, binary, "firstrun")
    check("scan" in log.split("\n"), "%s/launch-firstrun: no luxcdb scan: %r" % (name, log))
    check("world new --game backcountry --title Backcountry 2 --mode survival --mapgen v7" in log and
          "would run \"LUXANTI_WORLD='camp' /usr/local/bin/luxanti-run\"" in err,
          "%s/launch-firstrun: worlds or games missing: %r" % (name, log))
    # no game at all (the scan cannot run, nothing built in): Create & play says why
    log, jobs, err = run(name, "nogame", runner, binary, "nogame")
    check(any("Get games" in m for m in says(err)), "%s/nogame: Create & play said nothing: %s" % (name, says(err)))
    # the scan cannot run: the built-in games and world folders are listed as they are
    log, jobs, err = run(name, "fallback", runner, binary, "fallback")
    check("would run \"LUXANTI_WORLD='world' /usr/local/bin/luxanti-run\"" in err,
          "%s/fallback: the world folder is not listed: %s" % (name, err[-300:]))
    # the store at rest redraws nothing (it did at 4 Hz)
    log, jobs, err = run(name, "idle", runner, binary)
    at = {l.split()[2]: int(l.split()[4]) for l in err.splitlines() if l.startswith("luxmenu-sim: label ")}
    passes = at.get("end", 0) - at.get("idle", 0)
    check("idle" in at and passes <= 4, "%s/idle: the store at rest recorded the scene %d times in 6 s" % (name, passes))
    run(name, "find", runner, binary)
    log, jobs, err = run(name, "launch", runner, binary)
    check("world new --game backcountry --title Backcountry 2 --mode survival --mapgen v7" in log,
          "%s/launch: world new argv %r" % (name, log))
    check("would run \"LUXANTI_WORLD='backcountry_2' /usr/local/bin/luxanti-run\"" in err,
          "%s/launch: Create & play did not launch the new world" % name)
    check("would run \"LUXANTI_WORLD='camp' /usr/local/bin/luxanti-run\"" in err,
          "%s/launch: OK on a world did not launch it: %s" % (name, err[-400:]))


if __name__ == "__main__":
    subprocess.run(["/usr/bin/make", "-s", "-C", str(src), "luxmenu-sim"], check=True)
    check_all("host", [], src / "luxmenu-sim")
    if "--mips" in sys.argv:
        subprocess.run(["/usr/bin/make", "-s", "-C", str(src), "luxmenu-sim-mips"], check=True)
        check_all("mips", ["qemu-mipsel-static", "-cpu", "74Kf"], src / "luxmenu-sim-mips")
    print("test_luanti: %d failures; screens in %s" % (len(fails), work))
    for f in fails:
        print("  -", f)
    sys.exit(1 if fails else 0)
