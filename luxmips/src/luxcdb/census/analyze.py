#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Static analysis of Luanti content (game/mod/texture pack) without executing or extracting it.
usage: analyze.py OUT_JSON PATH...   (PATH = .zip or directory)

Per package: media the server would announce (Server::fillMediaCache: <game>/textures and each mod's
textures, sounds, media, models, locale, fonts; .png .jpg .tga .ogg .x .b3d .obj .gltf .glb .tr .po
.mo .ttf .woff; first file of a name wins), decoded image bytes (A8R8G8B8 as the client keeps every
image in its SourceImageCache), Ogg durations, animated models, Lua size and API call counts."""
import json, os, re, struct, sys, zipfile, io, collections

MEDIA_DIRS = ("textures", "sounds", "media", "models", "locale", "fonts")
MEDIA_EXT = (".png", ".jpg", ".tga", ".ogg", ".x", ".b3d", ".obj", ".gltf", ".glb",
             ".tr", ".po", ".mo", ".ttf", ".woff")

LUA_PATTERNS = {
    "register_node": r"register_node\s*\(",
    "register_craftitem": r"register_craftitem\s*\(",
    "register_tool": r"register_tool\s*\(",
    "register_entity": r"register_entity\s*\(",
    "register_abm": r"register_abm\s*\(",
    "register_lbm": r"register_lbm\s*\(",
    "register_globalstep": r"register_globalstep\s*\(",
    "register_on_generated": r"register_on_generated\s*\(",
    "register_mapgen_script": r"register_mapgen_script\s*\(",
    "register_async_dofile": r"register_async_dofile\s*\(",
    "handle_async": r"handle_async\s*\(",
    "register_biome": r"register_biome\s*\(",
    "register_decoration": r"register_decoration\s*\(",
    "register_ore": r"register_ore\s*\(",
    "perlin_map": r"(get_perlin_map|PerlinNoiseMap|get_value_noise_map|ValueNoiseMap)\s*\(",
    "perlin": r"(get_perlin|PerlinNoise|get_value_noise|ValueNoise)\s*\(",
    "voxelmanip": r"(get_voxel_manip|get_mapgen_object\s*\(\s*[\"']voxelmanip|VoxelManip)\s*\(",
    "set_mapgen": r"set_mapgen_(setting|params)\s*\(",
    "find_path": r"find_path\s*\(",
    "raycast": r"\b(raycast|Raycast)\s*\(",
    "add_entity": r"add_entity\s*\(",
    "find_nodes_in_area": r"find_nodes_in_area(_under_air)?\s*\(",
    "get_objects_inside_radius": r"get_objects_(inside_radius|in_area)\s*\(",
    "node_timer": r"get_node_timer\s*\(",
    "hud_add": r"hud_add\s*\(",
    "set_sky": r"set_sky\s*\(",
    "set_lighting": r"set_lighting\s*\(",
    "add_particlespawner": r"add_particle(spawner)?\s*\(",
    "show_formspec": r"show_formspec\s*\(",
    "drawtype_mesh": r"drawtype\s*=\s*[\"']mesh[\"']",
    "drawtype_nodebox": r"drawtype\s*=\s*[\"']nodebox[\"']",
    "liquid_source": r"liquidtype\s*=\s*[\"']source[\"']",
    "mob_api": r"(mobs:register_mob|mcl_mobs\.register_mob|mcl_mobs:register_mob|creatura\.register_mob|"
               r"mobkit\.|petz\.|animalia\.register_mob|water_life\.|nc_api|register_mob)\s*\(?",
    "insecure": r"request_insecure_environment\s*\(",
    "http_api": r"request_http_api\s*\(",
}
LUA_RE = {k: re.compile(v) for k, v in LUA_PATTERNS.items()}
MAPGEN_SET_RE = re.compile(r"set_mapgen_setting\s*\(\s*[\"'](\w+)[\"']\s*,\s*[\"']?([\w, -]*)[\"']?")


def img_dims(name, data):
    n = name.lower()
    if n.endswith(".png"):
        if data[:8] == b"\x89PNG\r\n\x1a\n" and data[12:16] == b"IHDR":
            return struct.unpack(">II", data[16:24])
        return None
    if n.endswith(".tga") and len(data) >= 18:
        return struct.unpack("<HH", data[12:16])
    if n.endswith(".jpg"):
        i = 2
        while i + 9 < len(data):
            if data[i] != 0xFF:
                i += 1
                continue
            m = data[i + 1]
            if m in (0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7, 0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF):
                h, w = struct.unpack(">HH", data[i + 5:i + 9])
                return w, h
            if m in (0xD8, 0x01) or 0xD0 <= m <= 0xD7:
                i += 2
                continue
            seg = struct.unpack(">H", data[i + 2:i + 4])[0]
            i += 2 + seg
        return None
    return None


def ogg_info(data):
    """(seconds, channels, rate) from the Vorbis id header and the last page's granule position."""
    try:
        if data[:4] != b"OggS":
            return None
        nseg = data[26]
        p = 27 + nseg
        if data[p:p + 7] != b"\x01vorbis":
            return None
        ch = data[p + 11]
        rate = struct.unpack("<I", data[p + 12:p + 16])[0]
        last = data.rfind(b"OggS")
        gran = struct.unpack("<q", data[last + 6:last + 14])[0]
        if rate <= 0 or gran < 0:
            return None
        return gran / rate, ch, rate
    except Exception:
        return None


def animated_model(name, data):
    n = name.lower()
    if n.endswith(".b3d"):
        return b"ANIM" in data or b"KEYS" in data
    if n.endswith(".x"):
        return b"AnimationSet" in data
    if n.endswith(".gltf") or n.endswith(".glb"):
        return b'"animations"' in data
    return False


class Src:
    """Uniform read access to a zip or a directory."""
    def __init__(self, path):
        self.path = path
        if os.path.isdir(path):
            self.zip = None
            self.names = []
            for root, dirs, files in os.walk(path, followlinks=True):
                for f in files:
                    self.names.append(os.path.relpath(os.path.join(root, f), path).replace(os.sep, "/"))
        else:
            self.zip = zipfile.ZipFile(path)
            self.names = [i.filename for i in self.zip.infolist() if not i.is_dir()]
            self.sizes = {i.filename: i.file_size for i in self.zip.infolist()}

    def read(self, n):
        if self.zip:
            return self.zip.read(n)
        with open(os.path.join(self.path, n), "rb") as f:
            return f.read()

    def size(self, n):
        if self.zip:
            return self.sizes[n]
        return os.path.getsize(os.path.join(self.path, n))


def parse_conf(text):
    d = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        d[k.strip()] = v.strip()
    return d


def analyze(path):
    s = Src(path)
    names = s.names
    # package root: shallowest game.conf / modpack.conf / mod.conf / texture_pack.conf
    kind, root = None, None
    for conf, k in (("game.conf", "game"), ("modpack.conf", "modpack"), ("modpack.txt", "modpack"),
                    ("texture_pack.conf", "txp"), ("mod.conf", "mod")):
        cands = [n for n in names if n == conf or n.endswith("/" + conf)]
        if cands:
            c = min(cands, key=lambda n: n.count("/"))
            if kind is None or c.count("/") < root.count("/") + (1 if root else 0):
                kind, root = k, c[: -len(conf)]
                break
    if kind is None:
        inits = [n for n in names if n.endswith("init.lua")]
        if inits:
            c = min(inits, key=lambda n: n.count("/"))
            kind, root = "mod", c[: -len("init.lua")]
        else:
            kind, root = "unknown", ""
    rel = [n[len(root):] for n in names if n.startswith(root)]
    res = {"path": os.path.basename(path), "kind": kind}

    conf = {}
    for cn in ("game.conf", "mod.conf", "modpack.conf", "texture_pack.conf"):
        if cn in rel:
            conf = parse_conf(s.read(root + cn).decode("utf-8", "replace"))
            break
    res["conf"] = {k: v for k, v in conf.items() if k in (
        "title", "name", "disallowed_mapgens", "allowed_mapgens", "disallowed_mapgen_settings",
        "min_minetest_version", "max_minetest_version", "disabled_settings", "map_persistent",
        "first_mod", "last_mod", "depends", "optional_depends", "supported_games", "unsupported_games")}
    if kind == "game" and "minetest.conf" in rel:
        gconf = parse_conf(s.read(root + "minetest.conf").decode("utf-8", "replace"))
        res["game_minetest_conf"] = {k: v for k, v in gconf.items() if k.startswith("mg") or k in (
            "chunksize", "max_block_generate_distance", "viewing_range", "enable_damage",
            "creative_mode", "static_spawnpoint", "time_speed", "water_level", "default_privs",
            "active_block_range")}

    # mods: directories holding mod.conf or init.lua (not modpacks)
    mod_dirs = set()
    for n in rel:
        b = n.rsplit("/", 1)
        d = b[0] + "/" if len(b) == 2 else ""
        if n.endswith("mod.conf") and not n.endswith("modpack.conf") or n.endswith("/init.lua") or n == "init.lua":
            if not ("modpack.conf" in rel and d == ""):
                mod_dirs.add(d)
    if kind == "game":
        mod_dirs = {d for d in mod_dirs if d.startswith("mods/")}
    # drop dirs nested inside another mod (a mod's own subfolders with an init.lua)
    mod_dirs = {d for d in mod_dirs if not any(o != d and o and d.startswith(o) for o in mod_dirs)} \
        if "" not in mod_dirs else {""}
    res["mods"] = len(mod_dirs)

    # media the server announces: <mod>/<mediadir>/**  and  <game>/textures/** ; txp: any image
    media_roots = [d + m + "/" for d in mod_dirs for m in MEDIA_DIRS]
    if kind == "game":
        media_roots.append("textures/")
    seen = set()
    img = {"count": 0, "pixels": 0, "max_side": 0, "hist": collections.Counter(), "top": []}
    snd = {"count": 0, "bytes": 0, "seconds": 0.0, "long_30s": 0, "stereo": 0}
    mdl = {"count": 0, "bytes": 0, "animated": 0, "by_ext": collections.Counter()}
    other = collections.Counter()
    media_bytes = 0
    for n in sorted(rel):
        ln = n.lower()
        if not ln.endswith(MEDIA_EXT):
            continue
        if kind == "txp":
            ok = True
        else:
            ok = any(n.startswith(r) for r in media_roots)
        if not ok:
            continue
        base = n.rsplit("/", 1)[-1]
        if base in seen:
            continue
        seen.add(base)
        size = s.size(root + n)
        media_bytes += size
        if ln.endswith((".png", ".jpg", ".tga")):
            data = s.read(root + n)
            dm = img_dims(n, data)
            if not dm:
                other["bad_image"] += 1
                continue
            w, h = dm
            img["count"] += 1
            img["pixels"] += w * h
            fw = w if (h > w and h % w == 0) else max(w, h)   # frame side (vertical animation strips)
            for cap in (256, 64, 32):
                f = min(1.0, cap / fw)
                img[f"px_cap{cap}"] = img.get(f"px_cap{cap}", 0) + int(max(1, w * f) * max(1, h * f))
            side = max(w, h) if not (h > w and h % w == 0) else w  # vertical animation strips: frame width
            img["max_side"] = max(img["max_side"], max(w, h))
            bucket = 16 if side <= 16 else 32 if side <= 32 else 64 if side <= 64 else 128 if side <= 128 else 256 if side <= 256 else 512
            img["hist"][bucket] += 1
            img["top"].append((w * h, base, w, h))
        elif ln.endswith(".ogg"):
            snd["count"] += 1
            snd["bytes"] += size
            oi = ogg_info(s.read(root + n))
            if oi:
                snd["seconds"] += oi[0]
                snd["long_30s"] += oi[0] > 30
                snd["stereo"] += oi[1] > 1
        elif ln.endswith((".x", ".b3d", ".obj", ".gltf", ".glb")):
            mdl["count"] += 1
            mdl["bytes"] += size
            mdl["by_ext"][ln.rsplit(".", 1)[1]] += 1
            if animated_model(n, s.read(root + n)):
                mdl["animated"] += 1
        else:
            other[ln.rsplit(".", 1)[1]] += 1
    img["top"] = [f"{b} {w}x{h}" for _, b, w, h in sorted(img["top"], reverse=True)[:6]]
    img["rgba_mb"] = round(img["pixels"] * 4 / 1e6, 2)
    for cap in (256, 64, 32):
        img[f"rgba_cap{cap}_mb"] = round(img.pop(f"px_cap{cap}", 0) * 4 / 1e6, 2)
    img["hist"] = dict(sorted(img["hist"].items()))
    snd["seconds"] = round(snd["seconds"], 1)
    snd["pcm22k_mb"] = round(snd["seconds"] * 44100 / 1e6, 1)
    mdl["by_ext"] = dict(mdl["by_ext"])
    res.update(media_mb=round(media_bytes / 1e6, 2), images=img, sounds=snd, models=mdl, other_media=dict(other))

    # Lua
    lua = {"files": 0, "bytes": 0, "lines": 0}
    counts = collections.Counter()
    mapgen_settings = collections.Counter()
    for n in rel:
        if not n.endswith(".lua"):
            continue
        if kind == "game" and not n.startswith("mods/"):
            continue
        data = s.read(root + n).decode("utf-8", "replace")
        lua["files"] += 1
        lua["bytes"] += len(data)
        lua["lines"] += data.count("\n")
        for k, r in LUA_RE.items():
            counts[k] += len(r.findall(data))
        for m in MAPGEN_SET_RE.findall(data):
            mapgen_settings[f"{m[0]}={m[1]}"] += 1
    res["lua"] = lua
    res["api"] = dict(counts)
    res["mapgen_settings_from_lua"] = dict(mapgen_settings)
    schem = [n for n in rel if n.lower().endswith((".mts", ".we"))]
    res["schematics"] = {"count": len(schem), "bytes": sum(s.size(root + n) for n in schem)}
    res["total_unpacked_mb"] = round(sum(s.size(root + n) for n in rel) / 1e6, 2)
    return res


if __name__ == "__main__":
    out = []
    for p in sys.argv[2:]:
        try:
            out.append(analyze(p))
        except Exception as e:
            out.append({"path": os.path.basename(p), "error": repr(e)})
            print("ERROR", p, e, file=sys.stderr)
    json.dump(out, open(sys.argv[1], "w"), indent=1)
