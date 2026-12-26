#!/usr/bin/env python3
"""Sweep every src_* repository: each submodule URL must be a new src_* repository of the author or a
known third party; declared submodules must equal gitlinks. Usage: python3 -I tools/barrido_submodulos.py [dir]"""
import re, subprocess, sys, pathlib
root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/home/nerio/pkg_t30/split/minervarr")
ALLOWED_OLD = {"fonts"}   # author decision 2026-12-25: data repository, stays as is
bad = 0
for repo in sorted(root.glob("src_*")):
    gm = repo / ".gitmodules"
    links = subprocess.run(["git", "-C", str(repo), "ls-files", "-s"], capture_output=True, text=True).stdout
    paths = {l.split("\t")[1] for l in links.splitlines() if l.startswith("160000")}
    if not gm.exists():
        if paths: print("MAL", repo.name, "gitlinks sin .gitmodules:", sorted(paths)); bad += 1
        continue
    text = gm.read_text()
    decl = dict(re.findall(r"path\s*=\s*(\S+)\s*\n\s*url\s*=\s*(\S+)", text))
    if set(decl) != paths:
        print("MAL", repo.name, "declarados != gitlinks:", sorted(set(decl) ^ paths)); bad += 1
    for p, u in decl.items():
        m = re.match(r"https://(?:github\.com|codeberg\.org)/minervarr/([^/.]+)(?:\.git)?$", u)
        if m and not m.group(1).startswith("src_") and m.group(1) not in ALLOWED_OLD:
            print("MAL", repo.name, p, "->", u, "(repositorio antiguo)"); bad += 1
print("barrido:", "OK, sin dependencias de repositorios antiguos" if not bad else "%d problema(s)" % bad)
sys.exit(1 if bad else 0)
