#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
GENERA EL ARBOL EN RUSO A PARTIR DEL NUESTRO.

  python3 tools/ru_traduce.py <carpeta destino>

POR QUE ASI Y NO CON UNA TERCERA RANURA - 10/12/2026.

La radio lleva los textos en pares: T("espanol", "english"), y la imagen
se compila con UN SOLO idioma dentro (IDIOMA_UNICO_ES o _EN). Para sacar
una imagen en ruso habia dos caminos:

  1. Anadir una tercera ranura, T(es, en, ru). Son 893 sitios que tocar
     en el arbol, cada linea mas larga, y 182 de ellos tendrian que
     llevar el ingles repetido porque no hay ruso. Todo eso para que, al
     compilar, dos de las tres ranuras se tiren.

  2. GENERAR UNA COPIA del arbol con el ruso puesto donde va el espanol, y
     compilarla con IDIOMA_UNICO_ES. Cero sitios que tocar.

Se ha hecho la segunda, que ademas es exactamente lo que hizo el
colaborador en su arbol: T("Аналог", "Analogue").

LA CLAVE DE LA TRADUCCION ES LA CADENA INGLESA, no la espanola. El
ingles es lo unico que no cambia entre su arbol y el nuestro: el espanol
lo reescribimos a menudo, y una clave que se mueve es una traduccion que
se pierde en silencio.

LO QUE NO TIENE RUSO SE QUEDA EN INGLES, no en espanol. Una pantalla rusa
con una frase en castellano no la entiende nadie; en ingles, si. Y se
cuenta cuantas son, para que no se nos olvide que estan.

ESTO NO TRADUCE NADA: solo coloca lo que hay en tools/datos/ru.tsv. Si
falta una cadena, falta, y sale en la cuenta. Inventarse ruso seria
escribir en la pantalla de alguien un idioma que aqui no se puede
comprobar.
"""
import io
import os
import re
import shutil
import sys

AQUI = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TABLA = os.path.join(AQUI, 'tools', 'datos', 'ru.tsv')

# Los dos envoltorios que llevan el par. El regex es el mismo que usa
# tools/ru_extrae.py, a proposito: lo que uno saca es lo que el otro pone.
PAR = re.compile(r'\b(T|tr)\(\s*"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*\)')


def lee_tabla():
    ru = {}
    with io.open(TABLA, encoding='utf-8') as f:
        for l in f:
            if l.startswith('#') or '\t' not in l:
                continue
            en, r = l.rstrip('\n').split('\t', 1)
            ru[en] = r
    return ru


def main(destino):
    ru = lee_tabla()
    origen = os.path.join(AQUI, 'User')
    if os.path.isdir(destino):
        shutil.rmtree(destino)
    os.makedirs(destino)

    puestas = faltan = 0
    sin = []

    for nombre in sorted(os.listdir(origen)):
        src = os.path.join(origen, nombre)
        dst = os.path.join(destino, nombre)
        if not os.path.isfile(src):
            continue
        if not nombre.endswith(('.c', '.h')):
            shutil.copy2(src, dst)
            continue

        s = io.open(src, encoding='utf-8', errors='surrogateescape').read()

        def cambia(m):
            global_puestas = None            # solo para que el linter calle
            env, _es, en = m.group(1), m.group(2), m.group(3)
            r = ru.get(en)
            if r is None:
                sin.append(en)
                r = en                       # sin ruso: ingles, no espanol
            return '%s("%s", "%s")' % (env, r, en)

        antes = len(sin)
        s2 = PAR.sub(cambia, s)
        faltan += len(sin) - antes
        puestas += len(PAR.findall(s)) - (len(sin) - antes)
        io.open(dst, 'w', encoding='utf-8',
                errors='surrogateescape', newline='').write(s2)

    print('  arbol en ruso en %s' % destino)
    print('    %d cadenas con ruso puesto' % puestas)
    print('    %d sin ruso, se quedan en ingles' % faltan)
    if faltan:
        unicas = sorted(set(sin))
        print('    (%d distintas; la lista en %s)'
              % (len(unicas), os.path.join(destino, 'SIN_RUSO.txt')))
        io.open(os.path.join(destino, 'SIN_RUSO.txt'), 'w',
                encoding='utf-8').write('\n'.join(unicas) + '\n')
    return 0


if __name__ == '__main__':
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(2)
    sys.exit(main(sys.argv[1]))
