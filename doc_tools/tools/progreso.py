#!/usr/bin/env python3
"""Count done/pending steps of docs/10_mapa_de_ruta.tex and write the totals
into the block between the PROGRESO markers. Usage: python3 -I tools/progreso.py"""
import re, sys, pathlib
doc = pathlib.Path(__file__).resolve().parent.parent / "docs" / "10_mapa_de_ruta.tex"
text = doc.read_text(encoding="utf-8")
sec, rows, order = None, {}, []
for line in text.splitlines():
    m = re.match(r"\\section\*\{(\d+)\.\s*(.*)\}", line)
    if m:
        sec = "%s. %s" % (m.group(1), re.split(r"[:(]", m.group(2))[0].strip()); continue
    if sec is None: continue
    d = len(re.findall(r"^\s*\\item\[\\hecho\]|^\\hecho &", line))
    p = len(re.findall(r"^\s*\\item\[\\pend\]|^\\pend &", line))
    if d or p:
        if sec not in rows: rows[sec] = [0, 0]; order.append(sec)
        rows[sec][0] += d; rows[sec][1] += p
done = sum(v[0] for v in rows.values()); pend = sum(v[1] for v in rows.values()); total = done + pend
pct = (100.0 * done / total) if total else 0.0
body = ["% PROGRESO-INICIO (generado por tools/progreso.py; no editar a mano)",
        "\\textbf{Hecho: %d de %d pasos (%.0f\\,\\%%). Faltan %d.}" % (done, total, pct, pend),
        "\\begin{itemize}[leftmargin=1.2em,nosep]"]
for s in order:
    d, p = rows[s]
    body.append("  \\item %s: %d de %d%s" % (s.replace("&", "\\&"), d, d + p, "" if p else " \\hecho"))
body += ["\\end{itemize}", "% PROGRESO-FIN"]
new = re.sub(r"% PROGRESO-INICIO.*?% PROGRESO-FIN", lambda m: "\n".join(body), text, flags=re.S)
if new == text and "PROGRESO-INICIO" not in text:
    sys.exit("faltan los marcadores PROGRESO-INICIO/PROGRESO-FIN en %s" % doc)
doc.write_text(new, encoding="utf-8")
print("hecho %d de %d (%.0f%%), faltan %d" % (done, total, pct, pend))
