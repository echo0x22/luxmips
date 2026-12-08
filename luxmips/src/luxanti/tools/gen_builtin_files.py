#!/usr/bin/env python3
"""Generate Luanti's builtin_files.cpp (sha256 of the builtin Lua files), like
cmake/Modules/HashBuiltinFiles.cmake does in Luanti's own build.
usage: gen_builtin_files.py LUANTI_SRC OUT.cpp"""
import hashlib, os, re, sys

src, out = sys.argv[1], sys.argv[2]
base = os.path.join(src, "builtin")
files = ["init.lua"]
for d in sorted(os.listdir(base)):	# every builtin CMakeLists.txt lists its files relative to builtin/
    for root, dirs, names in sorted(os.walk(os.path.join(base, d))):
        if "CMakeLists.txt" in names:
            sub = open(os.path.join(root, "CMakeLists.txt")).read()
            files += re.findall(r"^\s*([\w./-]+\.(?:lua|json))\s*$", sub, re.M)
entries = []
for rel in files:
    h = hashlib.sha256(open(os.path.join(base, rel), "rb").read()).hexdigest()
    entries.append(f'{{"{rel}"sv, "{h}"sv}}')
tmpl = open(os.path.join(src, "src", "builtin_files.cpp.in")).read()
open(out, "w").write(tmpl.replace("@BUILTIN_SHA256S_INITIALIZER_LIST@", ",\n".join(entries)))
