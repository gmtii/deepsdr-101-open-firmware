#!/usr/bin/env python3
"""
LAS BANDERAS DE LOS PAISES, DIBUJADAS AQUI Y GUARDADAS EN BD.BIN.

  python3 tools/bandera_pack.py BANDERA.BIN [--hoja contacto.png]

POR QUE EXISTE - 05/12/2026.

Un usuario del proyecto enseno su propia version del firmware con banderas
en la columna de pais de la lista de FT8 y en el panel del mapa. Se ve bien
y la informacion ya estaba ahi: lo unico que faltaba era pintarla.

DONDE VIVEN, Y POR QUE NO EN LA FLASH. Lo escaso en esta radio son los
15.604 bytes que quedan de flash interna; la zona alta tiene 323.584
libres. Meter 29 kB de dibujos en el sitio apretado teniendo el otro medio
vacio no se sostiene. Van como una seccion mas de BD.BIN, que es la misma
puerta por la que ya entra la fuente del arranque -ver ZA_TIPO_SPLASH en
User/zona_alta.h-, asi que no hay mecanismo nuevo que inventar.

Y eso trae algo que no es un detalle: **las banderas pasan a ser datos, no
firmware**. El dia que un pais cambie la suya se regenera el BD.BIN y el
usuario copia un fichero al pincho. Ni version nueva, ni CRC nuevo, ni
volver a grabar.

POR QUE SE DIBUJAN AQUI Y NO SE COPIAN DE NINGUN SITIO. Dos motivos, y el
segundo es el que manda:

  1. Un fichero de bandera de terceros trae su licencia y su procedencia
     detras, y este proyecto no quiere mas de ninguna de las dos.
  2. **En 24x16 pixeles no cabe un aguila.** Lo que se pinta de Mexico es
     verde-blanco-rojo con una mancha en medio, y eso es lo que hace
     cualquier juego de banderas pequenas. Simplificar no es una concesion
     a la que obligue el formato: es lo unico que entra en los pixeles.
     Si no cabe el detalle, copiar el original no sirve de nada.

EL FORMATO, y por que 4 bits.

  24x16 a 4 bits son 192 bytes por bandera; 153 paises son 29.376.
  A 8 bits con paleta de 256 serian 58.752 y CUATRO VECES mas lectura de
  SPI por repintado; en RGB565 a pelo, 117.504. El desempaquetado de
  nibbles cuesta unos treinta bytes de flash, que es justo lo que no
  sobra, pero ahorra tres cuartas partes del trafico.

  La paleta son 16 colores y viaja DENTRO de la seccion, no compilada en
  el firmware: si viajara compilada, regenerar el fichero con otra paleta
  y no recompilar pintaria los colores cambiados sin que nada avisara.
  Cuesta 32 bytes de SRAM en el que la lee.

    0   'B','A','N','D'
    4   u8  version = 1
    5   u8  ancho  = 24
    6   u8  alto   = 16
    7   u8  colores = 16
    8   u16 cuantas (153)
   10   u16 cero
   12   u32 suma FNV-1a de la tabla de prefijos de dxcc.c
   16   paleta: 16 x u16 RGB565, menor peso primero
   48   las banderas, `cuantas` x (24*16/2) bytes, 4 bits por pixel,
        el de mas peso del byte es el pixel de la izquierda

LA SUMA DE LA TABLA, que es el unico seguro de verdad. El indice de
pais es una posicion en la tabla de User/dxcc.c, asi que si alguien inserta
un pais por el medio y no regenera esto, TODAS las banderas a partir de ahi
se corren una. Un contador que cuadre no lo detecta -insertar y borrar deja
el mismo numero- y el resultado seria la bandera equivocada en una lista
que por lo demas acierta, que es peor que no tener banderas.

Asi que la seccion lleva una suma de la tabla de prefijos y el firmware
la rehace con SU tabla. Si no cuadran no se pinta ninguna, que es la unica
respuesta honrada.
"""
import io
import os
import re
import struct
import sys

ANCHO, ALTO = 24, 16        # la de la lista de FT8
ANCHO_G, ALTO_G = 48, 32    # la del panel del mapa
AQUI = os.path.dirname(os.path.abspath(__file__))
DXCC_C = os.path.join(os.path.dirname(AQUI), 'User', 'dxcc.c')

# ---------------------------------------------------------------------
# LA PALETA. Dieciseis, y ni uno mas: es lo que permiten los 4 bits.
#
# No son los colores oficiales de cada pais -que son decenas de rojos
# distintos- sino los dieciseis que, a este tamano, cubren a los 153 sin
# que nadie note la diferencia. El rojo de Espana y el de Suiza son el
# mismo aqui, y en 24x16 eso no se ve.
# ---------------------------------------------------------------------
PALETA = [
    ('blanco',  0xFFFFFF),
    ('negro',   0x000000),
    ('rojo',    0xD02028),
    ('azul',    0x1030A0),
    ('verde',   0x009048),
    ('amarillo',0xF8D018),
    ('celeste', 0x50A8E0),
    ('naranja', 0xF07818),
    ('granate', 0x801820),
    ('verdeosc',0x006030),
    ('azulosc', 0x101838),
    ('marron',  0x805028),
    ('gris',    0xA0A8B0),
    ('cian',    0x00A0A0),
    ('crema',   0xF0E0B0),
    ('oro',     0xC09030),
]
IDX = {n: i for i, (n, _) in enumerate(PALETA)}

def rgb565(v):
    r, g, b = (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)



# ---------------------------------------------------------------------
# EL LIENZO, Y POR QUE LAS COORDENADAS SON DE UNA REJILLA DE 24x16
#
# Hay DOS tamanos: 24x16 para la columna de pais de la lista y 48x32 para
# el panel del mapa. No es el mismo dibujo ampliado - eso ya se probo y no
# vale, porque un escudo ampliado por un entero sigue siendo la misma
# mancha, solo que mas gorda -.
#
# Pero tampoco son dos tablas de disenos. Las coordenadas de la tabla se
# escriben SIEMPRE sobre una rejilla de referencia de 24x16 y el lienzo
# las lleva a su tamano; lo que cambia con el tamano no son los numeros,
# son las PRIMITIVAS: a 48x32 una estrella es una estrella de cinco puntas
# de verdad y un escudo tiene silueta de escudo, y a 24x16 son un rombo y
# un disco porque es lo unico que entra.
#
# Asi hay un solo sitio donde se dice como es la bandera de Ghana.
# ---------------------------------------------------------------------
W = ANCHO
H = ALTO
GRANDE = False


def _dim(w, h):
    global W, H, GRANDE
    W, H, GRANDE = w, h, (w >= 40)


def rx(x):
    return int(round(x * W / float(ANCHO)))


def ry(y):
    return int(round(y * H / float(ALTO)))


def lienzo(c='blanco'):
    return [[IDX[c]] * W for _ in range(H)]


def _pesos(spec):
    """'rojo' -> ('rojo',1);  'rojo/2' -> ('rojo',2)."""
    out = []
    for t in spec.split(','):
        t = t.strip()
        if '/' in t:
            c, p = t.split('/')
            out.append((c.strip(), int(p)))
        else:
            out.append((t, 1))
    return out


def bandas(d, spec):
    """Franjas proporcionales. d='h' horizontales, 'v' verticales."""
    tr = _pesos(spec)
    total = sum(p for _, p in tr)
    g = lienzo(tr[0][0])
    largo = H if d == 'h' else W
    pos = acum = 0
    for k, (c, p) in enumerate(tr):
        #
        # El corte sale del ACUMULADO, no de la franja suelta. Metiendo la
        # posicion dentro de la division cada franja sale mas estrecha que
        # la anterior: Alemania, que son tres tercios, salia 56/31/12. No
        # se veia en la hoja de contacto y salto al mirar el reparto de
        # color en numeros. El ultimo llega hasta el final a proposito:
        # redondear tambien el borde deja una fila sin pintar, y esa si se
        # ve.
        #
        acum += p
        fin = largo if k == len(tr) - 1 else (largo * acum + total // 2) // total
        if fin <= pos:
            fin = pos + 1
        for i in range(pos, min(fin, largo)):
            if d == 'h':
                g[i] = [IDX[c]] * W
            else:
                for y in range(H):
                    g[y][i] = IDX[c]
        pos = fin
    return g


def rect(g, c, x0, y0, x1, y1):
    """Rectangulo en coordenadas de la rejilla de referencia."""
    for y in range(max(0, ry(y0)), min(H, ry(y1))):
        for x in range(max(0, rx(x0)), min(W, rx(x1))):
            g[y][x] = IDX[c]


def nordica(g, cruz, borde=None):
    """La cruz escandinava: el brazo vertical corrido hacia el asta."""
    if borde:
        rect(g, borde, 7, 0, 11, 16)
        rect(g, borde, 0, 6, 24, 10)
    rect(g, cruz, 8, 0, 10, 16)
    rect(g, cruz, 0, 7, 24, 9)


def cruz(g, c, grueso=4):
    """Cruz centrada de brazos iguales, estilo Suiza."""
    h = grueso / 2.0
    rect(g, c, 12 - h, 3, 12 + h, 13)
    rect(g, c, 5, 8 - h, 19, 8 + h)


def cruz_borde(g, c, grueso=4):
    """Cruz de brazo a brazo, estilo San Jorge."""
    h = grueso / 2.0
    rect(g, c, 12 - h, 0, 12 + h, 16)
    rect(g, c, 0, 8 - h, 24, 8 + h)


def disco(g, c, cx=12, cy=8, r=5):
    px, py, pr = rx(cx), ry(cy), (rx(r) + ry(r)) / 2.0
    for y in range(H):
        for x in range(W):
            if (x - px) ** 2 + (y - py) ** 2 <= pr * pr:
                g[y][x] = IDX[c]


def luna(g, c, fondo, cx=10, cy=8, r=5):
    """Media luna: un disco menos otro corrido. A 48x32 sale mas fina."""
    disco(g, c, cx, cy, r)
    disco(g, fondo, cx + (1.6 if GRANDE else 2), cy, r - (0.8 if GRANDE else 1))


def _poligono(g, c, pts):
    """Relleno por cruces de rayo. Los puntos van en pixeles del lienzo."""
    n = len(pts)
    for y in range(H):
        cortes = []
        for i in range(n):
            x0, y0 = pts[i]
            x1, y1 = pts[(i + 1) % n]
            if (y0 <= y < y1) or (y1 <= y < y0):
                cortes.append(x0 + (y - y0) * (x1 - x0) / float(y1 - y0))
        cortes.sort()
        for k in range(0, len(cortes) - 1, 2):
            for x in range(int(round(cortes[k])), int(round(cortes[k + 1])) + 1):
                if 0 <= x < W:
                    g[y][x] = IDX[c]


def estrella(g, c, cx=12, cy=8, r=3):
    """
    A 24x16 una estrella de cinco puntas no entra: son un rombo con dos
    pelos, y eso es lo que hace cualquier juego de banderas pequenas. A
    48x32 SI entra, y entonces se dibuja de verdad.
    """
    px, py = rx(cx), ry(cy)
    pr = (rx(r) + ry(r)) / 2.0
    if not GRANDE:
        for y in range(H):
            for x in range(W):
                if abs(x - px) + abs(y - py) <= pr:
                    g[y][x] = IDX[c]
        if pr >= 2:
            if 0 <= py - int(pr) < H: g[py - int(pr)][px] = IDX[c]
            if 0 <= py + int(pr) < H: g[py + int(pr)][px] = IDX[c]
        return
    import math
    pts = []
    for k in range(10):
        a = -math.pi / 2.0 + k * math.pi / 5.0
        rr = pr if (k % 2 == 0) else pr * 0.40
        pts.append((px + rr * math.cos(a), py + rr * math.sin(a)))
    _poligono(g, c, pts)


def escudo(g, c, dentro=None, cx=12, cy=8, w=4, h=5):
    """
    EL ESCUDO, Y LO QUE CADA TAMANO ADMITE.

    A 24x16 un escudo son cuatro pixeles: se pinta una mancha del color
    dominante y punto. Fingir heraldica ahi seria ruido.

    A 48x32 el escudo mide del orden de 10x12 y ya tiene SILUETA: hombros
    rectos y punta abajo, que es lo que lo hace reconocible como escudo
    aunque dentro no quepa el dibujo. Si se le pasa `dentro`, lleva ademas
    un corazon de otro color. Sigue sin ser un aguila - en 10x12 no entra
    un aguila - pero ya no es un borron.
    """
    px, py = rx(cx), ry(cy)
    #
    # LOS DOS EN LA MISMA UNIDAD, que es donde fallaba: `pw` se usaba como
    # MEDIO ancho y `ph` como alto ENTERO, asi que el escudo salia el doble
    # de ancho de lo que decia la llamada y lo que se veia era un embudo.
    # Un escudo es mas alto que ancho; si sale al reves, no es un escudo.
    #
    pw, ph = max(1, rx(w) // 2), max(2, ry(h))
    if not GRANDE:
        disco(g, c, cx, cy, (w + h) / 5.0)
        return
    y0 = py - ph // 2
    for k in range(ph):
        y = y0 + k
        if not (0 <= y < H):
            continue
        t = k / float(ph - 1) if ph > 1 else 0.0
        # recto hasta la mitad y despues se estrecha hasta la punta
        med = pw if t < 0.45 else pw * (1.0 - (t - 0.45) / 0.55)
        for x in range(int(round(px - med)), int(round(px + med)) + 1):
            if 0 <= x < W:
                g[y][x] = IDX[c]
    if dentro:
        for k in range(ph):
            y = y0 + k
            if not (0 <= y < H):
                continue
            t = k / float(ph - 1) if ph > 1 else 0.0
            med = pw if t < 0.45 else pw * (1.0 - (t - 0.45) / 0.55)
            med -= max(1.0, pw * 0.35)
            if med <= 0:
                continue
            for x in range(int(round(px - med)), int(round(px + med)) + 1):
                if 0 <= x < W:
                    g[y][x] = IDX[dentro]


def emblema(g, c, cx=12, cy=8, r=2):
    """
    UNA MANCHA REDONDA, A LOS DOS TAMANOS - 06/12/2026, por el usuario.

    Aqui, a tamano grande, se dibujaba un ESCUDO: escudo() con 1,6 de
    ancho por 3,0 de alto. La idea era que el tamano grande llevara mas
    detalle que el chico, y sobre el papel estaba bien.

    En la pantalla era otra cosa. Un escudo macizo de 6 x 12 pixeles, de
    un color plano y sin nada dentro, no se lee como un escudo: se lee
    como una cuna oscura clavada en medio de la bandera. En la de Espana
    -rojo sobre amarillo, en el centro- parecia una flecha. El usuario
    pregunto que era eso, que es exactamente lo que no tiene que pasar.

    Y el argumento que lo sostenia estaba al reves. Este fichero dice,
    desde el primer dia, que EN 24x16 NO CABE UN AGUILA y que lo honrado
    es una mancha. A 48x32 tampoco cabe: lo unico que cambia es que la
    mancha es mas grande, y una silueta vacia a ese tamano promete un
    detalle que no hay. El disco no promete nada, y eso es justo lo que
    hace que no estorbe.

    El escudo de verdad sigue existiendo -escudo()- y lo usan las
    banderas que son UN escudo y poco mas; lo que se ha quitado es
    ponerselo a una bandera de franjas por el hecho de ser grande.
    """
    disco(g, c, cx, cy, r)


def triangulo(g, c, ancho=10):
    pw = rx(ancho)
    for y in range(H):
        d = y if y < H // 2 else (H - 1 - y)
        n = int(pw * (d + 1) / (H / 2.0))
        for x in range(min(n, W)):
            g[y][x] = IDX[c]


def canton(g, c, w=10, h=8):
    rect(g, c, 0, 0, w, h)


def saltire(g, c, grueso=3):
    gr = max(1, rx(grueso))
    for y in range(H):
        cx = int(y * (W - 1) / float(H - 1))
        for k in range(-(gr // 2), gr // 2 + 1):
            for x in (cx + k, W - 1 - cx + k):
                if 0 <= x < W:
                    g[y][x] = IDX[c]


def diag(g, c, grueso=3):
    gr = max(1, rx(grueso))
    for y in range(H):
        cx = int(y * (W - 1) / float(H - 1))
        for k in range(-(gr // 2), gr // 2 + 1):
            x = cx + k
            if 0 <= x < W:
                g[y][x] = IDX[c]


def union(g, w=11, h=8):
    """
    EL CANTON BRITANICO, recortado al canton y no a la bandera entera.

    La primera version lo pintaba con saltire(), que no sabe de cantones,
    y cruzaba Australia de esquina a esquina.

    A 24x16 el canton son 11x8 y solo entra el aspa blanca con las dos
    cruces encima. A 48x32 son 22x16 y ya entran las diagonales ROJAS con
    su filete blanco, que es lo que de verdad distingue esta bandera.
    """
    pw, ph = rx(w), ry(h)
    for y in range(min(ph, H)):
        for x in range(min(pw, W)):
            g[y][x] = IDX['azulosc']

    anchos = (2, 1) if GRANDE else (1, 0)
    for y in range(min(ph, H)):
        c0 = int(y * (pw - 1) / float(ph - 1)) if ph > 1 else 0
        for base in (c0, pw - 1 - c0):
            for k in range(-anchos[0], anchos[0] + 1):
                x = base + k
                if 0 <= x < pw and x < W:
                    g[y][x] = IDX['blanco']
            if GRANDE:
                for k in range(-anchos[1], anchos[1] + 1):
                    x = base + k
                    if 0 <= x < pw and x < W:
                        g[y][x] = IDX['rojo']

    cxw = max(2, pw // 6)
    cyw = max(2, ph // 4)
    rect_px(g, 'blanco', pw // 2 - cxw // 2, 0, pw // 2 + cxw // 2 + 1, ph)
    rect_px(g, 'blanco', 0, ph // 2 - cyw // 2, pw, ph // 2 + cyw // 2 + 1)
    rect_px(g, 'rojo', pw // 2 - cxw // 4, 0, pw // 2 + cxw // 4 + 1, ph)
    rect_px(g, 'rojo', 0, ph // 2 - cyw // 4, pw, ph // 2 + cyw // 4 + 1)


def rombo(g, c, cx=12, cy=8, w=7, h=5):
    """El rombo de Brasil. Un escudo ahi seria otra bandera."""
    px, py = rx(cx), ry(cy)
    pw, ph = max(2, rx(w)), max(2, ry(h))
    for y in range(H):
        for x in range(W):
            if abs(x - px) / float(pw) + abs(y - py) / float(ph) <= 1.0:
                g[y][x] = IDX[c]


def hoja(g, c, cx=12, cy=8, r=3):
    """
    La hoja de arce, en lo que da de si. A 24x16 es una mancha; a 48x32 se
    le pueden poner los tres lobulos y el rabillo, que es lo que la hace
    reconocible de lejos. No es la hoja del original ni lo pretende.
    """
    px, py = rx(cx), ry(cy)
    pr = (rx(r) + ry(r)) / 2.0
    if not GRANDE:
        disco(g, c, cx, cy, r)
        return
    for y in range(H):
        for x in range(W):
            dx, dy = (x - px) / pr, (y - py) / pr
            if abs(dx) <= 1.0 and -1.1 <= dy <= 0.25 and \
               abs(dx) <= 1.0 - 0.55 * abs(dy + 0.4):
                g[y][x] = IDX[c]
            if abs(dx) <= 0.22 and 0.0 <= dy <= 1.0:
                g[y][x] = IDX[c]
            if 0.25 <= abs(dx) <= 1.0 and -0.35 <= dy <= 0.15:
                g[y][x] = IDX[c]


def _rom(c, *a): return lambda g: rombo(g, c, *a)
def _hoj(c, *a): return lambda g: hoja(g, c, *a)
def _uni(w=11, h=8): return lambda g: union(g, w, h)


def rect_px(g, c, x0, y0, x1, y1):
    """Rectangulo en PIXELES del lienzo, para quien ya ha hecho la cuenta."""
    for y in range(max(0, y0), min(H, y1)):
        for x in range(max(0, x0), min(W, x1)):
            g[y][x] = IDX[c]
# ---------------------------------------------------------------------
# LA TABLA. Un renglon por pais, EN EL ORDEN DE User/dxcc.c.
#
# El nombre que va delante no es decorativo: el generador lo compara con
# el que lee de dxcc.c y se planta si no cuadran. Es la primera de las dos
# redes -la otra es la suma que comprueba el firmware al arrancar- y la
# que avisa en el PC, que es donde se puede arreglar.
# ---------------------------------------------------------------------
def D(d, spec, *ops):
    def hacer():
        g = bandas(d, spec)
        for op in ops:
            op(g)
        return g
    return hacer

def _emb(c, *a): return lambda g: emblema(g, c, *a)
def _dis(c, *a): return lambda g: disco(g, c, *a)
def _nor(c, b=None): return lambda g: nordica(g, c, b)
def _cru(c, gr=4): return lambda g: cruz(g, c, gr)
def _crb(c, gr=4): return lambda g: cruz_borde(g, c, gr)
def _tri(c, w=10): return lambda g: triangulo(g, c, w)
def _can(c, w=10, h=8): return lambda g: canton(g, c, w, h)
def _sal(c, gr=3): return lambda g: saltire(g, c, gr)
def _dia(c, gr=3): return lambda g: diag(g, c, gr)
def _est(c, *a): return lambda g: estrella(g, c, *a)
def _lun(c, f, *a): return lambda g: luna(g, c, f, *a)
def _rec(c, x0, y0, x1, y1): return lambda g: rect(g, c, x0, y0, x1, y1)

def _groen(g):
    """
    Groenlandia es la unica que no sale de las primitivas: su disco esta
    partido por la mitad -rojo arriba, blanco abajo- y justo al reves que
    el fondo. Media docena de lineas antes que una primitiva que no usaria
    nadie mas.
    """
    px, py = rx(9), ry(8)
    pr = (rx(5) + ry(5)) / 2.0
    for y in range(H):
        for x in range(W):
            if (x - px) ** 2 + (y - py) ** 2 <= pr * pr:
                g[y][x] = IDX['rojo'] if y < H // 2 else IDX['blanco']


FR = D('v', 'azul,blanco,rojo')          # las de ultramar frances
IT = D('v', 'verde,blanco,rojo')         # las islas italianas
GR = D('h', 'azul,blanco,azul,blanco,azul,blanco,azul,blanco,azul',
       _can('azul', 10, 8), _cru('blanco', 2))

DISENOS = [
 ("Croacia",       D('h', 'rojo,blanco,azul', _emb('rojo', 12, 8, 2))),
 ("Malta",         D('v', 'blanco,rojo')),
 ("Portugal",      D('v', 'verdeosc/2,rojo/3', _emb('amarillo', 9, 8, 3))),
 ("Azores",        D('v', 'azul/1,blanco/2', _emb('amarillo', 14, 8, 2))),
 ("Alemania",      D('h', 'negro,rojo,amarillo')),
 ("Bosnia",        D('h', 'azul', _tri('amarillo', 14))),
 ("Baleares",      D('h', 'amarillo,rojo,amarillo,rojo,amarillo,rojo,amarillo,rojo',
                     _can('granate', 8, 8), _emb('blanco', 4, 4, 2))),
 ("Canarias",      D('v', 'blanco,azul,amarillo')),
 ("Ceuta-Melilla", D('v', 'blanco', _dia('negro', 5), _emb('rojo', 12, 8, 2))),
 # ESPANA, SIN MARCA - 06/12/2026, por el usuario: "quitaselo".
 #
 # Y es la que mejor se puede permitir no llevarla. La marca de una
 # bandera de franjas esta ahi para distinguirla de otra igual: Mexico
 # de Italia, Moldavia de Rumania, Eslovaquia de Eslovenia y de Serbia.
 # Rojo-amarillo-rojo con la franja de en medio del DOBLE de ancha no se
 # parece a ninguna otra de las 153, asi que la marca no distinguia nada:
 # solo era una mancha en el centro.
 #
 # Y encima en el sitio equivocado. El escudo de la bandera espanola no
 # va centrado, va hacia el asta; una mancha en el medio no es "el
 # escudo mal dibujado", es otra bandera.
 ("Espana",        D('h', 'rojo/1,amarillo/2,rojo/1')),
 ("Irlanda",       D('v', 'verde,blanco,naranja')),
 ("Moldavia",      D('v', 'azul,amarillo,rojo', _emb('rojo', 12, 8, 2))),
 ("Estonia",       D('h', 'azul,negro,blanco')),
 ("Bielorrusia",   D('h', 'rojo/2,verde/1', _rec('blanco', 0, 0, 4, 16),
                     _rec('rojo', 1, 2, 3, 5), _rec('rojo', 1, 9, 3, 12))),
 ("Francia",       FR),
 ("Inglaterra",    D('h', 'blanco', _crb('rojo', 4))),
 ("Isla de Man",   D('h', 'rojo', _emb('blanco', 12, 8, 3))),
 ("Irlanda N.",    D('h', 'blanco', _crb('rojo', 4), _emb('blanco', 12, 8, 2))),
 ("Jersey",        D('h', 'blanco', _sal('rojo', 3), _emb('rojo', 12, 6, 2))),
 ("Escocia",       D('h', 'azul', _sal('blanco', 3))),
 ("Guernsey",      D('h', 'blanco', _crb('rojo', 4), _crb('amarillo', 2))),
 ("Gales",         D('h', 'blanco,verde', _emb('rojo', 12, 8, 3))),
 ("Hungria",       D('h', 'rojo,blanco,verde')),
 ("Liechtenstein", D('h', 'azul,rojo', _emb('amarillo', 5, 4, 2))),
 ("Suiza",         D('h', 'rojo', _cru('blanco', 4))),
 ("Vaticano",      D('v', 'amarillo,blanco', _emb('oro', 17, 8, 3))),
 ("Italia",        IT),
 ("Cerdena",       D('h', 'blanco', _crb('rojo', 4), _dis('negro', 5, 4, 1.4),
                     _dis('negro', 18, 4, 1.4), _dis('negro', 5, 12, 1.4),
                     _dis('negro', 18, 12, 1.4))),
 ("Sicilia",       D('h', 'amarillo', _dia('rojo', 24), _emb('crema', 12, 8, 3))),
 ("Noruega",       D('h', 'rojo', _nor('azul', 'blanco'))),
 ("Luxemburgo",    D('h', 'rojo,blanco,celeste')),
 ("Lituania",      D('h', 'amarillo,verde,rojo')),
 ("Bulgaria",      D('h', 'blanco,verde,rojo')),
 ("Austria",       D('h', 'rojo,blanco,rojo')),
 ("Aland",         D('h', 'azul', _nor('amarillo'), _nor('rojo'))),
 ("Finlandia",     D('h', 'blanco', _nor('azul'))),
 ("Rep. Checa",    D('h', 'blanco,rojo', _tri('azul', 11))),
 ("Eslovaquia",    D('h', 'blanco,azul,rojo', _emb('rojo', 8, 8, 3))),
 ("Belgica",       D('v', 'negro,amarillo,rojo')),
 ("Feroe",         D('h', 'blanco', _nor('rojo', 'azul'))),
 ("Dinamarca",     D('h', 'rojo', _nor('blanco'))),
 ("Holanda",       D('h', 'rojo,blanco,azul')),
 ("Eslovenia",     D('h', 'blanco,azul,rojo', _emb('azul', 7, 5, 2))),
 ("Suecia",        D('h', 'azul', _nor('amarillo'))),
 ("Polonia",       D('h', 'blanco,rojo')),
 ("Dodecaneso",    GR),
 ("Creta",         GR),
 ("Grecia",        GR),
 ("San Marino",    D('h', 'blanco,celeste', _emb('oro', 12, 8, 3))),
 ("Turquia",       D('h', 'rojo', _lun('blanco', 'rojo', 9, 8, 5),
                     _est('blanco', 15, 8, 2))),
 ("Islandia",      D('h', 'azul', _nor('rojo', 'blanco'))),
 ("Corcega",       D('h', 'blanco', _dis('negro', 12, 8, 4))),
 ("Ucrania",       D('h', 'azul,amarillo')),
 ("Letonia",       D('h', 'granate/2,blanco/1,granate/2')),
 ("Rumania",       D('v', 'azul,amarillo,rojo')),
 ("Serbia",        D('h', 'rojo,azul,blanco', _emb('rojo', 8, 8, 3))),
 ("Macedonia",     D('h', 'rojo', _dis('amarillo', 12, 8, 3), _sal('amarillo', 2),
                     _crb('amarillo', 2))),
 ("Kosovo",        D('h', 'azul', _emb('amarillo', 12, 9, 4))),
 ("Albania",       D('h', 'rojo', _emb('negro', 12, 8, 4))),
 ("Gibraltar",     D('h', 'blanco/2,rojo/1', _emb('rojo', 12, 6, 3))),
 ("Monaco",        D('h', 'rojo,blanco')),
 ("Montenegro",    D('h', 'rojo', _rec('oro', 0, 0, 24, 1), _rec('oro', 0, 15, 24, 16),
                     _emb('oro', 12, 8, 4))),
 ("Rusia",         D('h', 'blanco,azul,rojo')),
 ("Kazajistan",    D('h', 'celeste', _dis('amarillo', 13, 7, 3),
                     _rec('amarillo', 1, 2, 3, 14))),
 ("Kirguistan",    D('h', 'rojo', _dis('amarillo', 12, 8, 4))),
 ("Tayikistan",    D('h', 'rojo,blanco,verde', _emb('oro', 12, 8, 2))),
 ("Turkmenistan",  D('h', 'verde', _rec('rojo', 1, 0, 5, 16),
                     _lun('blanco', 'verde', 11, 6, 4))),
 ("Uzbekistan",    D('h', 'celeste,blanco,verde', _lun('blanco', 'celeste', 5, 4, 3))),
 ("Azerbaiyan",    D('h', 'celeste,rojo,verde', _lun('blanco', 'rojo', 11, 8, 3))),
 ("Georgia",       D('h', 'blanco', _crb('rojo', 4), _emb('rojo', 5, 4, 1),
                     _emb('rojo', 18, 4, 1), _emb('rojo', 5, 12, 1),
                     _emb('rojo', 18, 12, 1))),
 ("Armenia",       D('h', 'rojo,azul,naranja')),
 ("EE.UU.",        D('h', 'rojo,blanco,rojo,blanco,rojo,blanco,rojo',
                     _can('azul', 11, 8), _emb('blanco', 5, 4, 2))),
 ("Hawai",         D('h', 'blanco,rojo,azul,blanco,rojo,azul,blanco,rojo',
                     _uni(11, 8))),
 ("Alaska",        D('h', 'azulosc', _est('amarillo', 16, 11, 2),
                     _est('amarillo', 8, 5, 1))),
 ("Puerto Rico",   D('h', 'rojo,blanco,rojo,blanco,rojo', _tri('azul', 11),
                     _est('blanco', 4, 8, 2))),
 ("Canada",        D('v', 'rojo,blanco,rojo', _hoj('rojo', 12, 8, 3.2))),
 ("Mexico",        D('v', 'verde,blanco,rojo', _emb('marron', 12, 8, 2))),
 ("Argentina",     D('h', 'celeste,blanco,celeste', _dis('amarillo', 12, 8, 2))),
 ("Brasil",        D('h', 'verde', _rom('amarillo', 12, 8, 8, 6),
                     _dis('azul', 12, 8, 3))),
 ("Chile",         D('h', 'blanco,rojo', _can('azul', 8, 8), _est('blanco', 4, 4, 2))),
 ("Colombia",      D('h', 'amarillo/2,azul/1,rojo/1')),
 ("Uruguay",       D('h', 'blanco,azul,blanco,azul,blanco,azul,blanco,azul,blanco',
                     _can('blanco', 10, 8), _dis('amarillo', 5, 4, 3))),
 ("Venezuela",     D('h', 'amarillo,azul,rojo', _est('blanco', 12, 8, 1))),
 ("Peru",          D('v', 'rojo,blanco,rojo')),
 ("Bolivia",       D('h', 'rojo,amarillo,verde')),
 ("Ecuador",       D('h', 'amarillo/2,azul/1,rojo/1', _emb('azul', 12, 8, 2))),
 ("Paraguay",      D('h', 'rojo,blanco,azul', _emb('verde', 12, 8, 2))),
 ("Cuba",          D('h', 'azul,blanco,azul,blanco,azul', _tri('rojo', 10),
                     _est('blanco', 3, 8, 2))),
 ("Rep. Dominic.", D('h', 'azul,rojo', _rec('rojo', 0, 0, 12, 8),
                     _rec('azul', 12, 0, 24, 8), _crb('blanco', 4))),
 ("Costa Rica",    D('h', 'azul/1,blanco/1,rojo/2,blanco/1,azul/1')),
 ("Panama",        D('h', 'blanco', _rec('rojo', 12, 0, 24, 8),
                     _rec('azul', 0, 8, 12, 16), _est('azul', 6, 4, 2),
                     _est('rojo', 18, 12, 2))),
 ("Guatemala",     D('v', 'celeste,blanco,celeste', _emb('verde', 12, 8, 2))),
 ("Barbados",      D('v', 'azul,amarillo,azul', _emb('negro', 12, 8, 2))),
 ("Trinidad",      D('h', 'rojo', _dia('blanco', 6), _dia('negro', 4))),
 ("Antillas Hol.", D('h', 'blanco', _rec('rojo', 0, 6, 24, 10),
                     _rec('azul', 9, 0, 15, 16), _est('blanco', 12, 8, 2))),
 ("Martinica",     FR),
 ("Guadalupe",     FR),
 ("Guayana Fr.",   FR),
 ("Surinam",       D('h', 'verde/1,blanco/1,rojo/2,blanco/1,verde/1',
                     _est('amarillo', 12, 8, 2))),
 ("Granada",       D('h', 'rojo', _rec('amarillo', 3, 3, 21, 13),
                     _rec('verde', 3, 3, 12, 8), _rec('verde', 12, 8, 21, 13),
                     _est('rojo', 12, 8, 2))),
 ("Belice",        D('h', 'rojo/1,azul/4,rojo/1', _emb('blanco', 12, 8, 4))),
 ("Marruecos",     D('h', 'rojo', _est('verde', 12, 8, 3))),
 ("Argelia",       D('v', 'verde,blanco', _lun('rojo', 'blanco', 13, 8, 4))),
 ("Tunez",         D('h', 'rojo', _dis('blanco', 12, 8, 5),
                     _lun('rojo', 'blanco', 12, 8, 3))),
 ("Libia",         D('h', 'rojo,negro,verde', _lun('blanco', 'negro', 11, 8, 3))),
 ("Egipto",        D('h', 'rojo,blanco,negro', _emb('oro', 12, 8, 2))),
 ("Sudafrica",     D('h', 'rojo,blanco,verde,blanco,azul', _tri('negro', 9),
                     _rec('verde', 0, 6, 10, 10))),
 ("Cabo Verde",    D('h', 'azul/5,blanco/1,rojo/1,blanco/1,azul/4',
                     _est('amarillo', 8, 10, 2))),
 ("Madeira",       D('v', 'azul,oro,azul', _crb('rojo', 3))),
 ("Kenia",         D('h', 'negro,rojo,verde', _emb('rojo', 12, 8, 3))),
 ("Tanzania",      D('h', 'verde', _rec('celeste', 0, 8, 24, 16),
                     _dia('amarillo', 7), _dia('negro', 4))),
 ("Zambia",        D('h', 'verde', _rec('rojo', 15, 8, 18, 16),
                     _rec('negro', 18, 8, 21, 16), _rec('naranja', 21, 8, 24, 16),
                     _emb('naranja', 19, 4, 2))),
 ("Zimbabue",      D('h', 'verde,amarillo,rojo,negro,rojo,amarillo,verde',
                     _tri('blanco', 8), _est('rojo', 3, 8, 2))),
 ("Gabon",         D('h', 'verde,amarillo,azul')),
 ("Costa Marfil",  D('v', 'naranja,blanco,verde')),
 ("Ghana",         D('h', 'rojo,amarillo,verde', _est('negro', 12, 8, 2))),
 ("Nigeria",       D('v', 'verde,blanco,verde')),
 ("Senegal",       D('v', 'verde,amarillo,rojo', _est('verde', 12, 8, 2))),
 ("Mauricio",      D('h', 'rojo,azul,amarillo,verde')),
 ("Reunion",       FR),
 ("Madagascar",    D('h', 'rojo,verde', _rec('blanco', 0, 0, 8, 16))),
 ("Japon",         D('h', 'blanco', _dis('rojo', 12, 8, 5))),
 ("China",         D('h', 'rojo', _est('amarillo', 5, 4, 2),
                     _est('amarillo', 10, 2, 1), _est('amarillo', 10, 6, 1))),
 ("Taiwan",        D('h', 'rojo', _can('azul', 11, 8), _est('blanco', 5, 4, 2))),
 ("Corea Sur",     D('h', 'blanco', _dis('rojo', 12, 8, 4),
                     _dis('azul', 12, 10, 2), _emb('negro', 4, 3, 1),
                     _emb('negro', 20, 13, 1))),
 ("India",         D('h', 'naranja,blanco,verde', _dis('azul', 12, 8, 2))),
 ("Singapur",      D('h', 'rojo,blanco', _lun('blanco', 'rojo', 5, 4, 3))),
 ("Tailandia",     D('h', 'rojo/1,blanco/1,azul/2,blanco/1,rojo/1')),
 ("Malasia",       D('h', 'rojo,blanco,rojo,blanco,rojo,blanco,rojo',
                     _can('azul', 11, 8), _lun('amarillo', 'azul', 4, 4, 3))),
 ("Indonesia",     D('h', 'rojo,blanco')),
 ("Filipinas",     D('h', 'azul,rojo', _tri('blanco', 10),
                     _dis('amarillo', 3, 8, 2))),
 ("Australia",     D('h', 'azulosc', _uni(11, 8), _est('blanco', 5, 12, 2),
                     _est('blanco', 18, 6, 2))),
 ("Nueva Zelanda", D('h', 'azulosc', _uni(11, 8), _est('rojo', 17, 5, 1),
                     _est('rojo', 19, 11, 1))),
 ("Israel",        D('h', 'blanco', _rec('azul', 0, 1, 24, 4),
                     _rec('azul', 0, 12, 24, 15), _est('azul', 12, 8, 3))),
 ("Oman",          D('h', 'blanco,rojo,verde', _rec('rojo', 0, 0, 7, 16))),
 ("Emiratos",      D('h', 'verde,blanco,negro', _rec('rojo', 0, 0, 6, 16))),
 ("Qatar",         D('h', 'granate', _rec('blanco', 0, 0, 8, 16))),
 ("Barein",        D('h', 'rojo', _rec('blanco', 0, 0, 8, 16))),
 ("Arabia Saudi",  D('h', 'verde', _rec('blanco', 4, 6, 20, 8),
                     _rec('blanco', 6, 10, 18, 11))),
 ("Kuwait",        D('h', 'verde,blanco,rojo', _tri('negro', 8))),
 ("Irak",          D('h', 'rojo,blanco,negro', _rec('verde', 8, 7, 16, 9))),
 ("Iran",          D('h', 'verde,blanco,rojo', _emb('rojo', 12, 8, 2))),
 ("Pakistan",      D('h', 'verde', _rec('blanco', 0, 0, 6, 16),
                     _lun('blanco', 'verde', 14, 8, 4))),
 ("Banglades",     D('h', 'verdeosc', _dis('rojo', 11, 8, 5))),
 ("Laos",          D('h', 'rojo/1,azul/2,rojo/1', _dis('blanco', 12, 8, 3))),
 ("Camboya",       D('h', 'azul/1,rojo/2,azul/1', _emb('blanco', 12, 8, 3))),
 ("Vietnam",       D('h', 'rojo', _est('amarillo', 12, 8, 4))),
 ("Mongolia",      D('v', 'rojo,azul,rojo', _rec('amarillo', 2, 3, 4, 13))),
 ("Guam",          D('h', 'azulosc', _rec('rojo', 0, 0, 24, 2),
                     _rec('rojo', 0, 14, 24, 16), _emb('celeste', 12, 8, 4))),
 ("N. Caledonia",  FR),
 ("Polinesia Fr.", D('h', 'rojo/1,blanco/2,rojo/1', _emb('amarillo', 12, 8, 3))),
 ("Groenlandia",   D('h', 'blanco,rojo', _groen)),
 ("Pantelaria",    IT),
]



# ---------------------------------------------------------------------
# LOS NOMBRES Y LA TABLA, LEIDOS DE dxcc.c Y NO COPIADOS AQUI
# ---------------------------------------------------------------------
def paises_de_dxcc(ruta):
    s = io.open(ruta, encoding='utf-8', errors='replace').read()
    filas = re.findall(r'#define\s+PAIS_(\d+)\s+(\d+)\s*/\*\s*(.*?)\s*\*/', s)
    por_i = {}
    for a, b, nom in filas:
        # El sufijo va con ceros delante -PAIS_00- asi que se comparan como
        # numeros y no como texto.
        if int(a) != int(b):
            sys.exit('dxcc.c: PAIS_%s vale %s, y tienen que ser el mismo' % (a, b))
        por_i[int(b)] = nom
    if not por_i:
        sys.exit('no encuentro los #define PAIS_n en ' + ruta)
    n = max(por_i) + 1
    if len(por_i) != n:
        sys.exit('faltan indices de pais entre 0 y %d' % (n - 1))
    return [por_i[i] for i in range(n)]


def prefijos_de_dxcc(ruta):
    s = io.open(ruta, encoding='utf-8', errors='replace').read()
    m = re.search(r'k_dxcc\[\][^=]*=\s*\{(.*?)\n\};', s, re.S)
    if not m:
        sys.exit('no encuentro k_dxcc[] en ' + ruta)
    filas = re.findall(r'\{\s*"([^"]*)"\s*,\s*PAIS_(\d+)\s*\}', m.group(1))
    if not filas:
        sys.exit('k_dxcc[] no se deja leer')
    return [(pre, int(i)) for pre, i in filas]


def suma_tabla(prefijos):
    """
    La misma cuenta que hara el firmware sobre SU tabla.

    SOBRE LOS PREFIJOS Y NO SOBRE LOS NOMBRES: los nombres viven por
    idioma -k_pais_off[][IDIOMA_N]- y darian una suma distinta en cada
    imagen, con lo que las banderas solo irian en una de las dos. La tabla
    de prefijos es la que DEFINE el indice y es la misma en los dos.
    """
    h = 0x811C9DC5
    for pre, idx in prefijos:
        for c in pre.encode('ascii') + b'\x00' + bytes([idx]):
            h = ((h ^ c) * 0x01000193) & 0xFFFFFFFF
    return h


def dibuja(w, h):
    """Las 153 al tamano pedido. Devuelve la lista de rejillas."""
    _dim(w, h)
    fuera = []
    for nom, hacer in DISENOS:
        g = hacer()
        if len(g) != h or any(len(f) != w for f in g):
            sys.exit('"%s" no mide %dx%d' % (nom, w, h))
        for f in g:
            for v in f:
                if not (0 <= v < len(PALETA)):
                    sys.exit('"%s" usa un color fuera de la paleta' % nom)
        # Una bandera de un solo color es casi siempre un diseno a medias.
        # No hay ninguna nacional de un color liso.
        if len({v for f in g for v in f}) < 2:
            sys.exit('"%s" ha salido de un solo color a %dx%d' % (nom, w, h))
        fuera.append(g)
    return fuera


def empaqueta(g, w, h):
    out = bytearray()
    for y in range(h):
        for x in range(0, w, 2):
            out.append(((g[y][x] & 0x0F) << 4) | (g[y][x + 1] & 0x0F))
    return bytes(out)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    salida = sys.argv[1]
    hoja = None
    args = sys.argv[2:]
    for i, a in enumerate(args):
        if a == '--hoja' and i + 1 < len(args):
            hoja = args[i + 1]

    nombres = paises_de_dxcc(DXCC_C)
    print('  %d paises en User/dxcc.c' % len(nombres))
    if len(DISENOS) != len(nombres):
        sys.exit('la tabla de disenos tiene %d y dxcc.c %d'
                 % (len(DISENOS), len(nombres)))
    for i, (esperado, _) in enumerate(DISENOS):
        if esperado != nombres[i]:
            sys.exit('el pais %d es "%s" en dxcc.c y aqui pone "%s": '
                     'la tabla se ha descolocado' % (i, nombres[i], esperado))
    print('  los %d nombres cuadran con la tabla de disenos' % len(nombres))

    prefijos = prefijos_de_dxcc(DXCC_C)
    print('  %d prefijos en k_dxcc[]' % len(prefijos))
    if max(i for _, i in prefijos) != len(nombres) - 1:
        sys.exit('k_dxcc[] apunta a un pais que no existe')
    suma = suma_tabla(prefijos)

    chicas = dibuja(ANCHO, ALTO)
    grandes = dibuja(ANCHO_G, ALTO_G)

    cab = struct.pack('<4sBBBBHBBHI', b'BAND', 2, ANCHO, ALTO, len(PALETA),
                      len(DISENOS), ANCHO_G, ALTO_G, 0, suma)
    pal = b''.join(struct.pack('<H', rgb565(v)) for _, v in PALETA)
    datos = b''.join(empaqueta(g, ANCHO, ALTO) for g in chicas) \
          + b''.join(empaqueta(g, ANCHO_G, ALTO_G) for g in grandes)
    todo = cab + pal + datos
    io.open(salida, 'wb').write(todo)

    print('  paleta %d colores' % len(PALETA))
    print('  chica  %dx%d  %d B cada una' % (ANCHO, ALTO, ANCHO * ALTO // 2))
    print('  grande %dx%d  %d B cada una' % (ANCHO_G, ALTO_G, ANCHO_G * ALTO_G // 2))
    print('  suma de la tabla de prefijos %08X' % suma)
    print('  %s: %d bytes (%.1f kB)' % (salida, len(todo), len(todo) / 1024.0))

    if hoja:
        escribe_hoja(hoja, grandes, ANCHO_G, ALTO_G)
    return 0


def escribe_hoja(ruta, rejillas, w, h):
    """
    UNA HOJA DE CONTACTO PARA MIRARLAS.

    Ningun banco puede decir si la bandera de Ghana esta bien: eso lo dice
    un ojo. Lo que si se puede es ponerlas todas juntas y mirarlas, que es
    la unica comprobacion que vale para esto. Se saca la GRANDE, que es la
    que lleva el detalle que hay que revisar.
    """
    import zlib
    cols, esc, sep = 12, 2, 4
    filas = (len(rejillas) + cols - 1) // cols
    Wp = cols * (w * esc + sep) + sep
    Hp = filas * (h * esc + sep) + sep
    img = [[(32, 32, 32)] * Wp for _ in range(Hp)]
    for k, g in enumerate(rejillas):
        cx = sep + (k % cols) * (w * esc + sep)
        cy = sep + (k // cols) * (h * esc + sep)
        for y in range(h * esc):
            for x in range(w * esc):
                v = PALETA[g[y // esc][x // esc]][1]
                img[cy + y][cx + x] = ((v >> 16) & 255, (v >> 8) & 255, v & 255)
    crudo = b''.join(b'\x00' + bytes(b for px in f for b in px) for f in img)

    def trozo(t, d):
        c = t + d
        return struct.pack('>I', len(d)) + c + struct.pack('>I', zlib.crc32(c))
    png = (b'\x89PNG\r\n\x1a\n'
           + trozo(b'IHDR', struct.pack('>IIBBBBB', Wp, Hp, 8, 2, 0, 0, 0))
           + trozo(b'IDAT', zlib.compress(crudo, 9))
           + trozo(b'IEND', b''))
    io.open(ruta, 'wb').write(png)
    print('  hoja de contacto en %s (%dx%d)' % (ruta, Wp, Hp))


sys.exit(main())
