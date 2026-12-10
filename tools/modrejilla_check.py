#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
QUE LA REJILLA DE MODULOS NO CARGUE EL QUE NO ERA.

  python3 tools/modrejilla_check.py [User/main.c]

POR QUE EXISTE - 10/12/2026.

La pestaña Modulos es la unica de la rejilla cuyas celdas NO salen de
k_demod_modes[]. Salen de los ficheros .BIN del disco, y el puente entre
una cosa y la otra es una resta:

    im = k - DEMOD_MODE_ENTRY_COUNT

Esa resta esta escrita en TRES sitios -lo que cuenta las celdas, lo que
las rellena y lo que responde al toque- y los tres tienen que decir
exactamente lo mismo. Si uno se desplaza un numero respecto a los otros,
no se rompe nada que se vea: la rejilla sigue pintando ocho celdas con
ocho nombres, y al tocar una arranca OTRO modulo. Un fallo silencioso que
ademas reinicia la radio, o sea que no deja ni pantalla donde mirarlo.

Un banco que ejecute eso haria falta compilar main.c entero en el PC, que
no se puede. Lo que si se puede es exigir que los tres sitios esten
escritos con la MISMA base y la MISMA guarda, que es justo lo que se
rompe al tocar uno solo.

QUE EXIGE
---------
  1. cfg_total() cuenta las entradas de la tabla MAS la lista del disco, y
     cuando la lista esta vacia cuenta UNA de todas formas -la celda que
     explica el cero-;
  2. cfg_cat_de() manda a MODO_FAM_MOD exactamente a partir de esa misma
     base;
  3. el relleno de la celda resta esa misma base, y antes de tocar s_mod[]
     comprueba que el indice cae dentro de s_mod_n;
  4. el toque resta esa misma base, lleva la misma comprobacion, y lo que
     le pasa a modulo_pide() es el nombre de s_mod[im], no el indice;
  5. mod_relee() se llama al abrir la pantalla de modos; sin eso la lista
     seria la del arranque y copiar un fichero por USB no se notaria;
  6. y s_mod[] se declara con SPI_MOD_TOPE, que es el tope que se le pasa
     a spi_flash_mod_lista(): si fueran dos numeros distintos, el que
     sobrara escribiria fuera del array.

LO QUE NO PUEDE HACER
---------------------
No ejecuta nada. Si alguien reescribe los tres sitios a la vez y mal, los
tres cuadran y esto pasa. Lo que cubre es el caso real -tocar uno y
olvidar los otros dos-, que es por donde se rompen las cosas que estan
escritas tres veces.
"""
import re
import sys

BASE = 'DEMOD_MODE_ENTRY_COUNT'


def main(ruta):
    src = open(ruta, encoding='utf-8').read()
    # Sin comentarios: aqui mismo se nombran las cosas que se buscan, y un
    # comentario que las nombre valdria por codigo que no esta.
    limpio = re.sub(r'/\*.*?\*/', ' ', src, flags=re.S)
    limpio = re.sub(r'//[^\n]*', ' ', limpio)

    fallos = []

    def exige(patron, que):
        if not re.search(patron, limpio, re.S):
            fallos.append(que)
            return False
        print("  %-62s ok" % que)
        return True

    exige(r'case\s+CFG_MODOS:\s*return\s*\(uint16_t\)\(\s*' + BASE +
          r'\s*\+\s*\(\s*s_mod_n\s*\?\s*s_mod_n\s*:\s*1U\s*\)\s*\)\s*;',
          'cfg_total() cuenta la tabla mas la lista, y 1 si no hay ninguno')

    exige(r'case\s+CFG_MODOS:\s*return\s*\(i\s*>=\s*\(uint16_t\)' + BASE +
          r'\)\s*\?\s*MODO_FAM_MOD\s*:',
          'cfg_cat_de() manda a MODO_FAM_MOD desde esa misma base')

    restas = re.findall(
        r'uint8_t\s+im\s*=\s*\(uint8_t\)\(\s*k\s*-\s*\(int16_t\)(\w+)\s*\)\s*;',
        limpio)
    if len(restas) != 2:
        fallos.append('la resta "k - %s" tiene que estar en DOS sitios '
                      '-el relleno y el toque- y hay %d'
                      % (BASE, len(restas)))
    elif any(r != BASE for r in restas):
        fallos.append('las dos restas no usan la misma base: %s' % restas)
    else:
        print("  %-62s ok" % 'el relleno y el toque restan la misma base')

    guardas = len(re.findall(r'if\s*\(\s*im\s*>=\s*s_mod_n\s*\)', limpio))
    if guardas != 2:
        fallos.append('la guarda "im >= s_mod_n" tiene que estar en los DOS '
                      'sitios y esta en %d' % guardas)
    else:
        print("  %-62s ok" % 'los dos comprueban que el indice cae dentro')

    exige(r'modulo_pide\s*\(\s*s_mod\s*\[\s*im\s*\]\s*\.\s*nombre\s*\)',
          'al toque se le pasa el NOMBRE de s_mod[im], no el indice')

    exige(r'if\s*\(\s*p\s*==\s*CFG_MODOS\s*\)\s*\{\s*mod_relee\s*\(\s*\)\s*;',
          'mod_relee() se llama al abrir la pantalla de modos')

    exige(r'static\s+spi_mod_t\s+s_mod\s*\[\s*SPI_MOD_TOPE\s*\]\s*;',
          's_mod[] se declara con SPI_MOD_TOPE')
    exige(r'spi_flash_mod_lista\s*\(\s*s_mod\s*,\s*\(uint8_t\)SPI_MOD_TOPE\s*,',
          'y a spi_flash_mod_lista() se le pasa ese mismo tope')

    print("")
    if fallos:
        for f in fallos:
            print("  MAL: %s" % f)
        print("\n  LA REJILLA DE MODULOS: %d FALLOS" % len(fallos))
        return 1
    print("  la rejilla de modulos, en verde.")
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'User/main.c'))
