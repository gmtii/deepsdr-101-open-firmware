#!/usr/bin/env python3
"""
Comprueba que los limites numericos de k_band_presets[] dicen lo mismo que el
texto del rango que se pinta en pantalla.

Por que hace falta: la tabla guarda el rango DOS veces, una como texto
("7.000-7.200 kHz", que es lo que se ve) y otra como dos numeros en hercios
(que es lo que usa la pastilla de banda de la cabecera para saber en que banda
estas). Dos representaciones de lo mismo se separan solas; esto las ata.

El texto manda: los numeros se generan a partir de el (--generar) y despues se
comprueban contra el (por defecto). Asi el unico sitio que se edita a mano es
el que se lee en pantalla.
"""
import os
import re, sys

UNIDAD = {"kHz": 1000.0, "MHz": 1000000.0, "Hz": 1.0}


def num(t):
    """'1.810' -> 1810.0, '135,7' -> 135.7 (puntos de millar, coma decimal)."""
    return float(t.replace(".", "").replace(",", "."))


# Un rango puede llevar delante una SIGLA ("OIRT 65,8-74 MHz"), 23/09/2026:
# las dos bandas de FM comercial perdieron las siglas del nombre -que es lo que
# sale tambien en la cabecera, donde no cabian- y se les quedaron aqui. La
# sigla se quita antes de mirar los numeros; lo que NO se relaja es la
# comprobacion en si, que sigue exigiendo que el rango escrito y los hercios de
# la tabla digan lo mismo.
SIGLA = re.compile(r"^\s*[A-Za-zÁÉÍÓÚÑáéíóúñ]{2,}\s+(?=[\d])")


def rango_a_hz(texto):
    """(lo_hz, hi_hz) del texto, o None si no es un rango (frecuencias sueltas)."""
    texto = SIGLA.sub("", texto)
    if "/" in texto:
        return None                      # "2,5 / 5 / 10 MHz": son puntos, no banda
    m = re.match(r"^\s*([\d.,]+)\s*-\s*([\d.,]+)\s*(kHz|MHz|Hz)\s*$", texto)
    if m:
        u = UNIDAD[m.group(3)]
        return (int(round(num(m.group(1)) * u)), int(round(num(m.group(2)) * u)))
    m = re.match(r"^\s*([\d.,]+)\s*(kHz|MHz|Hz)\s*$", texto)
    if m:
        v = int(round(num(m.group(1)) * UNIDAD[m.group(2)]))
        return (v, v)                    # una sola frecuencia: NAVTEX
    return None


# El nombre de la banda es un T("es","en") desde la traduccion (29/09/2026),
# y esta expresion pedia una cadena suelta: la tabla dejaba de leerse ENTERA
# y salia "no se ha podido leer la tabla de bandas". Se admiten las dos
# formas. El texto del rango (135,7-137,8 kHz) no se traduce y sigue suelto:
# son numeros y una unidad, iguales en los dos idiomas.
#
# UN LIMITE PUEDE VENIR COMO NOMBRE - 10/12/2026.
#
# La fila de VLF usa VLF_MIN_HZ y VLF_MAX_HZ, que es donde esos numeros
# viven de verdad, en User/vlf.h. Antes el patron exigia digitos, asi que
# esa fila NO CASABA... y findall() se la saltaba en silencio: el banco
# decia "52 bandas" con 53 en la tabla y daba verde sin haber mirado la
# unica que habia cambiado. Por eso ahora, ademas de resolver el nombre,
# se cuentan las filas y se exige haberlas leido TODAS.
#
FILA = re.compile(
    r'\{\s*' + r'(?:T\s*\(\s*"([^"]*)"\s*,\s*"([^"]*)"\s*\)|"([^"]*)")'
    + r'\s*,\s*"([^"]+)"\s*,\s*(\w+)\s*,\s*(\w+)\s*,\s*(\w+)\s*,'
)


def constantes(ruta):
    """Los #define ..._HZ de las cabeceras que la tabla puede nombrar."""
    d = {}
    for cab in ('vlf.h', 'armonico.h'):
        try:
            t = open(os.path.join(os.path.dirname(ruta), cab),
                     encoding='utf-8').read()
        except OSError:
            continue
        for m in re.finditer(r'#define\s+(\w+_HZ)\s+(\d+)UL', t):
            d[m.group(1)] = int(m.group(2))
    return d


def valor(v, consts):
    if v.endswith('UL'):
        v = v[:-2]
    if v.isdigit():
        return int(v)
    return consts.get(v)


def main(ruta):
    src = open(ruta, encoding="utf-8").read()
    ini = src.index("static const band_preset_t k_band_presets[] = {")
    fin = src.index("\n};", ini)
    cuerpo = src[ini:fin]

    filas = FILA.findall(cuerpo)
    if not filas:
        print("  no se ha podido leer la tabla de bandas  MAL")
        return 1

    consts = constantes(ruta)
    fallos = 0
    print("  %d bandas" % len(filas))

    # Y que no se haya quedado ninguna por el camino.
    cuantas = len([l for l in cuerpo.splitlines()
                   if l.lstrip().startswith('{ T(')
                   or l.lstrip().startswith('{ "')])
    if cuantas != len(filas):
        print("  la tabla tiene %d filas y solo se han leido %d: hay una"
              % (cuantas, len(filas)))
        print("  que el patron no entiende, y saltarsela es no mirarla  MAL")
        fallos += 1
    for l_es, l_en, l_1, texto, lo, hi, centro in filas:
        label = l_es or l_1
        lo, hi, centro = valor(lo, consts), valor(hi, consts), valor(centro, consts)
        if lo is None or hi is None or centro is None:
            print('  %-9s lleva un limite que no se cuanto vale  MAL' % label)
            fallos += 1
            continue
        esperado = rango_a_hz(texto)
        if esperado is None:
            if (lo, hi) != (0, 0):
                print('  %-9s "%s" no es un rango, deberia ir con 0,0  MAL' % (label, texto))
                fallos += 1
            continue
        if (lo, hi) != esperado:
            print('  %-9s "%s" dice %s y la tabla pone %s  MAL'
                  % (label, texto, esperado, (lo, hi)))
            fallos += 1
        elif not (lo <= centro <= hi):
            print("  %-9s la frecuencia de entrada %d se sale de %d..%d  MAL"
                  % (label, centro, lo, hi))
            fallos += 1

    print("  %s" % ("HAY FALLOS" if fallos else
                    "los limites y el texto de cada banda dicen lo mismo"))
    return 1 if fallos else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else "../deepsdr/User/main.c"))
