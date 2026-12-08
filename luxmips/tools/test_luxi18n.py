#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Test luxmips/src/luxi18n.h on the host: build test_luxi18n.c (with -Werror and the sanitizers),
then check the language choice, the English fallback, escapes, and that every Arabic text of
LuxMenu's catalog comes out exactly as luxi18n.visual() (= luxmenu gfx.c) shapes it.
usage: test_luxi18n.py   (exit 0 = pass)"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import luxi18n  # noqa: E402

SRC = os.path.join(HERE, "..", "src")
fails = 0


def check(ok, what):
    global fails
    if not ok:
        fails += 1
        print("FAIL", what)


def run(binary, root, lang, domain, keys):
    env = dict(os.environ, LUXMIPS_ROOT=root)
    env.pop("LUXMIPS_LANG", None)
    if lang is not None:
        env["LUXMIPS_LANG"] = lang
    out = subprocess.run([binary, domain], input="\n".join(keys) + "\n", capture_output=True, text=True,
                         env=env, check=True).stdout.split("\n")
    head, rows = out[0], {}
    for line in out[1:]:
        if "\t" in line:
            k, v = line.split("\t", 1)
            rows[k] = v.replace("\\n", "\n")
    return head, rows


def main():
    tmp = tempfile.mkdtemp(prefix="luxi18n-")
    try:
        binary = os.path.join(tmp, "t")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", SRC, "-o", binary, os.path.join(SRC, "test_luxi18n.c")], check=True)
        root = os.path.join(tmp, "root")
        d = os.path.join(root, "usr/share/luxmips/lang/t")
        os.makedirs(d)
        os.makedirs(os.path.join(root, "var/lib/luxmips"))
        with open(os.path.join(d, "en.lang"), "w") as f:
            f.write("# test\n@code = en\n@rtl = 0\na = Apple\nb = Two\\nlines\nonly_en = English only\n  spaced  =  x y  \n")
        with open(os.path.join(d, "de.lang"), "w") as f:
            f.write("@code = de\na = Apfel\nb = Zwei\\nZeilen\n")
        shutil.copy(os.path.join(SRC, "luxmenu/lang/ar.lang"), os.path.join(root, "usr/share/luxmips/lang/ar.lang"))
        shutil.copy(os.path.join(SRC, "luxmenu/lang/en.lang"), os.path.join(root, "usr/share/luxmips/lang/en.lang"))

        head, r = run(binary, root, None, "t", ["a", "only_en", "nope"])
        check(head == "open=0 lang=en rtl=0", "no language set: English (%s)" % head)
        check(r == {"a": "Apple", "only_en": "English only", "nope": "nope"}, "English texts %s" % r)
        with open(os.path.join(root, "var/lib/luxmips/lang"), "w") as f:
            f.write("de\n")
        head, r = run(binary, root, None, "t", ["a", "b", "only_en", "spaced"])
        check(head == "open=0 lang=de rtl=0", "the stored language (%s)" % head)
        check(r == {"a": "Apfel", "b": "Zwei\nZeilen", "only_en": "English only", "spaced": "x y"}, "German, fallback, escapes %s" % r)
        head, r = run(binary, root, "xx", "t", ["a"])
        check(head == "open=0 lang=en rtl=0" and r["a"] == "Apple", "an unknown language reads as English (%s)" % head)
        head, r = run(binary, root, "../../etc", "t", ["a"])
        check(head == "open=0 lang=en rtl=0", "a code with a path in it is refused (%s)" % head)

        _, ar = luxi18n.parse(os.path.join(SRC, "luxmenu/lang/ar.lang"))
        head, r = run(binary, root, "ar", "", sorted(ar))
        check(head == "open=0 lang=ar rtl=1", "Arabic, LuxMenu's own catalog (%s)" % head)
        n = 0
        for k, v in ar.items():
            want = luxi18n.visual(v)
            n += 1
            check(r.get(k) == want, "ar %s: %r != %r" % (k, r.get(k), want))
        check(n > 300, "Arabic texts compared: %d" % n)

        # printf: formatting LX()'s positional text must give what LuxMenu draws when it formats the
        # logical text first and shapes after (gfx.c), for every Arabic text with conversions
        conv = re.compile(r"%(?:%|[-+# 0]*\d*(?:\.\d+)?[lhz]*[diuoxXfFeEgGcsp])")
        npf = 0
        for k, v in ar.items():
            specs = [m.group(0) for m in conv.finditer(v) if m.group(0) != "%%"]
            if not specs:
                continue
            args = [("W%d" % i) if s[-1] == "s" else 100 + i for i, s in enumerate(specs)]
            strip = lambda f: conv.sub(lambda m: re.sub(r"[lhz]", "", m.group(0)), f)   # Python's % has no %lu
            want = luxi18n.visual_menu(strip(v) % tuple(args))
            got = re.sub(r"%(\d+)\$([^%]*?[diuoxXfFeEgGcsp])|%%",
                         lambda m: "%" if m.group(0) == "%%" else ("%" + re.sub(r"[lhz]", "", m.group(2))) % args[int(m.group(1)) - 1],
                         r.get(k, ""))
            npf += 1
            check(got == want, "ar %s printf: %r != %r" % (k, got, want))
        check(npf > 5, "Arabic texts with conversions: %d" % npf)
        two = [k for k, v in ar.items() if len([m for m in conv.finditer(v) if m.group(0) != "%%"]) >= 2]
        print("luxi18n: %d Arabic texts with printf conversions (%d with two or more) format like LuxMenu" % (npf, len(two)))
        print("luxi18n: %d Arabic texts identical to the reference shaping; %s" % (n, "FAILED" if fails else "pass"))
    finally:
        shutil.rmtree(tmp)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
