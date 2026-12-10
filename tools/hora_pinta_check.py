#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
QUE NINGUNA RAMA DE LA PANTALLA DE LA HORA SE QUEDE SIN PINTAR.

  python3 tools/hora_pinta_check.py <User/main.c>

POR QUE EXISTE - 15/11/2026.

hora_poll() reparte entre tres ramas segun la emisora, y cada una rellena
la misma estructura de pantalla:

  s_hora_emisora == HORA_RDS  ->  hora_poll_rds()
  hora_es_rwm(...)            ->  hora_poll_rwm()
  el resto                    ->  el cuerpo de hora_poll()

Las dos primeras acaban en `return`, asi que CADA UNA tiene que dibujar por
su cuenta. hora_poll_rwm() se escribio copiando la estructura de la de RDS
y se quedo sin el ultimo renglon -ui_hora_draw()-, con lo cual con RWM
puesto la pantalla no se repintaba nunca: se quedaba con lo ultimo que
hubiera dibujado otra rama. La frecuencia y el boton de emisora SI
cambiaban, porque los pinta hora_sintoniza() aparte, asi que la pantalla
decia "RWM 4996 kHz" arriba y "Searching for RDS" en medio.

Tres informes con foto costo, y ninguno de los 308 bancos lo podia ver:
todos miden decodificadores, y el decodificador iba bien. Lo que fallaba
era que nadie enseñaba lo que decodificaba.

QUE EXIGE
---------
Que toda funcion cuyo nombre empiece por "hora_poll" y que RELLENE s_hora
termine llamando a ui_hora_draw(), o bien no se vuelva con un `return`
propio -o sea, que dibuje quien la llama-.

LO QUE NO PUEDE HACER
---------------------
No sabe si lo que se pinta es correcto. Solo que se pinta.
"""
import re
import sys


def cuerpos(txt):
    """Devuelve [(nombre, cuerpo)] de cada funcion hora_poll*."""
    out = []
    for m in re.finditer(r'(?m)^static\s+void\s+(hora_poll\w*)\s*\(void\)\s*\n\{',
                         txt):
        nombre = m.group(1)
        i = txt.index('{', m.start())
        prof = 0
        for j in range(i, len(txt)):
            if txt[j] == '{':
                prof += 1
            elif txt[j] == '}':
                prof -= 1
                if prof == 0:
                    out.append((nombre, txt[i:j + 1]))
                    break
    return out


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    txt = open(sys.argv[1], encoding='utf-8', errors='replace').read()
    fs = cuerpos(txt)
    if not fs:
        print('  no encuentro ninguna hora_poll*()   MAL')
        return 1

    mal = 0
    print('  ramas de la pantalla de la hora:')
    for nombre, cuerpo in fs:
        toca = 's_hora.' in cuerpo
        pinta = 'ui_hora_draw(' in cuerpo
        if not toca:
            print('    %-18s no toca s_hora  (nada que pintar)' % nombre)
            continue
        if pinta:
            print('    %-18s rellena y pinta                  ok' % nombre)
        else:
            print('    %-18s RELLENA Y NO PINTA               MAL' % nombre)
            print('         rellena s_hora y no llama a ui_hora_draw():')
            print('         con esa emisora puesta la pantalla se queda')
            print('         con lo ultimo que dibujara otra rama.')
            mal += 1

    if mal:
        print('\n  %d rama(s) sin pintar.' % mal)
        return 1
    print('\n  todas las ramas que rellenan la pantalla la pintan  ok')
    return 0


if __name__ == '__main__':
    sys.exit(main())
