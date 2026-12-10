#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
EL FILTRO DE CANAL ANCHO, CONTRA SU PROPIO DISEÑO.

POR QUE EXISTE - 10/12/2026.

El mando del corte de arriba del audio llega a 9.900 Hz, pero delante del
filtro de audio hay un filtro de CANAL. Si ese corta en 4 kHz, el mando
sube el numero en pantalla y no sube nada de lo que se oye. Por eso en AM
y con el corte por encima de 6.000 se pone un juego de coeficientes mas
ancho, de 12 kHz.

Son numeros a mano dentro de un .c, y los numeros a mano se pudren: basta
que alguien retoque un coeficiente suelto -que es justo lo que el
comentario de demod_am.c prohibe- para que el filtro deje de ser el que
dice ser, y eso no lo canta el compilador ni se oye hasta que molesta.

Asi que aqui se rehace el diseño desde cero y se compara:

  - Butterworth de cuarto orden, dos biquads, bilineal con
    precompensacion, cada etapa normalizada a ganancia unidad en continua.
    Es el metodo que demod_am.c dice haber usado.
  - Los CUATRO juegos tienen que salir de ahi: los dos de 4 kHz que ya
    estaban y los dos nuevos de 12 kHz. Que los viejos cuadren es lo que
    da derecho a fiarse del metodo para los nuevos.
  - Y la tabla de respuestas que el comentario publica tiene que ser la
    que sale de los coeficientes, no una que alguien escribio de memoria.

Tambien se mira la regla de cuando se usa, que es texto y no numeros: AM,
por encima del corte, y nunca con una emisora horaria en marcha.
"""
import cmath
import math
import re
import sys

ETAPAS = 2
TOL = 2e-6          # los coeficientes estan escritos con 7 decimales
TOL_DB = 0.02


def butter4(fc, fs):
    """Las dos etapas, en el convenio DF1 de CMSIS (a1 y a2 con el signo
    ya cambiado), cada una normalizada a ganancia unidad en continua."""
    sos = []
    for k in range(ETAPAS):
        q = 1.0 / (2.0 * math.cos(math.pi * (2 * k + 1) / 8.0))
        w = 2.0 * fs * math.tan(math.pi * fc / fs)
        kk = w / (2.0 * fs)
        n = kk * kk
        d = 1.0 + kk / q + n
        b0 = n / d
        sos.append((b0, 2.0 * b0, b0,
                    -(2.0 * (n - 1.0)) / d,
                    -((1.0 - kk / q + n) / d)))
    return sos


def resp_db(sos, hz, fs):
    z = cmath.exp(-2j * math.pi * hz / fs)
    h = 1.0
    for b0, b1, b2, a1, a2 in sos:
        h *= (b0 + b1 * z + b2 * z * z) / (1.0 - a1 * z - a2 * z * z)
    return 20.0 * math.log10(abs(h))


def saca(txt, nombre):
    m = re.search(nombre + r'\[CHF_STAGES \* 5U\]\s*=\s*\{(.*?)\};', txt, re.S)
    if not m:
        return None
    nums = re.findall(r'(-?\d+\.\d+)f', m.group(1))
    if len(nums) != ETAPAS * 5:
        return None
    v = [float(x) for x in nums]
    return [tuple(v[i * 5:(i + 1) * 5]) for i in range(ETAPAS)]


# nombre en el .c, frecuencia de codo, tasa
JUEGOS = (
    ('CHF_96K_COEFFS',        4000.0,  96000.0),
    ('CHF_48K_COEFFS',        4000.0,  48000.0),
    ('CHF_ANCHO_96K_COEFFS', 12000.0,  96000.0),
    ('CHF_ANCHO_48K_COEFFS', 12000.0,  48000.0),
)

# La tabla que publica el comentario de demod_am.c, en dB.
TABLA = (
    ('CHF_ANCHO_96K_COEFFS', 96000.0,
     ((1000, -0.00), (6000, -0.01), (9900, -0.74), (12000, -3.01), (15000, -9.39))),
    ('CHF_ANCHO_48K_COEFFS', 48000.0,
     ((1000, -0.00), (6000, -0.00), (9900, -0.44), (12000, -3.01), (15000, -14.18))),
)


def main(raiz):
    print('\nEL FILTRO DE CANAL ANCHO')
    print('------------------------')
    fallos = 0

    try:
        with open('%s/User/demod_am.c' % raiz, encoding='utf-8') as f:
            dem = f.read()
        with open('%s/User/audiofil.h' % raiz, encoding='utf-8') as f:
            aud = f.read()
    except OSError as e:
        print('  no puedo leer: %s' % e)
        return 2

    print('\n  1) cada juego, contra el diseño que dice tener')
    hallados = {}
    for nombre, fc, fs in JUEGOS:
        sos = saca(dem, nombre)
        if sos is None:
            print('    %-22s no esta, o no tiene diez valores   MAL' % nombre)
            fallos += 1
            continue
        hallados[nombre] = (sos, fs)
        esperado = butter4(fc, fs)
        peor = max(abs(sos[i][j] - esperado[i][j])
                   for i in range(ETAPAS) for j in range(5))
        bien = peor <= TOL
        if not bien:
            fallos += 1
        print('    %-22s codo %5.0f Hz a %2.0f kHz  peor %.1e  %s'
              % (nombre, fc, fs / 1000.0, peor, 'ok' if bien else 'MAL'))

    print('\n  2) y que el ancho sirva para lo que se puso')
    for nombre, fs in (('CHF_96K_COEFFS', 96000.0), ('CHF_48K_COEFFS', 48000.0)):
        if nombre not in hallados:
            continue
        db = resp_db(hallados[nombre][0], 9900.0, fs)
        bien = db < -10.0
        if not bien:
            fallos += 1
        print('    el estrecho a 9.900 Hz, a %2.0f kHz: %7.2f dB   %s'
              % (fs / 1000.0, db, 'ok' if bien else 'MAL'))
    for nombre, fs in (('CHF_ANCHO_96K_COEFFS', 96000.0),
                       ('CHF_ANCHO_48K_COEFFS', 48000.0)):
        if nombre not in hallados:
            continue
        db = resp_db(hallados[nombre][0], 9900.0, fs)
        bien = db > -1.5
        if not bien:
            fallos += 1
        print('    el ancho    a 9.900 Hz, a %2.0f kHz: %7.2f dB   %s'
              % (fs / 1000.0, db, 'ok' if bien else 'MAL'))

    print('\n  3) la tabla que publica el comentario')
    for nombre, fs, filas in TABLA:
        if nombre not in hallados:
            continue
        malas = 0
        for hz, dicho in filas:
            real = resp_db(hallados[nombre][0], float(hz), fs)
            if abs(real - dicho) > TOL_DB:
                malas += 1
                print('      %s a %d Hz: dice %.2f y son %.2f   MAL'
                      % (nombre, hz, dicho, real))
        if malas:
            fallos += 1
        else:
            print('    %-22s las cinco filas cuadran   ok' % nombre)

    print('\n  4) la regla de cuando se usa')
    reglas = (
        (aud, r'#define AUDIOFIL_HI_MAX\s+9900\.0f',
         'el corte de audio llega a 9.900'),
        (dem, r'#define CHF_ANCHO_CORTE_HZ\s+6000U',
         'y el ancho entra por encima de 6.000'),
        (dem, r's_mode\s*!=\s*\(uint8_t\)DEMOD_MODE_AM\s*\)\s*\{\s*return 0U;',
         'solo en AM'),
        (dem, r'dcf77_activo\(\)\s*\)\s*\{?\s*return 0U;',
         'y nunca con una emisora horaria en marcha'),
        (dem, r's_fil_hi\[FIL_FAM_AM\]\s*>\s*CHF_ANCHO_CORTE_HZ',
         'y mirando el corte de la familia de AM'),
        (dem, r'ancho\s*!=\s*s_chf_ancho',
         'y se monta solo cuando la respuesta cambia'),
    )
    for txt, patron, que in reglas:
        n = len(re.findall(patron, txt))
        bien = (n == 1)
        if not bien:
            fallos += 1
        print('    %-46s %s' % (que, 'ok' if bien else 'MAL (%d)' % n))

    print()
    if fallos:
        print('HAY FALLOS: el filtro de canal ancho no es el que dice ser.')
        print('Los diez valores de cada juego se regeneran ENTEROS con el')
        print('metodo del comentario de demod_am.c; no se edita uno suelto.')
        return 1

    print('CANAL ANCHO: todo correcto')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else '.'))
