#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
QUE UNA IMAGEN DE UN IDIOMA NO ENSEÑE EL OTRO.

  python3 tools/idioma_check.py <carpeta del firmware>

POR QUE EXISTE - 16/11/2026.

Al partir el firmware en un binario por idioma, IDIOMA_ES e IDIOMA_EN
pasan a valer LOS DOS 0: son el indice del unico idioma que hay. Eso es lo
que permite que los `label[IDIOMA_ES]` sueltos sigan indexando dentro de la
tabla sin tocar ni uno.

Pero tiene un filo. Un `idioma() == IDIOMA_EN` escrito a mano -y habia dos,
para dos parejas de tablas que no pasan por tr() ni por T()- se convierte
en `0 == 0`: SIEMPRE CIERTO. La imagen espanola compila, enlaza, arranca y
enseña esas dos tablas en ingles. No falla nada; solo esta mal.

Por eso existe PAR_IDIOMA(es, en) en idioma.h, que decide al compilar. Este
guion exige que nadie vuelva a escribir la comparacion a mano.

QUE EXIGE
---------
  1. Ninguna comparacion de idioma() contra IDIOMA_ES o IDIOMA_EN fuera de
     idioma.h y idioma.c.
  2. IDIOMA_N, IDIOMA_ES e IDIOMA_EN se definen SOLO en idioma.h: si otro
     fichero los redefine, las tablas de un sitio y las de otro dejan de
     tener el mismo tamaño y eso no lo avisa nadie.
  3. Toda tabla declarada [IDIOMA_N] escribe sus filas con T(es, en), y no
     con dos valores sueltos entre llaves.

     ANADIDO EL 10/12/2026, Y NO DE ADORNO. k_pais_off[][IDIOMA_N] de
     dxcc.c llevaba 153 filas escritas `{ espanol, ingles }`. Con un
     idioma por imagen IDIOMA_N vale 1, asi que el compilador tiraba el
     segundo numero y las dos imagenes se quedaban con el primero: la
     inglesa enseñaba los 153 paises en castellano. El compilador lo
     avisaba 153 veces -"excess elements in array initializer"- y el aviso
     no rompia nada, asi que se perdia entre las lineas del make. Lo
     encontro un usuario del proyecto compilando con herramientas mas
     nuevas.

LO QUE NO PUEDE HACER
---------------------
No compila las variantes. Eso lo hace `make idiomas`, que ademas es lo que
produce las imagenes, asi que no se puede olvidar sin quedarse sin entrega.
"""
import os
import re
import sys

CMP = re.compile(r'idioma\s*\(\s*\)\s*(?:==|!=)\s*IDIOMA_(?:ES|EN)')
# Una tabla de dos idiomas: `tipo nombre[][IDIOMA_N] ... = {`
TABLA = re.compile(r'\[\s*\]\s*\[\s*IDIOMA_N\s*\]')
# Una fila escrita a mano: abre llave, dos cosas separadas por coma, cierra.
FILA = re.compile(r'^\s*\{[^{}]*,[^{}]*\}\s*,')
DEF = re.compile(r'(?m)^\s*#\s*define\s+(IDIOMA_(?:N|ES|EN))\b')
LIBRES = ('idioma.h', 'idioma.c')


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    raiz = sys.argv[1]
    mal = []
    n = 0

    for base in ('User', os.path.join('deepsdr-ui', 'gfx2')):
        d = os.path.join(raiz, base)
        if not os.path.isdir(d):
            continue
        for f in sorted(os.listdir(d)):
            if not f.endswith(('.c', '.h')):
                continue
            ruta = os.path.join(d, f)
            txt = open(ruta, encoding='utf-8', errors='replace').read()
            n += 1
            if f in LIBRES:
                continue
            for i, l in enumerate(txt.splitlines(), 1):
                if CMP.search(l):
                    mal.append('%s:%d  compara idioma() a mano' % (ruta, i))
            for m in DEF.finditer(txt):
                mal.append('%s  redefine %s' % (ruta, m.group(1)))

            # Las filas de una tabla [IDIOMA_N], hasta el `};` que la cierra.
            lineas = txt.splitlines()
            dentro = False
            for i, l in enumerate(lineas, 1):
                if dentro:
                    if l.startswith('};'):
                        dentro = False
                    elif FILA.match(l):
                        mal.append('%s:%d  fila a mano en una tabla '
                                   '[IDIOMA_N]: usa T(es, en)' % (ruta, i))
                elif TABLA.search(l) and l.rstrip().endswith('{'):
                    dentro = True

    print('  %d ficheros mirados' % n)
    if mal:
        for x in mal:
            print('    %s' % x)
        print('\n  %d sitio(s) MAL. Con un solo idioma los dos indices valen 0,' % len(mal))
        print('  asi que esa comparacion es siempre cierta y la imagen')
        print('  espanola enseñaria ingles. Usa PAR_IDIOMA(es, en).')
        return 1
    print('  nadie compara el idioma a mano, ni redefine sus constantes,')
    print('  ni escribe a mano una fila de una tabla de dos idiomas  ok')
    return 0


if __name__ == '__main__':
    sys.exit(main())
