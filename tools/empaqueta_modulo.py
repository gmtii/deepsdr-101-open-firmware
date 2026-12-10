#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
LE PONE A UN .BIN LA CABECERA DE MODULO DE ESTA RADIO.

  python3 tools/empaqueta_modulo.py <entrada.bin> <salida.BIN> [--fwmin 693]

QUE HACE Y POR QUE - 10/12/2026.

Un modulo es un programa enlazado para correr desde 0x20000000. El
enlazador deja un hueco de 32 bytes en el desplazamiento 0x200 -detras de
la tabla de vectores- y esto lo rellena:

  +0x00  magia      MODULO_MAGIA, "MDL1"
  +0x04  total      los bytes del fichero
  +0x08  crc32      de todo el fichero, con ESTE campo contado como cero
  +0x0C  fw_min     la version MINIMA de firmware que el modulo necesita
  +0x10  contrato   la version de tabla que necesita

LA DIFERENCIA CON EL EMPAQUETADO DEL QUE VIENE ESTO: el suyo mete en la
cabecera el CRC DEL FIRMWARE ANFITRION, o sea que el modulo solo arranca
sobre una compilacion exacta y hay que volver a empaquetarlo en cuanto el
firmware cambia un byte. Aqui no: son dos SUELOS de version, y los cumple
cualquier firmware igual o posterior. Lo pidio asi el dueño.

EL CRC ES EL DEL CARGADOR, no el de zlib. Nibble a nibble con el
polinomio 0x04C11DB7 sin reflejar, que es lo que hace cargador_crc32() en
la radio y lo que hace el periferico CRC del chip. Un crc32 de la libreria
estandar da OTRO numero y el modulo rebotaria.

LO QUE NO COMPRUEBA: que el modulo haga algo util. Solo que tenga la forma
que modulo_vale() exige. Lo demas lo dice la radio.
"""
import struct
import sys

MAGIA     = 0x314C444D      # "MDL1"
CAB       = 0x200
CAB_BYTES = 20
SP        = 0x10010000
BASE      = 0x20000000
TOPE      = 64 * 1024
CONTRATO  = 1


def crc32(crc, datos):
    """El mismo de cargador_crc32(): nibble a nibble, sin reflejar."""
    tabla = []
    for i in range(16):
        c = i << 28
        for _ in range(4):
            c = ((c << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if c & 0x80000000 \
                else (c << 1) & 0xFFFFFFFF
        tabla.append(c)
    for b in datos:
        crc ^= b << 24
        crc = ((crc << 4) & 0xFFFFFFFF) ^ tabla[(crc >> 28) & 0x0F]
        crc = ((crc << 4) & 0xFFFFFFFF) ^ tabla[(crc >> 28) & 0x0F]
    return crc


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    entrada, salida = argv[1], argv[2]
    fwmin = 677
    if '--fwmin' in argv:
        fwmin = int(argv[argv.index('--fwmin') + 1])

    b = bytearray(open(entrada, 'rb').read())
    total = len(b)

    if total < CAB + CAB_BYTES:
        print('MAL: el fichero no llega ni a cabecera (%d bytes)' % total)
        return 1
    if total > TOPE:
        print('MAL: %d bytes y el tope del cargador son %d' % (total, TOPE))
        return 1

    sp = struct.unpack_from('<I', b, 0)[0]
    reset = struct.unpack_from('<I', b, 4)[0]
    if sp != SP:
        print('MAL: la pila inicial es %08X y tiene que ser %08X' % (sp, SP))
        return 1
    if reset == 0:
        print('MAL: el vector de reset esta a cero')
        return 1

    hueco = bytes(b[CAB:CAB + CAB_BYTES])
    if hueco != bytes(CAB_BYTES):
        print('AVISO: el hueco de la cabecera no estaba vacio; se pisa')

    struct.pack_into('<IIIII', b, CAB, MAGIA, total, 0, fwmin, CONTRATO)
    crc = crc32(0xFFFFFFFF, bytes(b))
    struct.pack_into('<I', b, CAB + 8, crc)

    open(salida, 'wb').write(bytes(b))
    print('  %s' % salida)
    print('    %d bytes   crc %08X   pila %08X   reset %08X'
          % (total, crc, sp, reset))
    print('    necesita firmware >= V%d.%02d y contrato >= %d'
          % (fwmin // 100, fwmin % 100, CONTRATO))
    print('    libres hasta el tope del cargador: %d bytes' % (TOPE - total))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
