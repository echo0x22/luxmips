#!/usr/bin/env python3
"""luxsurf ad blocker: compile uBlock Origin / Adblock Plus filter lists into one binary index.

    compile.py -o adblock.idx [--report report.json] LIST...

The index (format: adb_format.h) is mmapped read-only by the browser: a hashed host table for the
many ||host^ rules, uBO-style token buckets for the other network filters (each filter is filed
under its rarest token; a request looks up every token of its URL), per-site lists for filters
that have no token but a domain= option, and the element-hiding (cosmetic) selectors: generic
ones keyed by the class or id they need (so a page gets only those whose class/id it has, as
uBO's "lowly generic" filtering does), the few without any class/id, and per-site ones.

Supported: ||host^, |, ^, *, @@ exceptions, $script $image $stylesheet/$css $object
$xmlhttprequest/$xhr $subdocument/$frame $document/$doc $font $media $websocket $ping $other $all
(and ~negations), $third-party/$3p/$strict3p, $first-party/$1p/$strict1p, $domain=/$from= (with ~
and entity.* entries), $to=, $denyallow=, $important, $badfilter, $redirect= (blocks, without
the replacement resource), $generichide/$ghide, $elemhide/$ehide, $specifichide/$shide;
##, #@#, hosts files. Not supported (counted in the report): regular-expression filters,
procedural cosmetics (:has, :has-text, :xpath, ...), scriptlets (##+js), HTML filters (##^),
$csp, $removeparam, $header, $replace, $redirect-rule, $popup, $method and other modifiers.
"""
import argparse
import hashlib
import json
import re
import struct
import sys
import time
from collections import Counter, defaultdict

MAGIC = b"LXADB\x00\x00\x01"
VERSION = 1

# request types (adb_format.h)
T = dict(other=1, script=2, image=4, stylesheet=8, object=16, subdocument=32, document=64,
         xmlhttprequest=128, font=256, media=512, websocket=1024, ping=2048, popup=4096,
         generichide=0x2000, elemhide=0x4000, specifichide=0x8000)
T_ALL_DEFAULT = 0x0FFF & ~(T["document"] | T["popup"])
T_ALL = 0x0FFF
TYPE_ALIASES = {"css": "stylesheet", "xhr": "xmlhttprequest", "frame": "subdocument", "doc": "document",
                "object-subrequest": "object", "beacon": "ping", "main_frame": "document",
                "ghide": "generichide", "ehide": "elemhide", "shide": "specifichide"}

# filter flags
F_EXCEPT, F_IMPORTANT, F_ANCHOR_HOST, F_ANCHOR_LEFT, F_ANCHOR_RIGHT, F_MATCHCASE, F_PUREHOST = 1, 2, 4, 8, 16, 32, 64
P_ANY, P_1P, P_3P = 0, 1, 2

SKIP_OPTS = {"csp", "removeparam", "header", "replace", "redirect-rule", "permissions", "uritransform",
             "urltransform", "urlskip", "rewrite", "method", "ipaddress", "top", "webrtc", "inline-script",
             "inline-font", "popunder", "genericblock", "cname", "content", "requestheader", "responseheader"}
IGNORE_OPTS = {"match-case", "_", "__", "___", "reason"}  # accepted, no effect here

PROCEDURAL = re.compile(r":(has|has-text|xpath|matches-css|matches-css-before|matches-css-after|upward|remove|"
                        r"style|min-text-length|watch-attr|others|matches-path|matches-attr|matches-prop|"
                        r"matches-media|if|if-not|nth-ancestor|-abp-|contains|spath|remove-attr|remove-class|"
                        r"shadow|is)\b|:-abp-")
# what libcss (CSS 2.1 + level 3 selectors) can take; anything else would drop the whole rule
CSS_OK = re.compile(r"""^(?:[a-zA-Z0-9_\-\*\.#\[\]="'~^$|\s>+:(),]|\\.)+$""")
CSS_PSEUDO_OK = re.compile(r":(not|first-child|last-child|only-child|nth-child|nth-last-child|nth-of-type|"
                           r"nth-last-of-type|first-of-type|last-of-type|only-of-type|empty|root|link)\b")


def fnv64(s):
    h = 0xcbf29ce484222325
    for b in s.encode():
        h = ((h ^ b) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def fnv32(s):
    h = 0x811c9dc5
    for b in s.encode():
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


TOKEN = re.compile(r"[a-z0-9%]+")


class Stats(Counter):
    pass


stats = Stats()


# ------------------------------------------------------------------ list reading
def eval_if(expr):
    """uBO !#if conditions: we are an "ext_ublock"-like engine on no particular platform."""
    true = {"ext_ublock", "ext_ubol", "true"}
    py = re.sub(r"[A-Za-z_][A-Za-z0-9_]*", lambda m: "True" if m.group(0) in true else "False", expr)
    py = py.replace("&&", " and ").replace("||", " or ").replace("!", " not ")
    try:
        return bool(eval(py, {"__builtins__": {}}))
    except Exception:
        return False


def read_list(path):
    stack = []
    with open(path, encoding="utf-8", errors="replace") as f:
        for raw in f:
            line = raw.strip()
            if line.startswith("!#if"):
                stack.append(eval_if(line[4:].strip()))
                continue
            if line.startswith("!#else"):
                if stack:
                    stack[-1] = not stack[-1]
                continue
            if line.startswith("!#endif"):
                if stack:
                    stack.pop()
                continue
            if stack and not all(stack):
                continue
            if not line or line.startswith("!") or line.startswith("[") and line.endswith("]"):
                continue
            yield line


HOSTS_LINE = re.compile(r"^(?:0\.0\.0\.0|127\.0\.0\.1|::1?|::)\s+([^\s#]+)")


def norm_line(line):
    """hosts-file lines become ||host^; '#' comments in hosts files are dropped"""
    m = HOSTS_LINE.match(line)
    if m:
        h = m.group(1).lower()
        if h in ("localhost", "localhost.localdomain", "local", "broadcasthost", "0.0.0.0") or "." not in h:
            return None
        return "||" + h + "^"
    if line.startswith("#") and not line.startswith(("##", "#@#", "#?#", "#$#", "#%#")):
        return None
    return line


# ------------------------------------------------------------------ cosmetic filters
COSM_SEP = re.compile(r"(#@?[?$%]?#\^?\+?)")


def parse_cosmetic(line):
    m = re.search(r"#@?[#?$%]", line)
    if not m:
        return None
    i = m.start()
    domains, rest = line[:i], line[i:]
    if rest.startswith("#@#"):
        exc, sel = True, rest[3:]
    elif rest.startswith("##"):
        exc, sel = False, rest[2:]
    else:
        stats["skip cosmetic: #?# / #$# / #%# (procedural, CSS injection, AdGuard)"] += 1
        return "skip"
    if sel.startswith("+js(") or sel.startswith("+"):
        stats["skip cosmetic: scriptlet ##+js()"] += 1
        return "skip"
    if sel.startswith("^"):
        stats["skip cosmetic: HTML filter ##^"] += 1
        return "skip"
    if PROCEDURAL.search(sel):
        stats["skip cosmetic: procedural (:has, :has-text, :xpath, ...)"] += 1
        return "skip"
    bare = re.sub(r"\[[^\]]*\]", "[]", sel)		# attribute values may hold ':' and '#'
    if not CSS_OK.match(sel) or "::" in bare or \
            any(not CSS_PSEUDO_OK.match(":" + p) for p in re.findall(r":([a-zA-Z-]+)", bare)):
        stats["skip cosmetic: selector libcss cannot take"] += 1
        return "skip"
    if re.search(r"\[[^\]]*\s[iIsS]\s*\]", sel):
        stats["skip cosmetic: attribute flag i/s"] += 1
        return "skip"
    doms = [d.strip().lower() for d in domains.split(",") if d.strip()] if domains else []
    return dict(exc=exc, sel=sel.strip(), doms=doms)


SIMPLE_KEY = re.compile(r"([.#])((?:[a-zA-Z0-9_\-]|\\.)+)")


def cosmetic_key(sel):
    """the class or id a selector needs (the first one in it), or None (highly generic)"""
    m = SIMPLE_KEY.search(re.sub(r"\[[^\]]*\]", "", re.sub(r":not\([^)]*\)", "", sel)))
    if not m:
        return None
    return m.group(1) + m.group(2).replace("\\", "")


# ------------------------------------------------------------------ network filters
def parse_domain_list(v, sep="|"):
    out = []
    for d in v.split(sep):
        d = d.strip().lower()
        if not d:
            continue
        neg = d.startswith("~")
        if neg:
            d = d[1:]
        if d.startswith("/"):
            return None  # regex domain
        out.append((d, neg))
    return out


def parse_network(line):
    f = dict(flags=0, party=P_ANY, types=0, ntypes=0, doms=None, to=None, raw=line)
    s = line
    if s.startswith("@@"):
        f["flags"] |= F_EXCEPT
        s = s[2:]
    opts = []
    # options: after the last '$' that is not part of a regex
    if not (s.startswith("/") and s.rstrip().endswith("/")):
        i = s.rfind("$")
        if i >= 0 and not (s.startswith("/") and s.find("/", 1) > i):
            opts = [o.strip() for o in s[i + 1:].split(",") if o.strip()]
            s = s[:i]
    for o in opts:
        neg = o.startswith("~")
        name, _, val = (o[1:] if neg else o).partition("=")
        name = name.lower()
        name = TYPE_ALIASES.get(name, name)
        if name in T:
            if neg:
                f["ntypes"] |= T[name]
            else:
                f["types"] |= T[name]
        elif name == "all":
            f["types"] |= T_ALL
        elif name in ("third-party", "3p", "strict3p"):
            f["party"] = P_1P if neg else P_3P
        elif name in ("first-party", "1p", "strict1p"):
            f["party"] = P_3P if neg else P_1P
        elif name in ("domain", "from"):
            d = parse_domain_list(val)
            if d is None:
                return ("skip", "network: regex in domain=")
            f["doms"] = d
        elif name == "to":
            d = parse_domain_list(val)
            if d is None:
                return ("skip", "network: regex in to=")
            f["to"] = (f["to"] or []) + d
        elif name == "denyallow":
            d = parse_domain_list(val)
            if d is None:
                return ("skip", "network: regex in denyallow=")
            f["to"] = (f["to"] or []) + [(x, True) for x, _ in d]
        elif name == "important":
            f["flags"] |= F_IMPORTANT
        elif name == "badfilter":
            f["badfilter"] = True
        elif name == "match-case":
            f["flags"] |= F_MATCHCASE
        elif name in ("redirect", "empty", "mp4"):
            stats["network: $redirect/$empty/$mp4 (blocked, no replacement)"] += 1
        elif name in IGNORE_OPTS:
            pass
        elif name in SKIP_OPTS:
            return ("skip", f"network: ${name}")
        else:
            return ("skip", f"network: unknown option ${name}")
    if f["types"] & T["popup"] and not (f["types"] & ~T["popup"]):
        return ("skip", "network: $popup only")
    hide = f["types"] & (T["generichide"] | T["elemhide"] | T["specifichide"])
    if hide and not f["flags"] & F_EXCEPT:
        return ("skip", "network: $generichide etc. without @@")
    # pattern
    if s.startswith("/") and s.endswith("/") and len(s) > 2:
        return ("skip", "network: regular expression")
    if s.startswith("||"):
        f["flags"] |= F_ANCHOR_HOST
        s = s[2:]
    elif s.startswith("|"):
        f["flags"] |= F_ANCHOR_LEFT
        s = s[1:]
    if s.endswith("|"):
        f["flags"] |= F_ANCHOR_RIGHT
        s = s[:-1]
    # leading/trailing '*' carry nothing
    while s.startswith("*") and not f["flags"] & (F_ANCHOR_HOST | F_ANCHOR_LEFT):
        s = s[1:]
    while s.endswith("*") and not f["flags"] & F_ANCHOR_RIGHT:
        s = s[:-1]
    s = s.lower()	# URLs are matched lowercased ($match-case is approximated)
    f["pat"] = s
    if f["flags"] & F_ANCHOR_HOST and re.fullmatch(r"[a-z0-9.\-_]+\^?", s) and "." in s.strip("^."):
        f["flags"] |= F_PUREHOST
        f["host"] = s.rstrip("^").strip(".")
    # types: positive list, or the default set minus negations
    if f["types"]:
        types = f["types"] & ~f["ntypes"]
    elif f["ntypes"]:
        types = T_ALL_DEFAULT & ~f["ntypes"]
    else:
        types = 0  # default (adb_match: everything but document/popup; pure hosts and @@ also documents)
    f["typemask"] = types
    return ("ok", f)


def filter_key(f):
    """identity for $badfilter: the filter text without badfilter (option order ignored)"""
    raw = f["raw"]
    i = raw.rfind("$")
    if i < 0:
        return raw
    opts = sorted(o for o in raw[i + 1:].split(",") if o and o != "badfilter")
    return raw[:i] + ("$" + ",".join(opts) if opts else "")


def tokens_at(f):
    """complete [a-z0-9%] runs of the pattern, with their offsets: a matching URL contains each as
    a whole token"""
    s, out = f["pat"].lower(), []
    for m in TOKEN.finditer(s):
        a, b = m.start(), m.end()
        left_ok = a > 0 and s[a - 1] != "*" or a == 0 and f["flags"] & (F_ANCHOR_HOST | F_ANCHOR_LEFT)
        right_ok = b < len(s) and s[b] != "*" or b == len(s) and f["flags"] & F_ANCHOR_RIGHT
        if left_ok and right_ok:
            out.append((m.group(0), a))
    return out


def tokens_of(f):
    return [t for t, _ in tokens_at(f)]


# tokens nearly every URL has: a filter filed under one of them is tested for almost every
# request, so they are used only when a filter has no other (uBO keeps a similar list)
URL_COMMON = set("""http https www com net org ru de uk co io info js css html htm php asp aspx json xml
gif png jpg jpeg svg webp ico woff woff2 ttf static cdn img image images assets media min v1 v2 v3
api en id s a b c i p t v x 1 2 3 0 content uploads wp js?ver ver amp utm source""".split())


# ------------------------------------------------------------------ binary output
class Pool:
    def __init__(self):
        self.buf = bytearray(b"\0")
        self.idx = {}

    def add(self, s):
        b = s.encode() if isinstance(s, str) else s
        if b in self.idx:
            return self.idx[b]
        off = len(self.buf)
        self.buf += b + b"\0"
        self.idx[b] = off
        return off


def hashtab(entries, bits=None):
    """entries: list of (hash64, value32) -> bytes: u32 bits, u32 n, u32 start[2^bits+1], (u32 lo, u32 val)[n]"""
    n = len(entries)
    if bits is None:
        bits = max(4, min(18, (max(n, 1) // 6).bit_length()))
    nb = 1 << bits
    ents = sorted(((h >> (64 - bits), h & 0xFFFFFFFF, v) for h, v in entries))
    start = [0] * (nb + 1)
    for b, _, _ in ents:
        start[b + 1] += 1
    for i in range(nb):
        start[i + 1] += start[i]
    out = struct.pack("<II", bits, n) + struct.pack(f"<{nb + 1}I", *start)
    out += b"".join(struct.pack("<II", lo, v) for _, lo, v in ents)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--report")
    ap.add_argument("--css", help="also write the generic selectors with no class/id as a stylesheet")
    ap.add_argument("--max-highly-generic", type=int, default=400)
    ap.add_argument("lists", nargs="+")
    a = ap.parse_args()
    t0 = time.time()

    nets, cosm, bad = [], [], set()
    per_list = {}
    for path in a.lists:
        n = 0
        for line in read_list(path):
            line = norm_line(line)
            if line is None:
                continue
            n += 1
            c = parse_cosmetic(line) if "#" in line and re.search(r"#@?[#?$%]", line) else None
            if c == "skip":
                continue
            if c:
                cosm.append(c)
                continue
            st, f = parse_network(line)
            if st == "skip":
                stats["skip " + f] += 1
                continue
            if f.get("badfilter"):
                bad.add(filter_key(f))
                stats["network: $badfilter rules"] += 1
                continue
            nets.append(f)
        per_list[path.rsplit("/", 1)[-1]] = n
    # $badfilter cancels the identical filter
    before = len(nets)
    nets = [f for f in nets if filter_key(f) not in bad]
    stats["network: removed by $badfilter"] = before - len(nets)
    # duplicates (the same filter in several lists)
    seen, uniq = set(), []
    for f in nets:
        k = filter_key(f)
        if k not in seen:
            seen.add(k)
            uniq.append(f)
    stats["network: duplicates dropped"] = len(nets) - len(uniq)
    nets = uniq

    pool = Pool()
    dom_blobs = {}

    def dom_list(lst):
        if not lst:
            return 0
        key = tuple(lst)
        if key not in dom_blobs:
            blob = struct.pack("<I", len(lst))
            for d, neg in lst:
                h = (fnv32(d) & ~3) | (2 if d.endswith(".*") else 0) | (1 if neg else 0)
                blob += struct.pack("<I", h)
            dom_blobs[key] = pool.add(blob)
        return dom_blobs[key]

    # filters are written as records later, grouped by the chain that leads to them (locality:
    # one lookup touches one or two pages); pure-host filters with equal options share a record
    shared = {}

    def fid(f):
        if f["flags"] & F_PUREHOST:
            k = (f["flags"], f["party"], f["typemask"], tuple(f["doms"] or ()), tuple(f["to"] or ()))
            if k not in shared:
                shared[k] = dict(f, pat="")
            return id(shared[k]), shared[k]
        return id(f), f

    host_chains = defaultdict(dict)
    tok_chains = defaultdict(dict)
    dom_chains = defaultdict(dict)
    docurl = {}
    notok = {}
    freq = Counter()
    for f in nets:
        if not f["flags"] & F_PUREHOST:
            for t in set(tokens_of(f)):
                freq[t] += 1
    LITERAL = re.compile(r"[a-z0-9.\-_%/=?&:;,~!@+]+")
    for f in nets:
        if f["flags"] & F_PUREHOST:
            k, g = fid(f)
            host_chains[f["host"]][k] = g
            stats["index: host table filters"] += 1
            continue
        if f["typemask"] == T["document"] and f["flags"] & F_ANCHOR_HOST and f["pat"].endswith("^") and \
                LITERAL.fullmatch(f["pat"][:-1]) and not f["doms"] and not f["to"] and f["party"] == P_ANY:
            k, g = fid(dict(f, flags=f["flags"] | F_PUREHOST, pat=""))
            docurl[f["pat"][:-1]] = g
            stats["index: document URL table (||host/path^$document)"] += 1
            continue
        toks = tokens_of(f)
        if toks:
            best = min(toks, key=lambda t: (t in URL_COMMON, len(t) < 2, freq[t], -len(t)))
            off = next(o for t, o in tokens_at(f) if t == best)
            # where the token sits in the pattern: the matcher then tries just one alignment
            f["tokoff"] = off if "*" not in f["pat"][:off] and off < 0xFFFF else 0xFFFF
            tok_chains[best][id(f)] = f
            stats["index: token-bucket filters"] += 1
        elif f["doms"] and any(not neg for _, neg in f["doms"]):
            for d, neg in f["doms"]:
                if not neg:
                    dom_chains[d][id(f)] = f
            stats["index: per-site filters (no token, domain=)"] += 1
        else:
            notok[id(f)] = f
            stats["index: no-token filters (checked for every request)"] += 1

    recs = bytearray()
    ref_of = {}

    def ref(f):
        k = id(f)
        if k not in ref_of:
            pat = f["pat"].encode()
            ref_of[k] = len(recs) // 4
            recs.extend(struct.pack("<BBHHHII", f["flags"], f["party"], f["typemask"], len(pat), f.get("tokoff", 0xFFFF),
                                    dom_list(f["doms"]), dom_list(f["to"])) + pat)
            while len(recs) % 4:
                recs.append(0)
        return ref_of[k]

    def chain_value(ch):
        refs = sorted(set(ref(f) for f in ch.values()))
        if len(refs) == 1:
            return 0x80000000 | refs[0]
        return pool.add(struct.pack(f"<I{len(refs)}I", len(refs), *refs))

    # tokens first (the hot part), then hosts, the rest
    tok_tab = hashtab([(fnv64(t), chain_value(ch)) for t, ch in sorted(tok_chains.items())])
    host_tab = hashtab([(fnv64(h), chain_value(ch)) for h, ch in host_chains.items()])
    dom_tab = hashtab([(fnv64(d), chain_value(ch)) for d, ch in dom_chains.items()])
    doc_tab = hashtab([(fnv64(u), 0x80000000 | ref(g)) for u, g in docurl.items()])
    notok_off = pool.add(struct.pack(f"<I{len(notok)}I", len(notok), *sorted(ref(f) for f in notok.values())))

    # ---- cosmetic
    generic = defaultdict(list)   # key -> selectors
    highly = []
    generic_exc = set()
    site = defaultdict(lambda: ([], []))   # host -> (selectors, exceptions)
    for c in cosm:
        if not c["doms"]:
            if c["exc"]:
                generic_exc.add(c["sel"])
                continue
            k = cosmetic_key(c["sel"])
            if k:
                generic[k].append(c["sel"])
            else:
                highly.append(c["sel"])
            continue
        pos = [d for d in c["doms"] if not d.startswith("~")]
        neg = [d[1:] for d in c["doms"] if d.startswith("~")]
        for d in pos:
            (site[d][1] if c["exc"] else site[d][0]).append(c["sel"])
        for d in neg:  # example.com,~sub.example.com##x: sub gets an exception
            if not c["exc"]:
                site[d][1].append(c["sel"])
        if not pos and neg and not c["exc"]:   # ~a.com##x: generic except on a.com
            k = cosmetic_key(c["sel"])
            (generic[k] if k else highly).append(c["sel"])
    for k in list(generic):
        generic[k] = sorted(set(x for x in generic[k] if x not in generic_exc))
        if not generic[k]:
            del generic[k]
    highly = sorted(set(x for x in highly if x not in generic_exc))
    stats["cosmetic: generic keys (class/id)"] = len(generic)
    stats["cosmetic: generic selectors keyed by class/id"] = sum(len(v) for v in generic.values())
    stats["cosmetic: highly generic (no class/id), all"] = len(highly)
    # The highly generic ones go into every page. Measured (qemu instruction counts, saved news
    # pages): all 365 of them doubled the work of a page (libcss tests an attribute
    # selector on every element of its tag, or every element at all). Kept: those on rare
    # elements only (custom elements such as amp-ad, iframe, ins, embed, object), which libcss
    # files under the tag name and never tests elsewhere.
    def cheap(x):
        m = re.match(r"^([a-zA-Z][a-zA-Z0-9-]*)(\[[^\]]*\])*$", x)
        return bool(m) and ("-" in m.group(1) or m.group(1).lower() in ("iframe", "ins", "embed", "object"))
    highly_kept = sorted((x for x in highly if cheap(x)), key=len)[:a.max_highly_generic]
    stats["cosmetic: highly generic dropped (costly on every element)"] = len(highly) - len(highly_kept)
    stats["cosmetic: highly generic kept (every page)"] = len(highly_kept)
    stats["cosmetic: site-specific hosts"] = len(site)
    stats["cosmetic: site-specific selectors"] = sum(len(v[0]) for v in site.values())
    stats["cosmetic: site-specific exceptions"] = sum(len(v[1]) for v in site.values())

    def sel_list(sels):
        offs = [pool.add(x) for x in sels]
        return pool.add(struct.pack(f"<I{len(offs)}I", len(offs), *offs))

    gen_tab = hashtab([(fnv64(k), sel_list(v)) for k, v in generic.items()])
    site_tab = hashtab([(fnv64(h), sel_list(v[0])) for h, v in site.items() if v[0]])
    sexc_tab = hashtab([(fnv64(h), sel_list(sorted(set(v[1])))) for h, v in site.items() if v[1]])
    highly_off = sel_list(highly_kept)

    # ---- layout: header | records | pool | tables
    sections = [bytes(recs), bytes(pool.buf), host_tab, tok_tab, dom_tab, doc_tab, gen_tab, site_tab, sexc_tab]
    names = ["records", "pool", "hosts", "tokens", "domains", "docurl", "generic", "site", "site_exc"]
    hdr_len = 128
    offs, pos = [], hdr_len
    for sec in sections:
        pos = (pos + 3) & ~3
        offs.append(pos)
        pos += len(sec)
    total = (pos + 3) & ~3
    body = bytearray(total)
    for o, sec in zip(offs, sections):
        body[o:o + len(sec)] = sec
    lists_sha = hashlib.sha256()
    for path in a.lists:
        with open(path, "rb") as fh:
            lists_sha.update(fh.read())
    hdr = struct.pack("<8sIIII", MAGIC, VERSION, total, 0, len(ref_of))
    hdr += struct.pack("<IIII", offs[0], len(recs), offs[1], len(pool.buf))
    hdr += struct.pack("<7I", offs[2], offs[3], offs[4], notok_off, offs[5], offs[6], offs[7])
    hdr += struct.pack("<III", offs[8], highly_off, int(time.time()))
    hdr += lists_sha.digest()[:16]
    assert len(hdr) <= hdr_len
    body[:len(hdr)] = hdr
    h = 0x811c9dc5
    for b in memoryview(body)[hdr_len:]:
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    struct.pack_into("<I", body, 16, h)
    with open(a.out, "wb") as fo:
        fo.write(body)
    sizes = dict(zip(names, [len(x) for x in sections]))
    stats["index: biggest token buckets"] = ", ".join(f"{t}={len(ch)}" for t, ch in
                                                     sorted(tok_chains.items(), key=lambda kv: -len(kv[1]))[:12])
    if a.css:
        with open(a.css, "w") as fc:
            fc.write("/* luxsurf: generic element hiding without a class/id key (compile.py) */\n")
            for s in highly_kept:
                fc.write(s + " { display: none !important; }\n")
    rep = dict(index_bytes=total, records=len(ref_of), host_entries=len(host_chains),
               token_entries=len(tok_chains), domain_entries=len(dom_chains), docurl_entries=len(docurl),
               notoken=len(notok), sections=sizes,
               lines_per_list=per_list, stats=dict(sorted(stats.items())), seconds=round(time.time() - t0, 1))
    if a.report:
        with open(a.report, "w") as fr:
            json.dump(rep, fr, indent=1)
    print(json.dumps(rep, indent=1))


if __name__ == "__main__":
    main()
