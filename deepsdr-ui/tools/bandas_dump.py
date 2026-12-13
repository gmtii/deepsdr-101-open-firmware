#!/usr/bin/env python3
"""
Extrae k_band_presets[] de User/main.c a una cabecera que consume el
simulador.

Existe para que el render y la placa no puedan enseñar listas distintas:
la tabla de verdad esta en el firmware y aqui solo se lee.
"""
import os
import re, sys, pathlib

src = pathlib.Path(sys.argv[1]).read_text(encoding='utf-8')
m = re.search(r'static const band_preset_t k_band_presets\[\] = \{(.*?)\n\};', src, re.S)
if not m:
    sys.exit('no encuentro k_band_presets[]')

# Los numeros de familia se LEEN de main.c, no se copian aqui: son el orden
# en que salen en la columna, y el dia que se reordenen este script tiene que
# reordenarse con ellos o el render enseña una cosa y la placa otra.
fam = {n: int(v) for n, v in
       re.findall(r'#define\s+(BAND_FAM_\w+)\s+(\d+)U', src)
       if n != 'BAND_FAM_COUNT'}
modo = {'DEMOD_MODE_AM': 'AM', 'DEMOD_MODE_SAM': 'SAM', 'DEMOD_MODE_USB': 'USB',
        'DEMOD_MODE_LSB': 'LSB', 'DEMOD_MODE_NFM': 'NFM', 'DEMOD_MODE_WFM': 'WFM'}

filas = []

# LOS NOMBRES QUE VALEN POR UN NUMERO - 10/12/2026.
#
# Un limite de la tabla puede venir como VLF_MIN_HZ en vez de 100: es
# donde ese numero vive, en User/vlf.h, y repetirlo aqui seria tenerlo en
# dos sitios. Se leen de la cabecera los #define que acaban en _HZ.
_CONST = {}
for _cab in ('vlf.h', 'armonico.h'):
    try:
        _t = open(os.path.join(os.path.dirname(sys.argv[1]), _cab),
                  encoding='utf-8').read()
    except OSError:
        continue
    for _m in re.finditer(r'#define\s+(\w+_HZ)\s+(\d+)UL', _t):
        _CONST[_m.group(1)] = int(_m.group(2))


def numero(v):
    if v.endswith('UL'):
        v = v[:-2]
    if v.isdigit():
        return int(v)
    if v in _CONST:
        return _CONST[v]
    sys.exit('no se cuanto vale %s: no esta en vlf.h ni en armonico.h' % v)


for ln in m.group(1).split('\n'):
    ln = re.sub(r'/\*.*?\*/', '', ln).strip()
    if not ln.startswith('{'):
        continue
    # LA FILA ENTERA, TAL COMO ES HOY - 30/09/2026.
    #
    # Esta expresion pedia UN solo valor "UL" y la tabla lleva TRES desde que
    # cada banda guarda principio, final y centro. No fallaba porque make
    # solo regenera esto cuando cambia el .py, y el .py no se habia tocado:
    # sim/bandas_tabla.h llevaba meses siendo una foto vieja que nadie
    # comparaba con nada. Al tocar el fichero por la traduccion salto.
    #
    # Y el nombre es un T("es","en") desde el 29/09/2026.
    #
    # Y DESDE EL 10/12/2026 UN LIMITE PUEDE SER UN NOMBRE, no solo un
    # numero: la fila de VLF usa VLF_MIN_HZ y VLF_MAX_HZ, que es donde esos
    # dos numeros viven de verdad -User/vlf.h-. Escribirlos otra vez aqui
    # seria tener el mismo limite en dos sitios, que es como se acaban
    # contradiciendo. Asi que se resuelven leyendo la cabecera.
    f = re.match(r'\{\s*(?:T\s*\(\s*"([^"]*)"\s*,\s*"([^"]*)"\s*\)|"([^"]*)")'
                 r'\s*,\s*"([^"]*)"\s*,\s*(\w+)\s*,\s*(\w+)\s*,\s*(\w+)\s*,'
                 r'\s*(\w+)\s*,\s*(\w+)\s*,\s*(\w+)\s*\}', ln)
    if not f:
        sys.exit('fila que no entiendo: ' + ln)
    n_es, n_en, n_1, rango = f.group(1), f.group(2), f.group(3), f.group(4)
    nombre = n_es if n_es is not None else n_1
    # LOS DOS NOMBRES. Casi todas las bandas se llaman igual en los dos
    # idiomas ("40 m" es "40 m"), pero no todas: "OL" es "LW". La tabla
    # guardaba uno solo y el banco de anchuras medía, por tanto, medio
    # problema. Ahora van los dos y el banco los mide los dos.
    filas.append((nombre, n_en if n_en is not None else nombre, rango,
                  numero(f.group(7)), modo[f.group(8)], fam[f.group(10)]))

# LAS FAMILIAS, EN LOS DOS IDIOMAS - 30/09/2026.
#
# Desde la traduccion son T("Aficionados","Amateur"), y sacar todas las
# comillas daba SEIS nombres para TRES familias. El banco los listaba como
# seis familias y repartia las bandas por indices que ya no correspondian:
# decia "Radiodifusion tiene 19 bandas" con una rejilla de 16 celdas, o sea
# inventaba un desbordamiento. Un banco que se equivoca en la direccion de
# "hay un fallo" es tan malo como uno que calla.
fn = re.search(r'k_band_familias\[BAND_FAM_COUNT\] = \{(.*?)\};', src, re.S)
familias, familias_en = [], []
if fn:
    for m_ in re.finditer(r'T\s*\(\s*"([^"]*)"\s*,\s*"([^"]*)"\s*\)|"([^"]*)"',
                          fn.group(1)):
        a_, b_, c_ = m_.groups()
        familias.append(a_ if a_ is not None else c_)
        familias_en.append(b_ if b_ is not None else (c_ or ''))

out = ['/* GENERADO por tools/bandas_dump.py desde User/main.c - no editar. */',
       '#ifndef BANDAS_TABLA_H', '#define BANDAS_TABLA_H', '',
       'typedef struct { const char *nombre, *nombre_en, *rango, *modo; unsigned long hz; int familia; } banda_t;', '',
       'static const banda_t banda[] = {']
for n, n_en, r, hz, md, fm in filas:
    out.append('    { "%s", "%s", "%s", "%s", %dUL, %d },' % (n, n_en, r, md, hz, fm))
out.append('};')
out.append('#define N_BANDAS ((int)(sizeof banda / sizeof banda[0]))')
out.append('')
out.append('static const char *const familia_nombre[] = { %s };'
           % ', '.join('"%s"' % f for f in familias))
out.append('static const char *const familia_nombre_en[] = { %s };'
           % ', '.join('"%s"' % f for f in familias_en))
out.append('')
out.append('#endif')
pathlib.Path(sys.argv[2]).write_text('\n'.join(out) + '\n', encoding='utf-8')
print('%d bandas, %d familias' % (len(filas), len(familias)))
