#!/usr/bin/env python3
"""
LAS SEIS IMAGENES DEL README, CONTRA LAS SEIS IMAGENES DE VERDAD.

POR QUE EXISTE - 13/12/2026
---------------------------
*** Al empujar la V6.99 se miro el `git show --stat` del commit y
450/UPD_ES.BIN salia "Bin 487200 -> 485080". O sea que lo que llevaba el
repositorio publicado desde la V6.98 eran las imagenes COMPILADAS CON EL
GCC VIEJO, 487.200 bytes, mientras el bloque de arriba del README
anunciaba 484.784 bytes y un CRC que no era el de ningun fichero del
arbol. Llevaban asi una version entera. ***

Y no aviso nadie, porque nadie miraba:

  - tools/estado_check.py lee update.bin y update_470.bin de la raiz y
    los compara con el apartado «Estado». Las seis de 450/ y 470/ no las
    abre nunca.
  - tools/comprueba_update.py sabe validar UNA imagen a fondo -magia,
    longitud, CRC, pila- pero hay que decirle cual, y la tanda no se lo
    decia.
  - El bloque de las seis lineas con sus tamanos y sus CRC se escribe A
    MANO, dos veces, una en castellano y otra en ingles.

Un numero escrito a mano al lado de un fichero que se regenera solo se
separa del fichero. Siempre. Es la sexta vez en este proyecto: paso con
el manual, con las copias de gfx2/, con el cargador de rescate/, con las
tablas del simulador. La cura es la misma de siempre y es esta: que el
numero no lo guarde nadie, que se mida del fichero en cada tanda.

LO QUE COMPRUEBA
----------------
 1. Que las seis imagenes esten y sean imagenes: magia "DSDR" en 0x200,
    la longitud de la cabecera igual al tamano del fichero, y el CRC de
    la cabecera recalculado byte a byte (el MPEG-2 de tools/cabecera.py,
    no el de zlib).
 2. Que el tamano y el CRC de cada una sean EXACTAMENTE los que dice el
    README, en sus DOS bloques, el castellano y el ingles.
 3. Que el recuento escrito con letra ("seis imagenes") cuadre con las
    que hay. Ese fue otro despiste: la linea decia "cuatro" desde antes
    de que existiera la rusa.
 4. Que update.bin de la raiz sea byte a byte 450/UPD_ES.BIN, y que
    update_470.bin sea 470/UPD_ES.BIN. Son copias comodas para grabar; en
    cuanto una se queda atras, se graba una version que no es la que
    anuncia el README.
 5. Que las seis digan la misma version, y que sea la de User/config.h.
 6. Que las tres del 450 quepan en los 491.520 bytes del GD32F450VET6.
    La rusa va con 260 bytes de margen: si alguien mete un texto mas, lo
    que tiene que salir no es un fallo raro al grabar, es esto en rojo.

LO QUE NO COMPRUEBA, y se dice: si la imagen FUNCIONA. Que la cabecera
cuadre y que el CRC sea el que dice el README no significa que la radio
arranque. Eso lo dicen los bancos del simulador y, al final, la radio.
"""

import os
import re
import struct
import sys

RAIZ = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

MAGIA = 0x52445344          # "DSDR" en poco-endian
OFF_CABECERA = 0x200
TOPE_450 = 491520           # GD32F450VET6, de tools/cabecera.py

IMAGENES = [
    ('450/UPD_ES.BIN', 450),
    ('450/UPD_EN.BIN', 450),
    ('450/UPD_RU.BIN', 450),
    ('470/UPD_ES.BIN', 470),
    ('470/UPD_EN.BIN', 470),
    ('470/UPD_RU.BIN', 470),
]

COPIAS = [('update.bin', '450/UPD_ES.BIN'), ('update_470.bin', '470/UPD_ES.BIN')]

LETRAS = {1: ('una', 'one'), 2: ('dos', 'two'), 3: ('tres', 'three'),
          4: ('cuatro', 'four'), 5: ('cinco', 'five'), 6: ('seis', 'six'),
          7: ('siete', 'seven'), 8: ('ocho', 'eight')}


def crc32_mpeg2(datos):
    """Polinomio 0x04C11DB7, arranca en 0xFFFFFFFF, sin reflejar y sin xor
    final. NO es el de zlib. Bit a bit a proposito: asi este lado y el del
    firmware son dos implementaciones distintas y un fallo en la tabla del
    firmware no se cuela aqui tambien. Igual que en comprueba_update.py."""
    c = 0xFFFFFFFF
    for b in datos:
        c ^= b << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if c & 0x80000000 else (c << 1) & 0xFFFFFFFF
    return c


def mil(n):
    """485080 -> '485,080', que es como lo escribe el README."""
    return '{:,}'.format(n)


def lee_imagen(rel, fallos):
    """Abre una imagen y devuelve (tamano, crc, version) o None."""
    ruta = os.path.join(RAIZ, rel)
    if not os.path.exists(ruta):
        fallos.append('%s: no esta' % rel)
        return None
    with open(ruta, 'rb') as f:
        d = f.read()
    if len(d) < OFF_CABECERA + 16:
        fallos.append('%s: demasiado corto para tener cabecera' % rel)
        return None

    magia, longitud, crc, version = struct.unpack(
        '<IIII', d[OFF_CABECERA:OFF_CABECERA + 16])

    if magia != MAGIA:
        fallos.append('%s: magia %08X, tenia que ser %08X ("DSDR"). '
                      'Eso no es un update.bin, parece un firmware.bin '
                      'pelado copiado a mano' % (rel, magia, MAGIA))
        return None
    if longitud != len(d):
        fallos.append('%s: la cabecera dice %d bytes y el fichero mide %d'
                      % (rel, longitud, len(d)))
        return None

    cuerpo = bytearray(d)
    cuerpo[OFF_CABECERA + 8:OFF_CABECERA + 12] = b'\x00\x00\x00\x00'
    calc = crc32_mpeg2(bytes(cuerpo))
    if calc != crc:
        fallos.append('%s: la cabecera dice CRC %08X y sale %08X. La imagen '
                      'esta incompleta o tocada despues de generarla'
                      % (rel, crc, calc))
        return None

    return (len(d), crc, version)


def bloques_readme(texto):
    """Devuelve una lista de bloques; cada bloque es la lista de
    (fichero, tamano, crc) que escriben sus lineas, en orden."""
    patron = re.compile(
        r'`((?:450|470)/UPD_(?:ES|EN|RU)\.BIN)`\s+([\d,]+)\s+B\s+CRC\s+`([0-9A-F]{8})`')
    bloques, actual, ultima = [], [], None
    for n, linea in enumerate(texto.splitlines()):
        m = patron.search(linea)
        if m:
            if ultima is not None and n != ultima + 1 and actual:
                bloques.append(actual)
                actual = []
            actual.append((m.group(1), int(m.group(2).replace(',', '')),
                           int(m.group(3), 16)))
            ultima = n
    if actual:
        bloques.append(actual)
    return bloques


def reescribe_readme(ruta, texto, medido):
    """Copia al README las cifras medidas de los ficheros. Devuelve cuantos
    renglones ha cambiado. No toca nada mas: el README es texto escrito a
    mano menos estas lineas."""
    n = [0]

    def una(m):
        rel = m.group(1)
        if rel not in medido:
            return m.group(0)
        tam, crc, _v = medido[rel]
        nuevo = '`%s` %s B CRC `%08X`' % (rel, mil(tam), crc)
        if nuevo != m.group(0):
            n[0] += 1
        return nuevo

    nuevo = re.sub(
        r'`((?:450|470)/UPD_(?:ES|EN|RU)\.BIN)`\s+[\d,]+\s+B\s+CRC\s+`[0-9A-F]{8}`',
        una, texto)

    letra_es, letra_en = LETRAS.get(len(IMAGENES), (None, None))
    if letra_es:
        for patron, letra in ((r'(\*\*)(\w+)( imágenes:)', letra_es),
                              (r'(\*\*)(\w+)( images:)', letra_en)):
            def cuenta(m, letra=letra):
                if m.group(2).lower() == letra:
                    return m.group(0)
                n[0] += 1
                return m.group(1) + letra + m.group(3)
            nuevo = re.sub(patron, cuenta, nuevo)

    if n[0]:
        with open(ruta, 'w', encoding='utf-8') as f:
            f.write(nuevo)
    return n[0]


def main():
    arregla = '--arregla' in sys.argv[1:]
    fallos = []
    print()
    print('LAS SEIS IMAGENES')
    print('-----------------')

    medido = {}
    for rel, _chip in IMAGENES:
        d = lee_imagen(rel, fallos)
        if d is None:
            continue
        medido[rel] = d
        print('  %-16s %9s B  CRC %08X  V%d.%02d'
              % (rel, mil(d[0]), d[1], d[2] >> 16, d[2] & 0xFFFF))

    if len(medido) != len(IMAGENES):
        for f in fallos:
            print('MAL: %s' % f)
        print()
        print('  sin las seis imagenes no se puede comparar nada mas.')
        return 1

    # 2 y 3 - el README, sus dos bloques y su recuento.
    ruta = os.path.join(RAIZ, 'README.md')
    with open(ruta, encoding='utf-8') as f:
        texto = f.read()
    bloques = bloques_readme(texto)

    print()
    print('EL README')
    if len(bloques) != 2:
        fallos.append('el README tiene %d bloque(s) de imagenes y tenia que '
                      'tener 2, el castellano y el ingles' % len(bloques))
    for i, bloque in enumerate(bloques):
        cual = ('castellano', 'ingles')[i] if i < 2 else 'bloque %d' % (i + 1)
        nombres = [b[0] for b in bloque]
        if nombres != [r for r, _ in IMAGENES]:
            fallos.append('%s: lista %s y las imagenes son %s'
                          % (cual, ', '.join(nombres),
                             ', '.join(r for r, _ in IMAGENES)))
            continue
        malas = 0
        for rel, tam, crc in bloque:
            tam_r, crc_r, _v = medido[rel]
            if tam != tam_r:
                fallos.append('%s: %s dice %s B y el fichero mide %s B'
                              % (cual, rel, mil(tam), mil(tam_r)))
                malas += 1
            if crc != crc_r:
                fallos.append('%s: %s dice CRC %08X y el fichero trae %08X'
                              % (cual, rel, crc, crc_r))
                malas += 1
        print('  %-11s las %d lineas %s' % (cual, len(bloque),
                                            'cuadran  ok' if not malas else 'NO cuadran'))

    # 3 - el recuento escrito con letra, en cada idioma por separado.
    letra_es, letra_en = LETRAS.get(len(IMAGENES), ('?', '?'))
    for patron, letra in ((r'\*\*(\w+) imágenes:', letra_es),
                          (r'\*\*(\w+) images:', letra_en)):
        m = re.search(patron, texto)
        if not m:
            fallos.append('el README no trae la linea que cuenta las '
                          'imagenes (%s)' % patron)
        elif m.group(1).lower() != letra:
            fallos.append('el README dice "%s" y hay %d imagenes: tenia que '
                          'decir "%s". Esa palabra se escribe a mano y se '
                          'quedo de cuando habia menos'
                          % (m.group(1), len(IMAGENES), letra))

    # 4 - las copias comodas de la raiz.
    print()
    print('LAS COPIAS DE LA RAIZ')
    for copia, original in COPIAS:
        rc, ro = os.path.join(RAIZ, copia), os.path.join(RAIZ, original)
        if not os.path.exists(rc):
            fallos.append('%s: no esta' % copia)
            continue
        with open(rc, 'rb') as f:
            a = f.read()
        with open(ro, 'rb') as f:
            b = f.read()
        if a != b:
            fallos.append('%s NO es %s: %s B contra %s B. Es la copia que se '
                          'graba a mano, y atrasada graba otra version'
                          % (copia, original, mil(len(a)), mil(len(b))))
            print('  %-16s NO es %s' % (copia, original))
        else:
            print('  %-16s es %s, byte a byte  ok' % (copia, original))

    # 5 - una sola version, la de config.h.
    print()
    print('LA VERSION')
    versiones = set(v for _t, _c, v in medido.values())
    if len(versiones) != 1:
        fallos.append('las seis imagenes no dicen la misma version: %s'
                      % ', '.join('V%d.%02d' % (v >> 16, v & 0xFFFF)
                                  for v in sorted(versiones)))
    else:
        v = versiones.pop()
        texto_cfg = open(os.path.join(RAIZ, 'User', 'config.h'),
                         encoding='utf-8', errors='replace').read()
        may = re.search(r'#define\s+CONFIG_FW_MAYOR\s+"(\d+)"', texto_cfg)
        men = re.search(r'#define\s+CONFIG_FW_MENOR\s*"(\d+)"', texto_cfg)
        if may and men:
            esperada = (int(may.group(1)) << 16) | int(men.group(1))
            if v != esperada:
                fallos.append('las imagenes dicen V%d.%02d y config.h dice '
                              'V%s.%s: hay que recompilarlas'
                              % (v >> 16, v & 0xFFFF, may.group(1), men.group(1)))
            else:
                print('  las seis dicen V%d.%02d, igual que config.h  ok'
                      % (v >> 16, v & 0xFFFF))

    # 6 - que las del 450 quepan.
    print()
    print('EL PRESUPUESTO DEL 450 (%s bytes)' % mil(TOPE_450))
    for rel, chip in IMAGENES:
        if chip != 450:
            continue
        tam = medido[rel][0]
        libre = TOPE_450 - tam
        if libre < 0:
            fallos.append('%s mide %s B y en el 450 caben %s: se pasa por %s'
                          % (rel, mil(tam), mil(TOPE_450), mil(-libre)))
            print('  %-16s %9s B  NO CABE por %s B' % (rel, mil(tam), mil(-libre)))
        else:
            aviso = '  <- queda poco' if libre < 1024 else ''
            print('  %-16s %9s B  libre %7s%s' % (rel, mil(tam), mil(libre), aviso))

    print()
    if fallos:
        for f in fallos:
            print('MAL: %s' % f)
        if arregla:
            n = reescribe_readme(ruta, texto, medido)
            print()
            print('  %d renglon(es) del README arreglados. Vuelve a mirarlo:' % n)
            print('  esto escribe las cifras, NO recompila. Si lo que esta')
            print('  atrasado son las imagenes, lo que hace falta es `make seis`.')
            return 0 if n else 1
        print()
        print('  Las cifras del README no se escriben a mano: salen de')
        print('  `make seis`. Con --arregla se copian aqui solas.')
        return 1

    print('IMAGENES: todo correcto')
    return 0


if __name__ == '__main__':
    sys.exit(main())
