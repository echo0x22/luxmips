#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Merge ContentDB metadata, static analysis and the x86 census into one table + device estimate.
usage: merge.py SUMMARY_JSON STATIC_JSON CENSUS_JSONL... [--out JSON]

Device estimate = MB of extra memory over Minetest Game (lite) as installed in luxanti:
  1.3 x (live Lua heap - lite's)            Lua with GC pause 110 % keeps ~1.3x the live set
+ 10 KB x (registered items - lite's)       client+server definitions, generated textures, item visuals
                                            (luxanti README: full MTG - lite = +2.7 MB heap for +226 items)
+ decoded images - lite's                   every announced image stays decoded (SourceImageCache)
+ model files - lite's                      raw model data is kept (Client::m_mesh_data)
+ 4.7 KB x items + 0.5 MB if the game uses a mapgen script / async env (packed item copy + Lua state;
                                            patch 0005 avoids them only when unused)"""
import json, sys

args = [a for a in sys.argv[1:] if not a.startswith("--")]
out = sys.argv[sys.argv.index("--out") + 1] if "--out" in sys.argv else None
if out in args:
    args.remove(out)
summ = {r["key"]: r for r in json.load(open(args[0]))}
static = {}
for r in json.load(open(args[1])):
    stem = r["path"][:-4]
    if stem.startswith("Signal___"):          # author "Signal_" collides with the "__" separator
        a, (n, _) = "Signal_", stem[len("Signal___"):].split("__")
    else:
        a, n, _ = stem.split("__")
    static[f"{a}/{n}"] = r
census = {}
for f in args[2:]:
    for l in open(f):
        r = json.loads(l)
        k = r["key"].replace("Signal/_artifact", "Signal_/artifact")
        if r.get("loaded") or k not in census:
            census[k] = r

LITE = "luxanti/minetest_lite"


def comp(k):
    s, c = static.get(k, {}), census.get(k, {})
    L, t = c.get("loaded") or {}, c.get("last_tick") or {}
    api = s.get("api", {})
    d = {
        "key": k,
        "items": L.get("items"), "nodes": L.get("nodes"), "entities": L.get("entities"),
        "abms": L.get("abms"), "globalsteps": L.get("globalsteps"),
        "lua_live_mb": L.get("lua_kb") and L["lua_kb"] / 1024, "lua_play_mb": t.get("lua_kb") and t["lua_kb"] / 1024,
        "objects": t.get("active_objects"), "mapgen": L.get("mg_name"),
        "x86_rss_mb": c.get("end_rss_mb"), "x86_peak_mb": c.get("peak_rss_mb"),
        "emerge_ms": (c.get("emerge1", {}) or {}).get("ms", 0) + (c.get("emerge2", {}) or {}).get("ms", 0)
        if c.get("emerge1") and c.get("emerge2") else None,
        "server_cpu_s": (c.get("window_cpu_s") or {}).get("Server"), "window_s": c.get("window_s"),
        "tex_mb": s.get("images", {}).get("rgba_mb"), "tex256_mb": s.get("images", {}).get("rgba_cap256_mb"),
        "tex64_mb": s.get("images", {}).get("rgba_cap64_mb"),
        "models_mb": s.get("models", {}).get("bytes", 0) / 1e6, "anim_models": s.get("models", {}).get("animated"),
        "ogg_s": s.get("sounds", {}).get("seconds"), "lua_src_kb": s.get("lua", {}).get("bytes", 0) // 1000,
        "mods": s.get("mods"), "mapgen_env": api.get("register_mapgen_script", 0) > 0,
        "async": api.get("register_async_dofile", 0) + api.get("handle_async", 0) > 0,
        "http": api.get("http_api", 0), "disallowed": s.get("conf", {}).get("disallowed_mapgens"),
        "allowed": s.get("conf", {}).get("allowed_mapgens"),
        "error": next((e for e in (c.get("errors") or []) if "Mapgen v6: Mapgen alias" not in e), None)
        if not c.get("loaded") or c.get("exited_early") else None,
        "loaded": bool(c.get("loaded")), "exited_early": c.get("exited_early"),
    }
    return d


base = comp(LITE)


def estimate(d, tex_key="tex_mb"):
    if d["items"] is None or d[tex_key] is None:
        return None
    e = 1.3 * (d["lua_live_mb"] - base["lua_live_mb"]) + 0.010 * (d["items"] - base["items"]) \
        + (d[tex_key] - base[tex_key]) + (d["models_mb"] - base["models_mb"])
    if d["mapgen_env"] or d["async"]:
        e += 0.0047 * d["items"] + 0.5
    return round(e, 1)


rows = []
for k in sorted(set(static) | set(census)):
    d = comp(k)
    d.update({x: summ.get(k, {}).get(x) for x in ("title", "size_mb", "dev_state", "cats", "downloads", "min", "max")})
    d["extra_mb"] = estimate(d)
    d["extra256_mb"] = estimate(d, "tex256_mb")
    d["extra64_mb"] = estimate(d, "tex64_mb")
    if base["emerge_ms"] and d["emerge_ms"]:
        d["emerge_x"] = round(d["emerge_ms"] / base["emerge_ms"], 1)
    rows.append(d)
if out:
    json.dump(rows, open(out, "w"), indent=1)

hdr = (f'{"key":34} {"items":>5} {"ent":>3} {"luaL":>5} {"luaP":>5} {"obj":>4} {"texMB":>6} {"t256":>5} '
       f'{"mdl":>4} {"x86rss":>6} {"emgX":>5} {"srvCPU":>6} {"EXTRA":>6} {"ex256":>6} {"ex64":>6} mg/flags')
print(hdr)
for d in sorted(rows, key=lambda d: (d["extra256_mb"] is None, d["extra256_mb"] or 0)):
    f = lambda v, w, p=1: (f"{v:{w}.{p}f}" if isinstance(v, (int, float)) else f"{'-':>{w}}")
    flags = []
    if d["mapgen_env"]: flags.append("mgscript")
    if d["async"]: flags.append("async")
    if d["http"]: flags.append(f"http{d['http']}")
    if d["error"]: flags.append("ERR:" + d["error"][:60])
    print(f'{d["key"][:34]:34} {f(d["items"], 5, 0)} {f(d["entities"], 3, 0)} {f(d["lua_live_mb"], 5)} '
          f'{f(d["lua_play_mb"], 5)} {f(d["objects"], 4, 0)} {f(d["tex_mb"], 6)} {f(d["tex256_mb"], 5)} '
          f'{f(d["models_mb"], 4)} {f(d["x86_rss_mb"], 6, 0)} {f(d.get("emerge_x"), 5)} {f(d["server_cpu_s"], 6, 2)} '
          f'{f(d["extra_mb"], 6)} {f(d["extra256_mb"], 6)} {f(d["extra64_mb"], 6)} {d["mapgen"] or "-"} {" ".join(flags)}')
