#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
QUE LA TABLA DE MODULOS NO RESUCITE DATOS QUE NADIE USA.

  python3 tools/tabla_mod_check.py [User]

POR QUE EXISTE - 10/12/2026, y costo 5.592 bytes.

modulo_tabla[] exporta punteros para que un modulo encuentre cosas del
firmware. Parece gratis: un puntero son cuatro bytes.

No lo es. El enlazador va con --gc-sections, o sea que tira todo dato al
que no apunte nadie. Nombrar algo en esta tabla ES apuntarle. Si ese dato
no lo usaba ya el firmware por su cuenta, nombrarlo aqui no cuesta cuatro
bytes: lo resucita ENTERO.

Paso con font_rain_16. La fuente de la lluvia se saco de esta flash el
17/10 por grande -se fue a BD.BIN, y splash_fuente.c la lee de alli-. El
09/12 entro en esta tabla con un comentario que decia que "añadirlas
cuesta doce bytes". Costo 5.592: la misma fuente dos veces, y la de la
flash sin que la leyera nadie.

QUE EXIGE
---------
Que todo simbolo nombrado en modulo_tabla este usado en algun .c que NO
sea modulo.c. O sea: que la tabla exporte lo que el firmware ya tiene,
nunca lo que solo tiene por exportarlo.

LO QUE NO PUEDE HACER
---------------------
Mira nombres en el fuente, no referencias reales del enlazador. Un
simbolo nombrado solo dentro de un #if apagado contaria como usado. Lo
que cubre es el caso que paso, que es el barato: exportar algo que en
este arbol no usa nadie mas.
"""
import os
import re
import sys


def main(raiz):
    mc = os.path.join(raiz, 'modulo.c')
    try:
        src = open(mc, encoding='utf-8').read()
    except OSError as e:
        print('  no puedo leer %s (%s)   MAL' % (mc, e))
        return 1

    m = re.search(r'modulo_tabla[^=]*=\s*\{(.*?)\n\};', src, re.S)
    if not m:
        print('  no encuentro modulo_tabla en %s   MAL' % mc)
        return 1

    exportados = re.findall(r'&\s*([A-Za-z_][A-Za-z0-9_]*)', m.group(1))
    if not exportados:
        print('  modulo_tabla no exporta nada: nada que comprobar  ok')
        return 0

    otros = {}
    for d, _, fs in os.walk(raiz):
        for f in fs:
            if f.endswith('.c') and f != 'modulo.c':
                r = os.path.join(d, f)
                t = open(r, encoding='utf-8', errors='replace').read()
                # Sin comentarios: splash.c NOMBRA font_rain_16 en su
                # comentario para contar que ya NO la usa, y eso daria el
                # visto bueno a lo que este banco existe para cazar.
                t = re.sub(r'/\*.*?\*/', ' ', t, flags=re.S)
                t = re.sub(r'//[^\n]*', ' ', t)
                otros[r] = t

    fallos = []
    for nom in exportados:
        # DEFINIR NO ES USAR, y esta es la linea entera del banco.
        #
        # font_rain_16 esta definida en fonts_data.c como las demas
        # fuentes. Contar esa definicion como uso daba verde a todo y
        # dejaba pasar justo lo que paso. Asi que el fichero que la
        # DEFINE se saca del recuento: lo que se busca es alguien que la
        # lea.
        usan = []
        for r, t in otros.items():
            define = re.search(r'^[A-Za-z_][^;=({]*\b%s\b\s*(?:\[[^\]]*\])?\s*='
                               % re.escape(nom), t, re.M)
            if define:
                continue
            if re.search(r'\b%s\b' % re.escape(nom), t):
                usan.append(os.path.basename(r))
        if usan:
            print('  %-20s lo usa %s   ok'
                  % (nom, ', '.join(sorted(usan)[:3])
                     + (' y %d mas' % (len(usan)-3) if len(usan) > 3 else '')))
        else:
            fallos.append(nom)
            print('  %-20s NO lo lee nadie mas   MAL' % nom)

    print('')
    if fallos:
        for nom in fallos:
            print('  MAL: modulo_tabla exporta %s y en este arbol no lo usa' % nom)
            print('       nadie mas. Eso no cuesta un puntero: resucita el dato')
            print('       entero. O lo usa el firmware, o fuera de la tabla.')
        return 1
    print('  la tabla de modulos, en verde: %d simbolo(s), todos ya en uso.'
          % len(exportados))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'User'))
