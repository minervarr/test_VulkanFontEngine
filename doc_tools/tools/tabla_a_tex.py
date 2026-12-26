#!/usr/bin/env python3
"""Turn TABLA_VERIFICACION.txt (one row per verification, 11 fields separated by ' | ') into
docs/09_tabla_verificacion.tex. The LAST row of each project wins (re-verifications append).
Usage: python3 -I tools/tabla_a_tex.py <TABLA_VERIFICACION.txt> <out.tex>"""
import sys, re
def esc(s):
    s = s.replace("\\", "\\textbackslash{}")
    for a, b in (("&", "\\&"), ("%", "\\%"), ("$", "\\$"), ("#", "\\#"), ("_", "\\_"), ("{", "\\{"), ("}", "\\}"), ("~", "\\~{}"), ("^", "\\^{}")):
        s = s.replace(a, b)
    return s.replace("\\textbackslash\\{\\}", "\\textbackslash{}")
rows = {}
order = []
for line in open(sys.argv[1], encoding="utf-8"):
    f = [x.strip() for x in line.rstrip("\n").split(" | ")]
    if len(f) != 11 or f[0] == "Nombre": continue
    if f[0] not in rows: order.append(f[0])
    rows[f[0]] = f
o = []
o.append(r"""\documentclass[10pt,a4paper]{article}
\usepackage[utf8]{inputenc}\usepackage[T1]{fontenc}\usepackage[spanish]{babel}
\usepackage[landscape,margin=1.5cm]{geometry}\usepackage{longtable,array,hyperref}
\begin{document}
\section*{Tabla de verificaci\'on del reparto en tres repositorios}
Generada con \texttt{tools/tabla\_a\_tex.py} desde \texttt{TABLA\_VERIFICACION.txt} (agentes verificadores, clon limpio desde GitHub en una carpeta nueva por proyecto). Cuando un proyecto tiene varias filas (reverificaci\'on tras un commit extra) vale la \'ultima. Cada fila: repositorios \texttt{src\_}, \texttt{doc\_} y \texttt{test\_} (privados, autor \texttt{nava}), \texttt{ctest} en la l\'inea base (original) y en el clon limpio. Diferencias y lo no comprobado: secci\'on 3.
\bigskip
\section*{1. Resumen}
\small
\begin{longtable}{@{}p{2.8cm}p{1.5cm}p{1.5cm}p{1.5cm}p{1.8cm}p{6cm}p{8cm}@{}}
\textbf{Proyecto}&\textbf{src}&\textbf{doc}&\textbf{test}&\textbf{commits}&\textbf{ctest l\'inea base}&\textbf{ctest clon limpio}\\\hline\endhead""")
for n in order:
    f = rows[n]
    o.append("&".join([esc(n), esc(f[2][:8]), esc(f[4][:8]), esc(f[6][:8]), esc(f[7]), esc(f[8]), esc(f[9])]) + "\\\\\\hline")
o.append(r"""\end{longtable}
\newpage\section*{2. URLs y SHA completos}
\small
\begin{longtable}{@{}p{2.6cm}p{11cm}p{12cm}@{}}
\textbf{Proyecto}&\textbf{Repositorio (URL)}&\textbf{SHA del commit}\\\hline\endhead""")
for n in order:
    f = rows[n]
    for i, (u, s) in enumerate(((1, 2), (3, 4), (5, 6))):
        o.append("%s&\\texttt{%s}&\\texttt{%s}\\\\" % (esc(n) if i == 0 else "", esc(f[u]), esc(f[s])))
    o.append("\\hline")
o.append(r"""\end{longtable}
\newpage\section*{3. Diferencias contra la l\'inea base y lo no comprobado}
\small
\begin{itemize}""")
for n in order:
    o.append("\\item \\textbf{%s}: %s" % (esc(n), esc(rows[n][10])))
o.append("\\end{itemize}\n\\end{document}")
open(sys.argv[2], "w", encoding="utf-8").write("\n".join(o) + "\n")
print(len(order), "proyectos")
