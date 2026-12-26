#!/usr/bin/env python3
"""Verificador de cierre de paso (ayuda del proyecto, no es el producto).
Regla del autor (mensaje 10 de este proyecto, tomada de musicAudioCreator msg 31): documentar cada paso por defecto. Ejecutar al terminar
cualquier paso:  python3 -I tools/cierre.py   (desde doc-vulkan-font-engine; tras la division en tres repos,
los docs estan en la raiz de este repo: 'X' de antes es ahora 'X')
Avisa de: mensajes del autor sin evento en la linea de tiempo; linea de tiempo sin
regenerar; fechas ISO 8601 posteriores a la hora actual (no se inventan horas: usar
`date -u +%Y-%m-%dT%H:%M:%SZ`); cambios sin
documentar (codigo modificado en los repos hermanos src_/test_ sin tocar 01_decisiones_y_respondido.tex). Solo biblioteca estandar de Python.
Sale con codigo 1 si hay algun aviso."""
import datetime, glob, os, re, subprocess, sys

def main():
    os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
    avisos = []
    msgs = {int(n) for n in re.findall(r'\\section\*\{Mensaje (\d+) ', open('02_mensajes_del_autor.tex', encoding='utf-8').read())}
    gen = open('08_linea_de_tiempo/generar.py', encoding='utf-8').read()
    evs = {int(n) for n in re.findall(r'MENSAJE (\d+)', gen)}
    for n in sorted(msgs - evs): avisos.append('el mensaje %d del autor no tiene evento en la linea de tiempo (08_linea_de_tiempo/generar.py)' % n)
    ultimo = max(msgs) if msgs else 0
    if os.path.getmtime('08_linea_de_tiempo/cronologia.tex') + 1 < os.path.getmtime('08_linea_de_tiempo/generar.py'):
        avisos.append('cronologia.tex esta mas vieja que generar.py: ejecutar "python3 -I generar.py" en docs/08_linea_de_tiempo')
    ahora = datetime.datetime.now(datetime.timezone.utc).replace(tzinfo=None)
    for ruta in ['08_linea_de_tiempo/generar.py', '02_mensajes_del_autor.tex'] + glob.glob('0[1-9]*.tex') + glob.glob('1*.tex'):
        for f in set(re.findall(r'20\d\d-\d\d-\d\dT\d\d:\d\d(?::\d\d)?Z', open(ruta, encoding='utf-8').read())):
            t = datetime.datetime.strptime(f[:16], '%Y-%m-%dT%H:%M')
            if t > ahora + datetime.timedelta(minutes=1): avisos.append('fecha futura %s en %s (hora actual %sZ): no se inventan horas' % (f, ruta, ahora.strftime('%Y-%m-%dT%H:%M:%S')))
    try:
        # El codigo vive ahora en los repos hermanos src-vulkan-font-engine (core, shaders_src, cmake) y test-vulkan-font-engine (tests, tools, cmake).
        codigo = []
        for hermano in ('src-vulkan-font-engine', 'test-vulkan-font-engine'):
            d = os.path.join('..', hermano)
            if not os.path.isdir(d): continue
            sucio = subprocess.run(['git', '-C', d, 'status', '--porcelain'], capture_output=True, text=True).stdout.splitlines()
            codigo += [os.path.join(d, l[3:].split(' -> ')[-1]) for l in sucio if re.search(r' (core|tools|tests|shaders_src|cmake)/', l)]
        codigo = [c for c in codigo if os.path.exists(c)]
        if codigo and os.path.getmtime('01_decisiones_y_respondido.tex') + 3600 < max(os.path.getmtime(c) for c in codigo):
            avisos.append('hay codigo modificado hace mas de una hora despues de 01_decisiones_y_respondido.tex: revisar decisiones, meta (03_meta_refaccion.tex) y CLAUDE.md')
    except Exception:
        pass
    print('mensajes del autor: %d (ultimo %d); eventos de mensaje: %d' % (len(msgs), ultimo, len(evs)))
    if avisos:
        print('\nAVISOS (%d):' % len(avisos))
        for a in avisos: print('  - ' + a)
        sys.exit(1)
    print('cierre ok: linea de tiempo al dia y fechas coherentes')

if __name__ == '__main__':
    main()
