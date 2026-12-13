#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
QUE EL ZOOM DE VLF SIGA SIENDO UN RECORTE Y NO UN DIEZMADO.

POR QUE EXISTE - 13/12/2026.

Por encima de 300 kHz el zoom del espectro remezcla al dial y diezma: eso
estrecha la ventana de verdad y mejora la resolucion. En muestreo directo
NO se puede hacer eso, y el motivo es que la señal es REAL: remezclar al
dial mete la copia espejo -la mitad de abajo de la transformada- dentro de
la ventana en vez de sacarla.

Asi que en directo el zoom es otra cosa: la transformada se hace entera,
igual que en 1x, y lo unico que cambia es CUANTOS bins se pintan y desde
cual. Recortar no remezcla.

Son cuatro piezas y hacen falta las cuatro:

  1. zoom_cabe() deja pasar el directo -antes lo excluia a proposito-;
  2. el reparto del bloque toma el camino de 1x tambien si s_vlf, para que
     zoom_process_block() NO corra;
  3. la ventana sale de vlf_vista_primero()/cuantos(), que son las que
     saben recortar y estan medidas en deepsdr-ui/sim/vlf_vista.c;
  4. y el centro y el tramo en hercios salen de las mismas, no de la
     constante Fs/4 y Fs/2 que valian cuando esto estaba clavado en 1x.

Si la 2 se cae, en directo con zoom se oiria bien y se veria la banda
espejada encima, que es de las averias que mas cuesta reconocer: el
espectro no se queda en blanco, se llena de señales que no estan.
"""
import re
import sys

PIEZAS = (
    ('User/main.c',
     r'return \(uint8_t\)\(tasa_cruda_hz\(\) != 192000UL\);',
     'zoom_cabe() ya no excluye el directo'),

    ('User/main.c',
     r'if \(s_spec_zoom == SPEC_ZOOM_1X \|\| s_vlf\) \{',
     'y el bloque va por el camino de 1x en directo'),

    ('User/main.c',
     r'vlf_vista_primero\(s_fft_bins, spec_vlf_zoom\(\), s_tune_hz\)',
     'el primer bin, de vlf_vista_primero()'),

    ('User/main.c',
     r'vlf_vista_cuantos\(s_fft_bins, spec_vlf_zoom\(\)\)',
     'cuantos bins, de vlf_vista_cuantos()'),

    ('User/main.c',
     r'vlf_vista_centro_hz\(s_fft_bins, spec_vlf_zoom\(\), s_tune_hz\)',
     'el centro, de vlf_vista_centro_hz()'),

    ('User/main.c',
     r'vlf_vista_span_hz\(s_fft_bins, spec_vlf_zoom\(\)\)',
     'y el tramo, de vlf_vista_span_hz()'),
)

# Lo que NO puede volver: las constantes de cuando esto estaba en 1x, y la
# exclusion del directo en zoom_cabe().
PROHIBIDO = (
    ('User/main.c', r'return s_vlf \? s_fft_bins / 2U',
     'y ningun recorte escrito a mano'),
    ('User/main.c', r'&&\s*!s_vlf\)',
     'ni el directo excluido del zoom'),
)


def main(raiz):
    print('\nEL ZOOM DE VLF, QUE ES UN RECORTE')
    print('---------------------------------')
    fallos = 0
    cache = {}

    def texto(rel):
        if rel not in cache:
            with open('%s/%s' % (raiz, rel), encoding='utf-8') as f:
                cache[rel] = f.read()
        return cache[rel]

    try:
        for rel, patron, que in PIEZAS:
            n = len(re.findall(patron, texto(rel)))
            bien = (n == 1)
            if not bien:
                fallos += 1
            print('  %-46s %s' % (que, 'ok' if bien else 'MAL (%d)' % n))
        for rel, patron, que in PROHIBIDO:
            n = len(re.findall(patron, texto(rel)))
            bien = (n == 0)
            if not bien:
                fallos += 1
            print('  %-46s %s' % (que, 'ok' if bien else 'MAL (%d)' % n))
    except OSError as e:
        print('  no puedo leer: %s' % e)
        return 2

    print()
    if fallos:
        print('HAY FALLOS: el zoom de VLF no esta entero.')
        print('Lo que recorta vive en User/vlf.h y esta medido en')
        print('deepsdr-ui/sim/vlf_vista.c; lo que falla aqui es el cableado.')
        return 1

    print('  las cuatro piezas, y el diezmador sin correr en directo')
    print('\nZOOM VLF: todo correcto')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else '.'))
