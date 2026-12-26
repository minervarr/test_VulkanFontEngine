#!/usr/bin/env python3
"""Per-repository final review (read-only). For every src_/doc_/test_ repo of the work tree:
remote == local, clean tree, commit count, author, no secret-looking files, LICENSE presence (src_),
README/CLAUDE.md presence (doc_), root CMakeLists (test_). Usage: python3 -I tools/revision_repos.py [dir]"""
import subprocess, sys, pathlib, re
root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/home/nerio/pkg_t30/split/minervarr")
def g(r, *a): return subprocess.run(["git", "-C", str(r), *a], capture_output=True, text=True).stdout.strip()
SEC = re.compile(r"\.(jks|keystore|p12|pfx)$|(^|/)keystore\.properties$|(^|/)\.env$|id_rsa", re.I)
bad, nolic, tot = [], [], 0
for r in sorted(p for p in root.iterdir() if p.name.startswith(("src_", "doc_", "test_")) and (p / ".git").exists()):
    tot += 1; pr = []
    loc = g(r, "rev-parse", "HEAD"); rem = g(r, "ls-remote", "origin", "main").split("\t")[0]
    if loc != rem: pr.append("local!=remoto")
    if g(r, "status", "--short"): pr.append("arbol sucio")
    if set(g(r, "log", "--format=%an <%ae>").splitlines()) != {"nava <nava@noreply.com>"}: pr.append("autor")
    if re.search(r"Co-Authored|Claude", g(r, "log", "--format=%B")): pr.append("trailer")
    files = g(r, "ls-files").splitlines()
    if any(SEC.search(f) and not f.endswith(".example") and "cacert" not in f for f in files): pr.append("posible secreto")
    k = r.name.split("_")[0]
    if k == "src" and not any(f.upper().startswith("LICENSE") or f.upper().startswith("COPYING") for f in files if "/" not in f): nolic.append(r.name)
    if k == "doc" and not any(f in ("README.md", "CLAUDE.md", "AGENTS.md", "SUMMARY.tex") for f in files): pr.append("doc sin README/CLAUDE")
    if k == "test" and "CMakeLists.txt" not in files: pr.append("test sin CMakeLists raiz")
    if pr: bad.append((r.name, pr))
print("repos revisados:", tot)
print("con problemas:", bad if bad else "ninguno")
print("src_ sin LICENSE en la raiz (%d):" % len(nolic), " ".join(nolic))
