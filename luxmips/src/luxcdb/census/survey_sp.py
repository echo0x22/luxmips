#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Play a game in singleplayer (client + server, NULL video driver, luxanti settings) in an upstream x86
Luanti 5.18 inside a bubblewrap sandbox (no network, no
home, read-only system) and record the lxsurvey census + RSS.
usage: survey.py RUN_DIR OUT_JSONL GAME_ZIP...
RUN_DIR holds bin/luanti, builtin/, fonts/, textures/, client/, user/ (games/worlds are created)."""
import json, os, re, shutil, subprocess, sys, time, zipfile

RUN = os.path.abspath(sys.argv[1])
OUT = sys.argv[2]
SURVEY_MOD = os.path.join(os.path.dirname(os.path.abspath(__file__)), "lxsurvey_sp")
WINDOW = float(os.environ.get("SURVEY_WINDOW", "15"))   # seconds of steady state sampled after the timed emerges
SETTLE = float(os.environ.get("SURVEY_SETTLE", "0"))    # seconds to wait after the emerges before the window
LUXANTI_CONF = """video_driver = null\nscreen_w = 288\nscreen_h = 216\nfps_max = 30\nfps_max_unfocused = 30\nvsync = false\nenable_post_processing = false\nantialiasing = none\nundersampling = 1\nmip_map = false\nbilinear_filter = false\ntrilinear_filter = false\nanisotropic_filter = false\nenable_dynamic_shadows = false\nenable_bloom = false\nenable_volumetric_lighting = false\nenable_auto_exposure = false\nenable_waving_water = false\nenable_waving_leaves = false\nenable_waving_plants = false\nenable_3d_clouds = false\nenable_clouds = false\nenable_particles = false\nsmooth_lighting = false\ntranslucent_liquids = false\nleaves_style = opaque\nconnected_glass = false\nenable_minimap = false\ninventory_items_animations = false\nshow_entity_selectionbox = false\nenable_fog = true\nfog_start = 0.5\nviewing_range = 20\nfov = 72\ngui_scaling = 0.5\nhud_scaling = 0.5\nclient_mesh_chunk = 1\nmesh_buffer_min_vertices = 0\nmesh_generation_threads = 1\nclient_mapblock_limit = 60\nclient_unload_unused_data_timeout = 30\nenable_local_map_saving = false\nmax_block_send_distance = 1\nmax_block_generate_distance = 1\nmax_simultaneous_block_sends_per_client = 4\nactive_block_range = 1\nactive_object_send_range_blocks = 2\nserver_unload_unused_data_timeout = 20\nemergequeue_limit_total = 64\nemergequeue_limit_diskonly = 16\nemergequeue_limit_generate = 16\nnum_emerge_threads = 1\nchunksize = 1\nsqlite_synchronous = 0\nserver_map_save_interval = 60\nenable_sound = false\nserverlist_url =\nshow_debug = false\nsecure.enable_security = true\ndebug_log_level = action\nenable_rollback_recording = false\n"""
MAPGEN_PREF = ["v6", "v7", "valleys", "carpathian", "flat", "fractal", "v5", "singlenode"]


def conf(text):
    d = {}
    for l in text.splitlines():
        l = l.strip()
        if l and not l.startswith("#") and "=" in l:
            k, v = l.split("=", 1)
            d[k.strip()] = v.strip()
    return d


def extract(zpath, dest):
    """Extract the package root (dir holding the shallowest game.conf) into dest, zip-slip safe."""
    z = zipfile.ZipFile(zpath)
    names = [i.filename for i in z.infolist()]
    gc = min((n for n in names if n == "game.conf" or n.endswith("/game.conf")), key=lambda n: n.count("/"))
    root = gc[: -len("game.conf")]
    if os.path.exists(dest):
        shutil.rmtree(dest)
    os.makedirs(dest)
    for info in z.infolist():
        n = info.filename
        if not n.startswith(root) or info.is_dir():
            continue
        relp = n[len(root):]
        if not relp or relp.startswith("/") or ".." in relp.split("/") or "\\" in relp:
            continue
        if (info.external_attr >> 16) & 0o170000 == 0o120000:  # symlink
            continue
        out = os.path.join(dest, relp)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with z.open(info) as src, open(out, "wb") as dst:
            shutil.copyfileobj(src, dst)
    return conf(open(os.path.join(dest, "game.conf"), encoding="utf-8", errors="replace").read())


def pick_mapgen(gc):
    allowed = [m.strip() for m in gc.get("allowed_mapgens", "").split(",") if m.strip()]
    disallowed = {m.strip() for m in gc.get("disallowed_mapgens", "").split(",") if m.strip()}
    # luxanti's default is v6; otherwise the cheapest permitted one, in this order
    for m in MAPGEN_PREF + allowed:
        if m not in disallowed and (not allowed or m in allowed):
            return m
    return "singlenode"


def descendants(pid):
    out, todo = [], [pid]
    while todo:
        p = todo.pop()
        try:
            for t in os.listdir(f"/proc/{p}/task"):
                for c in open(f"/proc/{p}/task/{t}/children").read().split():
                    out.append(int(c))
                    todo.append(int(c))
        except OSError:
            pass
    return out


def mem(pid):
    d = {}
    try:
        for l in open(f"/proc/{pid}/status"):
            k, _, v = l.partition(":")
            if k in ("VmRSS", "VmHWM"):
                d[k] = int(v.split()[0]) // 1024
    except OSError:
        pass
    return d


def thread_cpu(pid):
    out = {}
    tck = os.sysconf("SC_CLK_TCK")
    try:
        for t in os.listdir(f"/proc/{pid}/task"):
            name = open(f"/proc/{pid}/task/{t}/comm").read().strip()
            f = open(f"/proc/{pid}/task/{t}/stat").read().rsplit(")", 1)[1].split()
            out[name] = out.get(name, 0) + (int(f[11]) + int(f[12])) / tck
    except OSError:
        pass
    return out


def extract_mod(zpath, worldmods):
    """Extract a mod/modpack zip (shallowest mod.conf/modpack.conf/init.lua) into worldmods/<pkgname>."""
    z = zipfile.ZipFile(zpath)
    names = [i.filename for i in z.infolist()]
    cands = [n for n in names if n.rsplit("/", 1)[-1] in ("modpack.conf", "modpack.txt", "mod.conf", "init.lua")]
    top = min(cands, key=lambda n: (n.count("/"), n.rsplit("/", 1)[-1] not in ("modpack.conf", "modpack.txt")))
    root = top[: len(top) - len(top.rsplit("/", 1)[-1])]
    name = os.path.basename(zpath)[:-4].split("__")[1]
    dest = os.path.join(worldmods, name)
    for info in z.infolist():
        n = info.filename
        if not n.startswith(root) or info.is_dir():
            continue
        relp = n[len(root):]
        if not relp or relp.startswith("/") or ".." in relp.split("/") or "\\" in relp:
            continue
        if (info.external_attr >> 16) & 0o170000 == 0o120000:
            continue
        out = os.path.join(dest, relp)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with z.open(info) as src, open(out, "wb") as dst:
            shutil.copyfileobj(src, dst)
    return name


def run(zpath, idx):
    zpath, *mod_zips = zpath.split("+")
    base = os.path.basename(zpath)
    author, name, rel = base[:-4].split("__")
    gid = name[:-5] if name.endswith("_game") else name
    gdir = os.path.join(RUN, "games", name)
    gc = extract(zpath, gdir)
    mg = os.environ.get("SURVEY_MG") or pick_mapgen(gc)
    wdir = os.path.join(RUN, "worlds", gid)
    if os.path.exists(wdir):
        shutil.rmtree(wdir)
    os.makedirs(os.path.join(wdir, "worldmods"))
    shutil.copytree(SURVEY_MOD, os.path.join(wdir, "worldmods", "lxsurvey"))
    added = [extract_mod(m, os.path.join(wdir, "worldmods")) for m in mod_zips]
    with open(os.path.join(wdir, "world.mt"), "w") as f:
        f.write(f"gameid = {gid}\nbackend = sqlite3\nplayer_backend = sqlite3\nauth_backend = sqlite3\n"
                "mod_storage_backend = sqlite3\ncreative_mode = true\nenable_damage = false\n")
    cfg = os.path.join(RUN, f"survey_{gid}.conf")
    with open(cfg, "w") as f:
        f.write(LUXANTI_CONF + f"mg_name = {mg}\n")
    log = os.path.join(RUN, f"survey_{gid}.log")
    for f in (log, log + ".out"):
        if os.path.exists(f):
            os.remove(f)
    hide = [a for d in ("/home", "/tmp", "/run", "/mnt", "/media", "/srv", "/root") if os.path.isdir(d)
            and not os.path.islink(d) for a in ("--tmpfs", d)]
    cmd = ["bwrap", "--ro-bind", "/", "/"] + hide + ["--dev", "/dev", "--proc", "/proc",
           "--bind", RUN, RUN, "--unshare-all", "--die-with-parent", "--new-session",
           "--setenv", "HOME", RUN, "--setenv", "SDL_VIDEODRIVER", "dummy", "--setenv", "SDL_AUDIODRIVER", "dummy",
           "--chdir", RUN,
           "nice", "-n", "15", os.path.join(RUN, "bin", "luanti"), "--go", "--world", wdir,
           "--config", cfg, "--logfile", log]
    t0 = time.time()
    rec = {"key": f"{author}/{name}" + "".join("+" + a for a in added), "release": rel, "gameid": gid, "mapgen_requested": mg,
           "disallowed_mapgens": gc.get("disallowed_mapgens"), "allowed_mapgens": gc.get("allowed_mapgens")}
    with open(log + ".out", "w") as lf:
        p = subprocess.Popen(cmd, stdout=lf, stderr=subprocess.STDOUT)
    lpid, peak, seen, t_done, cpu0 = None, 0, set(), None, None
    while p.poll() is None and time.time() - t0 < 600:
        time.sleep(0.2)
        if lpid is None:
            for c in descendants(p.pid):
                try:
                    if open(f"/proc/{c}/comm").read().strip() == "luanti":
                        lpid = c
                except OSError:
                    pass
        m = mem(lpid) if lpid else {}
        peak = max(peak, m.get("VmHWM", 0))
        try:
            text = open(log, encoding="utf-8", errors="replace").read()
        except OSError:
            text = ""
        for tag in ("loaded", "emerge1", "emerge2", "done"):
            if tag not in seen:
                mm = re.search(r"lxsurvey " + tag + r" (\{.*\})", text)
                if mm:
                    seen.add(tag)
                    rec[tag] = json.loads(mm.group(1))
                    rec[tag + "_t"] = round(time.time() - t0, 1)
                    rec[tag + "_rss_mb"] = m.get("VmRSS")
        if "done" in seen and t_done is None and time.time() - rec["done_t"] - t0 >= SETTLE:
            t_done, cpu0 = time.time(), thread_cpu(lpid)
        if t_done and time.time() - t_done >= WINDOW:
            cpu1 = thread_cpu(lpid)
            rec["window_s"] = round(time.time() - t_done, 1)
            rec["window_cpu_s"] = {k: round(cpu1[k] - cpu0.get(k, 0), 2) for k in cpu1 if cpu1[k] - cpu0.get(k, 0) > 0.005}
            rec["end_rss_mb"] = m.get("VmRSS")
            ticks = re.findall(r"lxsurvey tick (\{.*\})", text)
            rec["last_tick"] = json.loads(ticks[-1]) if ticks else None
            break
    if p.poll() is None:
        p.kill()
        p.wait()
    else:
        rec["exited_early"] = True
    rec["peak_rss_mb"] = peak
    rec["wall_s"] = round(time.time() - t0, 1)
    try:
        text = open(log, encoding="utf-8", errors="replace").read()
        rec["errors"] = re.findall(r"ERROR\[[^\]]*\]: (.{0,200})", text)[:6]
        rec["mapgen_used"] = (re.findall(r"mg_name\s*=\s*(\w+)", open(os.path.join(wdir, "map_meta.txt")).read()) or [None])[0] \
            if os.path.exists(os.path.join(wdir, "map_meta.txt")) else None
    except OSError:
        pass
    shutil.rmtree(gdir, ignore_errors=True)       # keep the run dir small
    return rec


if __name__ == "__main__":
    with open(OUT, "a") as out:
        for i, z in enumerate(sys.argv[3:]):
            r = run(z, i)
            out.write(json.dumps(r) + "\n")
            out.flush()
            print(r["key"], {k: r.get(k) for k in ("loaded_t", "emerge1", "emerge2", "done_rss_mb", "end_rss_mb", "peak_rss_mb", "window_cpu_s", "exited_early")},
                  file=sys.stderr)
