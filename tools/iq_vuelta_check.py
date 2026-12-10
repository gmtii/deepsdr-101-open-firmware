#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
QUE LA VUELTA DE LA I/Q DEL TERCER ARMONICO SIGA PUESTA.

POR QUE EXISTE - 06/12/2026, REESCRITO EL 10/12/2026.

Por encima de 180 MHz la radio recibe por el tercer armonico del
oscilador: el dial se divide entre tres y el mezclador baja la señal a
banda base. Ahi la banda lateral sale DADA LA VUELTA -lo mide
sim/qsd_armonico.c-, y sin corregirlo el USB suena a LSB y la cascada
corre al reves.

La correccion NO esta en el programa: esta en el MS5351. Se intercambian
los registros de fase de CLK0 y CLK1, o sea los 90 grados de la
cuadratura cambian de signo, y como el tercer armonico multiplica la fase
por tres, 3*(-90) son +90 modulo 360. La señal llega al convertidor ya
con la banda lateral del lado bueno y nadie aguas abajo se entera.

ESTE FICHERO ESTUVO ROTO DESDE EL DIA QUE SE ESCRIBIO. Buscaba la vuelta
en los tres bucles que leen el bloque crudo del ADC, que era el otro
camino posible -cambiar las muestras de sitio dentro de la interrupcion-
y que se descarto el mismo dia por el de arriba, que no cuesta ni un
ciclo. Como no colgaba de ningun objetivo, nadie lo ejecuto y el rojo no
lo vio nadie: un banco que no llama nadie no es una red, es un fichero.
Ahora mira el camino que de verdad existe, y cuelga de comprueba-fw.

Son cinco piezas y hacen falta las cinco. Que falte una no lo canta el
compilador, no lo caza ningun banco del simulador -esto es el driver del
oscilador, que aqui no existe- y en la radio se nota como "en 70 cm el
audio no cuadra con la cascada", que no se parece a un fallo de programa.
"""
import re
import sys

# Cada pieza: fichero, que se busca, y para que sirve.
PIEZAS = (
    # 10/12/2026: la decision se toma sobre `base` -lo que va a mezclar- y
    # no sobre `freq_hz` -el dial-. Los 24 kHz de diferencia estan medidos
    # en la prueba 6 de sim/arm_rx.c.
    ('User/armonico.c',
     r'arm_rx_n\s*\(\s*base\s*\)\s*==\s*3U\s*\)\s*\?\s*\(\s*base\s*/\s*3UL\s*\)',
     'el oscilador se divide entre tres, y por el centro'),

    ('User/main.c',
     r'ms5351_armonico\s*\(\s*\(uint8_t\)\s*\(\s*arm_rx_n\s*\(\s*arm_centro_hz\s*\([^)]*\)\s*\)\s*!=\s*1U\s*\)\s*\)',
     'se enciende al sintonizar, y con el centro'),

    ('User/ms5351.c',
     r'wr_reg\s*\(\s*REG_CLK0_PHASE\s*,\s*s_arm\s*\?\s*0U\s*:\s*\(uint8_t\)div',
     'CLK0 suelta la fase cuando hay armonico'),

    ('User/ms5351.c',
     r'wr_reg\s*\(\s*REG_CLK1_PHASE\s*,\s*s_arm\s*\?\s*\(uint8_t\)div\s*:\s*0U',
     'y CLK1 la coge, que es el intercambio'),

    # Sin esto el interruptor no se nota: el driver reprograma las fases
    # solo cuando la clave cambia, y si la clave fuese el divisor a secas,
    # cruzar los 180 MHz sin que el divisor se moviera dejaria puestas las
    # fases de la zona de la que vienes.
    ('User/ms5351.c',
     r'DIV_CLAVE\s*\(\s*div\s*,\s*s_arm\s*\)',
     'y el estado viaja en la clave del divisor'),
)

# Y el banco de filtros de entrada, que elige por el OSCILADOR, y arriba el
# oscilador es un tercio de lo que suena. El porque entero, en main.c.
FILTRO = ('User/main.c',
          r'rf_lpf_zona_arm\s*\(\s*\(uint8_t\)\s*\(\s*arm_rx_n\s*\(\s*arm_centro_hz\s*\([^)]*\)\s*\)\s*!=\s*1U\s*\)\s*\)',
          'el filtro de entrada elige por la ZONA')


# Y que NO quede ningun sitio preguntando por el dial a secas: el dia que
# vuelva uno, los 24 kHz de encima de 180 MHz se parten en dos reglas.
PROHIBIDO = ('User/main.c',
             r'arm_rx_n\s*\(\s*(?:freq_hz|s_tune_hz)\s*\)',
             'y ningun sitio decide por el dial')


def main(raiz):
    print('\nLA VUELTA DE LA I/Q DEL TERCER ARMONICO')
    print('---------------------------------------')
    fallos = 0
    cache = {}

    for rel, patron, que in PIEZAS + (FILTRO, PROHIBIDO):
        if rel not in cache:
            try:
                with open('%s/%s' % (raiz, rel), encoding='utf-8') as f:
                    cache[rel] = f.read()
            except OSError as e:
                print('  no puedo leer %s: %s' % (rel, e))
                return 2

        n = len(re.findall(patron, cache[rel]))
        bien = (n == 0) if que.startswith('y ningun sitio') else (n == 1)
        if not bien:
            fallos += 1
        print('  %-12s %-46s %s' % (rel.replace('User/', ''), que,
                                    'ok' if bien else 'MAL (%d)' % n))

    print()
    if fallos:
        print('HAY FALLOS: la vuelta de la I/Q de 70 cm no esta entera.')
        print('No la busques en los bucles del demodulador: no esta ahi y')
        print('no tiene que estar. Es el intercambio de las fases de CLK0 y')
        print('CLK1 en ms5351.c; el razonamiento esta delante de')
        print('ms5351_armonico() en ms5351.h.')
        return 1

    print('  las cinco piezas, el filtro y la regla del centro, en su sitio')
    print('\nVUELTA I/Q: todo correcto')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else '.'))
