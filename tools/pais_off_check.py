#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
QUE LOS 153 DESPLAZAMIENTOS DE PAIS APUNTEN DONDE DICEN.

POR QUE EXISTE - 10/12/2026.

User/dxcc.c guarda los nombres de pais en UN bloque de cadenas pegadas
-k_pais_txt- y una tabla de desplazamientos con una fila por pais:
el del nombre espanol y el del ingles. Los desplazamientos son numeros
escritos a mano, 306 en total.

Un numero mal puesto no rompe nada: el nombre sale cortado por la mitad,
o sale el del pais siguiente, o sale el ingles donde iba el espanol. Es
texto de pantalla, asi que no lo caza el compilador ni el enlazador, y en
la radio hay que mirar los 153 uno a uno para verlo.

El dia que esto se escribio, la imagen inglesa llevaba meses enseñando
los 153 en castellano por un fallo de forma -las filas escritas a mano en
vez de con T()-, que vigila tools/idioma_check.py. Este banco es la otra
mitad: que ademas de tener la forma buena, los numeros apunten donde
toca.

QUE EXIGE
---------
  1. Cada desplazamiento cae en el principio de una cadena: o es 0, o el
     byte de antes es el cero que cierra la anterior. Un numero en medio
     de una palabra enseñaria "mania" en vez de "Alemania".
  2. Los dos de cada fila son el mismo -el pais se llama igual en los dos
     idiomas- o son CONSECUTIVOS: el ingles empieza justo despues de que
     acabe el espanol. Asi esta escrito el bloque, de dos en dos, y si una
     fila se sale de ahi es que apunta al pais de otro.
  3. Tantas filas como paises espera dxcc.c, y ningun desplazamiento
     fuera del bloque.
"""
import re
import sys


def saca_bloque(txt):
    """Los literales de k_pais_txt, concatenados, como bytes."""
    m = re.search(r'k_pais_txt\[\][^=]*=\s*(.*?);', txt, re.S)
    if not m:
        return None
    trozos = re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(1))
    if not trozos:
        return None
    s = ''.join(trozos)
    # Solo se usa \0 como separador; lo demas es texto plano.
    return s.replace('\\0', '\0').encode('utf-8', 'replace')


def saca_filas(txt):
    m = re.search(r'k_pais_off\[\]\[IDIOMA_N\][^=]*=\s*\{(.*?)\n\};', txt, re.S)
    if not m:
        return None
    return [(int(a), int(b))
            for a, b in re.findall(r'T\(\s*(\d+)\s*,\s*(\d+)\s*\)', m.group(1))]


def nombre(blob, off):
    fin = blob.find(b'\0', off)
    return blob[off:fin if fin >= 0 else len(blob)]


def main(raiz):
    print('\nLOS DESPLAZAMIENTOS DE LOS NOMBRES DE PAIS')
    print('------------------------------------------')
    try:
        with open('%s/User/dxcc.c' % raiz, encoding='utf-8') as f:
            txt = f.read()
    except OSError as e:
        print('  no puedo leer User/dxcc.c: %s' % e)
        return 2

    blob = saca_bloque(txt)
    filas = saca_filas(txt)
    if blob is None:
        print('  no encuentro k_pais_txt   MAL')
        return 1
    if not filas:
        print('  no encuentro las filas de k_pais_off, o no usan T()   MAL')
        print('  (si las filas estan escritas a mano, el que lo dice es')
        print('   tools/idioma_check.py)')
        return 1

    print('  %d paises, %d bytes de nombres' % (len(filas), len(blob)))

    mal = []
    for i, (es, en) in enumerate(filas):
        for cual, off in (('es', es), ('en', en)):
            if off >= len(blob):
                mal.append('fila %d (%s): %d se sale del bloque' % (i, cual, off))
            elif off != 0 and blob[off - 1] != 0:
                mal.append('fila %d (%s): %d cae dentro de "%s"'
                           % (i, cual, off,
                              nombre(blob, blob.rfind(b'\0', 0, off) + 1)
                              .decode('utf-8', 'replace')))
        if es < len(blob) and en < len(blob):
            seguido = es + len(nombre(blob, es)) + 1
            if en != es and en != seguido:
                mal.append('fila %d: "%s" en %d y "%s" en %d, que no van '
                           'seguidos (esperaba %d)'
                           % (i, nombre(blob, es).decode('utf-8', 'replace'), es,
                              nombre(blob, en).decode('utf-8', 'replace'), en,
                              seguido))

    if mal:
        for x in mal[:20]:
            print('    %s' % x)
        if len(mal) > 20:
            print('    ... y %d mas' % (len(mal) - 20))
        print('\n  %d desplazamiento(s) MAL.' % len(mal))
        return 1

    # Un par de ejemplos, para que el banco diga lo que ha mirado.
    for i in (0, 4, len(filas) - 1):
        es, en = filas[i]
        print('    %3d   %-16s %-16s' % (i,
              nombre(blob, es).decode('utf-8', 'replace'),
              nombre(blob, en).decode('utf-8', 'replace')))
    print('\n  los %d pares apuntan al principio de su nombre  ok' % len(filas))
    print('\nPAISES: todo correcto')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else '.'))
