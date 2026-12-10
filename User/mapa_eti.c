#include "mapa_eti.h"
#include "mapa_bin.h"
#include "dxcc.h"
#include "idioma.h"
#include "font_ui_14.h"
#include "font_ui_14b.h"
#include "font_ui_18b.h"
#include "bandera.h"
#include <math.h>

/* ---------------------------------------------------------------------
 * EL ESTADO, Y LO QUE OCUPA
 * ---------------------------------------------------------------------
 *
 *   la lista de etiquetas   MAPA_ETI_MAX x 24 B   =  288 B
 *   los arcos en pixeles    6 x 17 x 4 B          =  408 B
 *   el elegido y su ficha                         =   32 B
 *
 * No hay copia de los arcos en grados: se recalculan enteros en cada
 * repintado -que ocurre cuando algo cambia, no treinta veces por segundo-
 * y asi la cuenta de la esfera esta en un sitio. Ver mapa_eti.h.
 */

typedef struct {
    char     call[MAPA_ETI_CALL];
    char     loc[MAPA_ETI_LOC];
    /*
     * La posicion en centesimas de grado, GUARDADA y no vuelta a sacar del
     * localizador - 13/10/2026.
     *
     * Antes la ficha la recalculaba con mapa_loc_a_cent(e->loc) cada vez
     * que se tocaba una etiqueta. Eso valia mientras todo lo que entraba
     * aqui tuviera localizador; un avion no lo tiene. Guardarla cuesta
     * ocho bytes por entrada -96 en total- y ademas le quita una
     * conversion a la ficha.
     */
    int32_t  lon_c, lat_c;
    int16_t  px, py;          /* la marca de la estacion */
    int16_t  ex, ey, ew;      /* la caja del texto: esquina y ancho */
    int16_t  snr;
    uint16_t minuto;
    uint8_t  veces;           /* cuantos mensajes suyos hay en la lista */
    uint8_t  elegida;
    uint8_t  avion;           /* ver mapa_eti_dx_t */
    /*
     * LO QUE SE SABE ADEMAS DEL NOMBRE - 19/10/2026. En un avion, su OACI
     * y su modelo. Ver mapa_eti_dx_t::extra.
     *
     * SE GUARDA EN LA ENTRADA Y NO SE DEJA UN PUNTERO, aunque el puntero
     * costaria 48 bytes en vez de 384. Dos razones:
     *
     *   - el buffer de quien llama se reutiliza en cada vuelta de su
     *     bucle, asi que el puntero apuntaria al ultimo avion de la lista
     *     para todas las etiquetas;
     *   - y los datos de la ficha tienen que vivir en la entrada, que es
     *     justo lo que se arreglo el 13/10 (ver el comentario de
     *     sel_copia()): si no, la ficha sale bien o mal segun el orden en
     *     que el que llama haga las cosas.
     */
    char     extra[MAPA_ETI_EXTRA];
    /*
     * La frecuencia de audio y el desfase; ver mapa_eti_dx_t. Van en la
     * ENTRADA por lo mismo que `extra`: los datos de la ficha tienen que
     * vivir aqui, o la ficha sale bien o mal segun el orden en que el que
     * llama haga las cosas.
     */
    uint16_t hz;
    int16_t  dt_x10;
} eti_t;

static mapa_caja_t s_caja;
static uint8_t     s_hay_caja;

static int32_t s_qth_lon, s_qth_lat;   /* centesimas de grado */
static uint8_t s_hay_qth;

static eti_t   s_eti[MAPA_ETI_MAX];
static uint8_t s_n;
static uint8_t s_tope;

static int16_t s_arco[MAPA_ETI_RAYOS][MAPA_ETI_PTS][2];
static uint8_t s_arco_pts[MAPA_ETI_RAYOS];
static uint8_t s_arcos;

/* El elegido. Se guarda ENTERO y no un indice: ver mapa_eti.h. */
static char     s_sel[MAPA_ETI_CALL];
static char     s_sel_loc[MAPA_ETI_LOC];
static int16_t  s_sel_snr;
static uint16_t s_sel_min;
static uint16_t s_sel_km;
static int16_t  s_sel_az;
static uint8_t  s_sel_veces;
/* Ver mapa_eti_dx_t: la frecuencia de audio y el desfase, o
 * MAPA_ETI_SIN_DATO. */
static uint16_t s_sel_hz;
static int16_t  s_sel_dt;
/* 1 = el elegido es un avion: ni "DX" delante ni pais. Ver mapa_eti.h. */
static uint8_t  s_sel_avion;
/* Lo que se sabe del elegido ademas de su nombre: en un avion, su OACI y
 * su modelo. Se copia SOLO del elegido - ver mapa_eti_dx_t::extra. Treinta
 * y dos bytes porque el modelo mas largo que genera tools/icao24.py son 23
 * mas los seis de la OACI, el espacio y el cero. */
static char     s_sel_extra[32];
static uint8_t  s_sel_visto;    /* lo han vuelto a ofrecer en este fotograma */

#define ETI_SEP     6     /* del punto al texto */
#define ETI_PAD     3     /* del texto al borde de su chapa */
#define ETI_ALTO    16
#define ETI_MARGEN  8

/*
 * ===================================================================
 * LA FICHA DEL ELEGIDO, QUE HA CRECIDO - 05/12/2026, por el usuario.
 * ===================================================================
 *
 * Era una tira de 40 px con TODO en un renglon de corrido:
 *
 *   DX 4X1UF KM72 · Israel · 3529 km · AZ 92 · -8 dB · hace 0 min
 *
 * y eso tenia dos problemas. El primero es que no cabia: con el nombre de
 * pais mas largo el renglon se pasa del hueco y gfx2_text_in() lo recorta
 * POR LA DERECHA, o sea que lo que se pierde es "hace N min" -lo ultimo- y
 * no hay nada en pantalla que diga que se ha perdido. El segundo es que
 * seis datos seguidos separados por puntos se leen como una sola cosa
 * larga: para sacar el rumbo hay que ir contando puntos.
 *
 * Ahora son 76 px y tres piezas, de izquierda a derecha:
 *
 *   la bandera  la grande, 48x32, de BD.BIN. No se pone si no hay fichero
 *               o si el prefijo no esta en la tabla.
 *   quien es    "DX 4X1UF KM72" en letra grande.
 *   lo demas    el resto del mismo renglon de siempre, partido en DOS
 *               lineas por un separador que caiga bien. Partirlo es lo
 *               que hace que ya no se recorte nada.
 *
 * Las dos ultimas salen de mapa_eti_texto(), que NO se ha tocado: es la
 * que el banco comprueba entera y la que decide que se dice y que no. Lo
 * unico que hace el dibujo es cortarla por los separadores.
 *
 * HUBO UNA CUARTA PIEZA Y DURO UNA TARDE: una rosa con el rumbo marcado
 * en el borde y los grados dentro. La quito el usuario nada mas verla, y
 * tenia razon: el rumbo ya va escrito en el renglon de abajo, asi que lo
 * unico que anadia era un circulo con un numero suelto que hay que
 * preguntar que es. No se vuelve a proponer.
 */
/* El radio del anillo que rodea al elegido. El punto de una estacion mide
 * seis pixeles, asi que nueve deja aire alrededor sin taparlo. */
#define ETI_ANILLO_R   9

#define ETI_FICHA_H   76
#define FICHA_BAN_X   10     /* donde empieza la bandera grande */
#define FICHA_TXT_X   70     /* y donde empieza el texto */
/*
 * LOS NUMEROS, CADA UNO BAJO SU ROTULO - 06/12/2026, por el usuario.
 *
 * Antes iban todos seguidos separados por puntos medios, y seis datos
 * en fila se leen como una sola cosa larga: para sacar el rumbo habia
 * que ir contando puntos. Ahora son seis columnas con el rotulo encima
 * en gris y el numero debajo.
 *
 * Seis columnas de 68 px a partir de la 370 terminan en la 778, y el
 * hueco util de la ficha acaba en la 782. Los peores casos medidos con
 * font_ui_14b: la distancia "19904" son 45 px, el rotulo mas ancho
 * ("Audio Hz") 62. Caben los dos.
 */
#define FICHA_COL0   370     /* donde empieza la primera columna */
#define FICHA_COL_W   68     /* y cuanto mide cada una */
#define FICHA_ROT_Y   16     /* el rotulo, desde el borde de arriba */
#define FICHA_VAL_Y   38     /* y el numero debajo */

/* ------------------------------------------------------------------ */
/* Cadenas, sin sprintf: la misma politica que settings.c y main.c.    */
/* ------------------------------------------------------------------ */
/*
 * UNA LETRA, Y SOLO SI CABE.
 *
 * El mismo tope que pon_txt(): se para en tope-1 para que siempre quede
 * sitio para el '\0'. Existe porque los sitios donde se escribia un
 * caracter suelto -el signo del dB, la x de las veces- lo hacian con un
 * b[i++] a pelo, sin mirar nada.
 */
static uint8_t pon_car(char *b, uint8_t i, uint8_t tope, char c)
{
    if (i < (uint8_t)(tope - 1U)) { b[i++] = c; }
    return i;
}

/*
 * EL TOPE TAMBIEN AQUI - 16/10/2026, Y ESTO SE SALIA DE LA PILA.
 *
 * pon_txt() y pon_punto() reciben `tope` y lo respetan; pon_u32() no lo
 * recibia siquiera, asi que escribia sus digitos donde cayeran. Como la
 * ficha arma la cadena a trozos -indicativo, localizador, pais,
 * kilometros, azimut, dB, veces, "hace N min"- y los numeros van al
 * final, bastaba una ficha larga para que los ultimos digitos cayeran
 * FUERA del char buf[80] de mapa_eti_ficha(), que vive en la pila.
 *
 * Medido con AddressSanitizer sobre el banco: con ZL4AA en RE78, SNR -25,
 * x12 y hace 600 minutos, se escribian TRES BYTES detras de buf. En la
 * pila de esa funcion, detras de buf, estan `t`, `x`, `y` y `w`.
 *
 * El banco no lo veia porque sim/mapa_eti.c declaraba su buffer de 96 y
 * no de 80: estaba probando con mas sitio del que tiene la radio. Ya son
 * los dos de 80.
 */
static uint8_t pon_u32(char *b, uint8_t i, uint8_t tope, uint32_t v)
{
    char tmp[12];
    uint8_t n = 0U;

    if (v == 0UL) { return pon_car(b, i, tope, '0'); }
    while (v > 0UL && n < (uint8_t)sizeof tmp) {
        tmp[n++] = (char)('0' + (char)(v % 10UL));
        v /= 10UL;
    }
    while (n > 0U) { i = pon_car(b, i, tope, tmp[--n]); }
    return i;
}

static uint8_t pon_txt(char *b, uint8_t i, uint8_t tope, const char *t)
{
    while (*t != '\0' && i < (uint8_t)(tope - 1U)) { b[i++] = *t++; }
    return i;
}

static uint8_t pon_punto(char *b, uint8_t i, uint8_t tope)
{
    /* " · ", el mismo separador que usan las filas de Informacion. */
    i = pon_txt(b, i, tope, " \xC2\xB7 ");
    return i;
}

static uint8_t mismo(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) { return 0U; }
        a++; b++;
    }
    return (uint8_t)(*a == *b);
}

static void copia(char *d, const char *o, uint8_t tope)
{
    uint8_t i = 0U;

    if (o != 0) {
        while (o[i] != '\0' && i < (uint8_t)(tope - 1U)) { d[i] = o[i]; i++; }
    }
    d[i] = '\0';
}

/* ------------------------------------------------------------------ */
/*
 * EL CONTRASTE, Y POR QUE SE MIRA EN CALIENTE.
 *
 * El color del rotulo lo trae el .map, y el packer solo comprueba UN par:
 * que la marca se vea sobre el mar. Nadie ha comprobado nunca que el
 * rotulo se vea sobre la chapa, y entre los cien tipos hay alguno con el
 * rotulo casi del mismo tono que el fondo del boton -el 027 lo tiene en
 * 0E3020 sobre un mar 020300-. Un indicativo que no se lee no es un
 * indicativo.
 *
 * Asi que aqui se mide: si la diferencia de luminancia no llega al mismo
 * CONTRASTE_MINIMO que ya usa el packer para la marca, se pinta con la
 * tinta de siempre, que por construccion si se ve sobre la chapa -es la
 * que llevan los dos mandos del zoom-. Es una linea y evita entregar cien
 * mapas de los que unos cuantos no enseñan nada.
 */
#define ETI_CONTRASTE 48L

static int32_t luz(uint32_t c)
{
    return (299L * (int32_t)((c >> 16) & 0xFFUL)
          + 587L * (int32_t)((c >> 8) & 0xFFUL)
          + 114L * (int32_t)(c & 0xFFUL)) / 1000L;
}

static uint32_t tinta_legible(const mapa_tinte_t *t)
{
    int32_t d = luz(t->rotulo) - luz(t->boton);

    if (d < 0L) { d = -d; }
    return (d >= ETI_CONTRASTE) ? t->rotulo : t->tinta;
}

/* ------------------------------------------------------------------ */
/*
 * ======================================================================
 * EL TOPE ES EL DEL BUFFER, Y NADA MAS - 28/10/2026
 * ======================================================================
 *
 * *** DOCE EN MODO LISTA Y CINCO EN MODO MAPA, Y TENIAN QUE SER LOS
 * MISMOS. ***
 *
 * Aqui ponia esto:
 *
 *     n = 4 + c->esc      (recortado a MAPA_ETI_MAX)
 *
 * o sea CINCO etiquetas con el mapamundi puesto, que es la escala 1. Doce
 * aviones decodificados, cinco con nombre. Los PUNTOS salian los doce
 * -eso lo pinta ft8_mapa_pinta() y no pasa por aqui-, pero los nombres no,
 * y el usuario los contaba.
 *
 * Y ESE NUMERO SOBRA DESDE EL 13/10/2026. Ese dia se le puso a
 * mapa_eti_pon() el reparto de SEIS COLOCACIONES: antes de escribir una
 * etiqueta se prueban derecha, izquierda, un renglon arriba y otro abajo,
 * y solo se rinde si las seis chocan con una que ya este puesta. O sea que
 * desde entonces el apelotonamiento lo resuelve un choque medido en
 * pixeles, que es el dato de verdad.
 *
 * Con los dos mecanismos puestos manda el peor: el "4 + escala" es un
 * numero puesto a ojo y se dispara ANTES de mirar si la etiqueta cabia.
 * Tiraba informacion que si entraba.
 *
 * Asi que el tope vuelve a ser lo unico que de verdad es un tope: el
 * tamaño del array, que son MAPA_ETI_MAX y cuesta lo mismo lleno que
 * vacio. Quien decide cuantas se ven es el choque.
 *
 * EN EL MAPAMUNDI SE SEGUIRAN VIENDO POCAS, y eso esta bien: ahi Europa
 * entera mide treinta pixeles y no caben. La diferencia es que ahora no
 * caben porque no caben, y no porque un numero lo hubiera decidido antes
 * de medir.
 *
 * El parametro se queda en la firma a proposito: esta funcion contesta
 * "cuantas caben en ESTA caja", y si algun dia el tope vuelve a depender
 * de la caja no hay que tocar a quien llama.
 */
uint8_t mapa_eti_tope(const mapa_caja_t *c)
{
    (void)c;
    return (uint8_t)MAPA_ETI_MAX;
}

void mapa_eti_empieza(const mapa_caja_t *c, const char *qth)
{
    s_n = 0U;
    s_arcos = 0U;
    s_sel_visto = 0U;
    s_hay_caja = 0U;
    s_hay_qth = 0U;

    if (c == 0) { return; }
    s_caja = *c;
    s_hay_caja = 1U;
    s_tope = mapa_eti_tope(c);

    if (qth != 0 && qth[0] != '\0'
        && mapa_loc_a_cent(qth, &s_qth_lon, &s_qth_lat)) {
        s_hay_qth = 1U;
    }
}

uint8_t mapa_eti_n(void) { return s_n; }

/* ------------------------------------------------------------------ */
/*
 * EL ARCO: la ortodromica partida en MAPA_ETI_PTS puntos.
 *
 * Interpolacion esferica (slerp) entre los dos vectores unitarios. No se
 * interpolan longitud y latitud por separado, que es el error clasico y
 * da precisamente la raya recta del mapa plano -el camino equivocado-.
 *
 * DIECISEIS TRAMOS, y el numero sale de una cuenta: el tramo mas largo
 * posible es media vuelta al mundo entre dieciseis, o sea 1.250 km, y la
 * flecha de esa cuerda contra su arco son 6.371*(1-cos(0,098)) = 30 km.
 * En un mundo de 800 px eso es 0,6 pixeles a escala 1 y 4,8 a escala 8;
 * con MAPA_ETI_PTS a 17 queda en 0,15 y 1,2. Por debajo del grosor de la
 * raya, que es lo que hay que pedirle.
 */
static void arco_calcula(uint8_t slot, int32_t lon_c, int32_t lat_c)
{
    const float g2r = 3.14159265358979323846f / 180.0f;
    float la0 = (float)s_qth_lat * 0.01f * g2r;
    float lo0 = (float)s_qth_lon * 0.01f * g2r;
    float la1 = (float)lat_c * 0.01f * g2r;
    float lo1 = (float)lon_c * 0.01f * g2r;
    float x0 = cosf(la0) * cosf(lo0), y0 = cosf(la0) * sinf(lo0), z0 = sinf(la0);
    float x1 = cosf(la1) * cosf(lo1), y1 = cosf(la1) * sinf(lo1), z1 = sinf(la1);
    float cosd = x0 * x1 + y0 * y1 + z0 * z1;
    float d, sind;
    uint8_t k, n = 0U;

    if (cosd >  1.0f) { cosd =  1.0f; }
    if (cosd < -1.0f) { cosd = -1.0f; }
    /*
     * CON atan2f Y NO CON acosf - 26/10/2026, haciendo hueco en la flash
     * interna. acosf era la unica llamada de todo el firmware y el
     * enlazador metia __ieee754_acosf entero por ella: 580 bytes. atan2f
     * y sqrtf ya estaban -y sqrtf en un Cortex-M4 con FPU es UNA
     * instruccion-, asi que esto sale gratis.
     *
     * Y de paso se ahorra el sinf: el arco va de 0 a pi, donde el seno no
     * es negativo, asi que sin(d) es exactamente la raiz de 1-cos^2 que
     * ya hay que calcular para el atan2. Cerca de los extremos -dos
     * puntos casi iguales, o antipodas- esta forma es ademas mas estable
     * que acosf, que es donde acosf pierde cifras.
     */
    sind = sqrtf(1.0f - cosd * cosd);
    d = atan2f(sind, cosd);

    for (k = 0U; k < (uint8_t)MAPA_ETI_PTS; k++) {
        float f = (float)k / (float)(MAPA_ETI_PTS - 1U);
        float a, b, x, y, z, la, lo;
        int16_t px, py;

        if (sind < 1e-6f) {
            /* La misma casilla, o la antipoda exacta: no hay arco unico y
             * tampoco hay nada que enseñar. Se deja en el QTH. */
            a = 1.0f - f; b = f;
        } else {
            a = sinf((1.0f - f) * d) / sind;
            b = sinf(f * d) / sind;
        }
        x = a * x0 + b * x1;
        y = a * y0 + b * y1;
        z = a * z0 + b * z1;
        la = atan2f(z, sqrtf(x * x + y * y)) / g2r;
        lo = atan2f(y, x) / g2r;

        if (!mapa_grados_a_px(&s_caja, lo, la, &px, &py)) {
            /*
             * Fuera del recorte de latitud de la tabla (+-71,5 grados): el
             * arco se PARTE ahi y se reanuda cuando vuelve a entrar. No se
             * pega al borde -una raya horizontal pegada al marco no dice
             * por donde va el salto, dice que el dibujo se ha roto- y no
             * se corta entero, porque un salto que pasa por encima del
             * circulo polar sigue existiendo al otro lado.
             *
             * El hueco se marca con MAPA_ETI_FUERA y lo salta el dibujo.
             */
            px = MAPA_ETI_FUERA;
            py = MAPA_ETI_FUERA;
        }
        s_arco[slot][n][0] = px;
        s_arco[slot][n][1] = py;
        n++;
    }
    s_arco_pts[slot] = n;
}

/* ------------------------------------------------------------------ */
static uint8_t choca(int16_t ax, int16_t ay, int16_t aw,
                     int16_t bx, int16_t by, int16_t bw)
{
    if (ax + aw <= bx || bx + bw <= ax) { return 0U; }
    if (ay + ETI_ALTO <= by || by + ETI_ALTO <= ay) { return 0U; }
    return 1U;
}


/*
 * De unas coordenadas en centesimas de grado al rumbo desde el QTH
 * propio: kilometros por el circulo maximo y azimut en grados.
 *
 * Una sola copia de la formula en todo el arbol; ver mapa_eti_rumbo().
 */
static uint8_t rumbo_desde_qth(int32_t lon_c, int32_t lat_c,
                               uint16_t *km_out, int16_t *az_out)
{
    const float g2r = 3.14159265358979323846f / 180.0f;
    float la0, lo0, la1, lo1, dla, dlo, a, km, az;

    if (!s_hay_qth) { return 0U; }
    la0 = (float)s_qth_lat * 0.01f * g2r;
    lo0 = (float)s_qth_lon * 0.01f * g2r;
    la1 = (float)lat_c * 0.01f * g2r;
    lo1 = (float)lon_c * 0.01f * g2r;
    dla = la1 - la0; dlo = lo1 - lo0;
    a = sinf(dla * 0.5f) * sinf(dla * 0.5f)
      + cosf(la0) * cosf(la1) * sinf(dlo * 0.5f) * sinf(dlo * 0.5f);

    /* El recorte de `a` es el mismo que ya hubo que poner en
     * ft8_decoder.c: en float sale por los dos bordes justo en el QTH
     * propio y en su antipoda, y sqrtf(1-a) daba NaN. */
    if (a < 0.0f) { a = 0.0f; }
    if (a > 1.0f) { a = 1.0f; }
    km = 6371.0f * 2.0f * atan2f(sqrtf(a), sqrtf(1.0f - a));
    if (km_out != 0) {
        *km_out = (uint16_t)((km > 65535.0f) ? 65535.0f : (km + 0.5f));
    }

    az = atan2f(sinf(dlo) * cosf(la1),
                cosf(la0) * sinf(la1) - sinf(la0) * cosf(la1) * cosf(dlo))
         / g2r;
    if (az < 0.0f) { az += 360.0f; }
    if (az_out != 0) {
        int16_t v = (int16_t)(az + 0.5f);
        *az_out = (v >= 360) ? 0 : v;
    }
    return 1U;
}

/*
 * LOS DATOS DE LA FICHA SALEN DE LA ENTRADA ELEGIDA, Y SE COPIAN EN DOS
 * SITIOS: al tocar y al cerrar la lista.
 *
 * *** La primera version solo los rellenaba al METER una estacion que ya
 * estuviera elegida, y sim/mapa_eti.c se puso rojo en la primera pasada:
 * la ficha salia "DX JA5AFW · +0 dB · hace 600 min", sin localizador, sin
 * kilometros y sin azimut. ***
 *
 * Y en la radio NO se habria visto, porque alli el toque llama a
 * ft8_mapa_draw(), que vuelve a rellenar la lista entera y entonces si
 * entraban los datos. O sea que funcionaba por el orden en que el que
 * llama hace las cosas, que es la clase de acuerdo que nadie escribe y
 * que se rompe el dia que alguien repinta de otra manera.
 *
 * Ahora los datos viven en la entrada -el modulo ya los tenia que
 * guardar- y esto solo los copia. El que llama puede tocar y pintar en el
 * orden que quiera.
 */
static void sel_copia(const eti_t *e)
{
    int32_t lon_c = e->lon_c, lat_c = e->lat_c;

    copia(s_sel, e->call, (uint8_t)MAPA_ETI_CALL);
    copia(s_sel_loc, e->loc, (uint8_t)MAPA_ETI_LOC);
    s_sel_snr = e->snr;
    s_sel_min = e->minuto;
    s_sel_veces = e->veces;
    s_sel_hz    = e->hz;
    s_sel_dt    = e->dt_x10;
    s_sel_avion = e->avion;
    copia(s_sel_extra, e->extra, (uint8_t)sizeof s_sel_extra);
    s_sel_km = 0U;
    s_sel_az = -1;

    (void)rumbo_desde_qth(lon_c, lat_c, &s_sel_km, &s_sel_az);
}

/*
 * LA MISMA CUENTA, PARA QUIEN NO SEA LA ESTACION ELEGIDA - 10/12/2026.
 *
 * Nacio porque la pantalla de balizas NCDXF tiene que decir el azimut y
 * la distancia de la que esta emitiendo, y esa no pasa por la ficha del
 * mapa: no es una estacion decodificada, es una de dieciocho que estan
 * escritas en una tabla.
 *
 * Se saca a funcion en vez de copiarla alli por lo de siempre en este
 * arbol: dos copias de una cuenta acaban dando dos numeros distintos.
 */
uint8_t mapa_eti_rumbo(const char *loc, uint16_t *km, int16_t *az)
{
    int32_t lon_c, lat_c;

    if (loc == 0 || !s_hay_qth) { return 0U; }
    if (!mapa_loc_a_cent(loc, &lon_c, &lat_c)) { return 0U; }
    return rumbo_desde_qth(lon_c, lat_c, km, az);
}

uint8_t mapa_eti_pon(const mapa_eti_dx_t *dx)
{
    int16_t px, py, ew, ex, ey;
    int32_t lon_c, lat_c;
    uint8_t i, elegida;

    if (!s_hay_caja || dx == 0 || dx->call[0] == '\0') { return 0U; }

    elegida = (uint8_t)(s_sel[0] != '\0' && mismo(dx->call, s_sel));

    /*
     * LA MISMA ESTACION NO SE PONE DOS VECES: se cuenta. En FT8 el que
     * llama repite su CQ cada minuto, asi que el mismo indicativo puede
     * estar seis veces en la lista de dieciseis. Y la primera vez que se
     * ofrece es la MAS NUEVA, que es la que manda para el dB y la hora.
     */
    for (i = 0U; i < s_n; i++) {
        if (mismo(s_eti[i].call, dx->call)) {
            if (s_eti[i].veces < 99U) { s_eti[i].veces++; }
            return 0U;
        }
    }

    /*
     * DE DONDE SALE LA POSICION - 13/10/2026.
     *
     * De las coordenadas si vienen -los aviones de HFDL las mandan- y del
     * localizador si no, que es lo de siempre. mapa_e4_a_px() quiere
     * diezmilesimas de grado y aqui se manejan centesimas, de ahi el x100;
     * el mayor es 18.000 x 100 = 1.800.000, que cabe de sobra en int32.
     */
    if (dx->hay_pos) {
        lon_c = dx->lon_c;
        lat_c = dx->lat_c;
    } else if (!mapa_loc_a_cent(dx->loc, &lon_c, &lat_c)) {
        return 0U;
    }
    if (!mapa_e4_a_px(&s_caja, lon_c * 100L, lat_c * 100L, &px, &py)) {
        return 0U;
    }

    /* Lo que no se ve no se etiqueta. El recorte es el de la caja, no el
     * de la pantalla: el mapa vive dentro de su hueco. */
    if (px < s_caja.x || px >= (int16_t)(s_caja.x + s_caja.w)) { return 0U; }
    if (py < s_caja.y || py >= (int16_t)(s_caja.y + s_caja.h)) { return 0U; }

    ew = (int16_t)(gfx2_text_w(dx->call, &font_ui_14) + 2 * ETI_PAD);

    /*
     * SEIS SITIOS ANTES DE RENDIRSE - 13/10/2026.
     *
     * En la lista estaban M7BSI (IO92), EA4AXM (IN80) y G8KHF (IO92). Dos
     * de los tres comparten LOCALIZADOR, o sea el mismo pixel. Aqui se
     * probaba UN sitio -a la derecha del punto, centrado- y, si chocaba,
     * el que llegaba tarde se callaba ENTERO: sin chapa, sin punto y sin
     * rayo. Desaparecia de la pantalla una estacion que la radio habia
     * decodificado.
     *
     * Y no es un caso raro: un cuadrado Maidenhead son dos grados de
     * longitud por uno de latitud, mas de cien kilometros de lado. Dos
     * estaciones inglesas en IO92 un domingo por la manana es lo normal.
     *
     * Ahora se prueban seis colocaciones en orden -derecha e izquierda, a
     * la altura del punto y un renglon arriba y otro abajo- y solo se
     * rinde si las seis chocan. Con eso, dos en el mismo cuadrado salen
     * las dos y cuatro salen al menos tres.
     *
     * EL ORDEN IMPORTA: la derecha a la altura del punto es la de
     * siempre, asi que una etiqueta sola no se mueve ni un pixel de donde
     * estaba. Lo que cambia es lo que pasa cuando no cabe.
     */
    {
        static const struct { int8_t lado; int8_t fila; } k_sitios[] = {
            { +1,  0 }, { -1,  0 },
            { +1, -1 }, { -1, -1 },
            { +1, +1 }, { -1, +1 }
        };
        uint8_t k, vale = 0U;

        if (!elegida && s_n >= s_tope) { return 0U; }
        if (s_n >= (uint8_t)MAPA_ETI_MAX) { return 0U; }

        for (k = 0U; k < sizeof k_sitios / sizeof k_sitios[0]; k++) {
            int16_t cx = (k_sitios[k].lado > 0)
                       ? (int16_t)(px + ETI_SEP)
                       : (int16_t)(px - ETI_SEP - ew);
            int16_t cy = (int16_t)(py - ETI_ALTO / 2
                                   + k_sitios[k].fila * (ETI_ALTO + 2));

            /* Fuera de la caja del mapa no vale: el recorte es el del
             * hueco, no el de la pantalla. */
            if (cx < s_caja.x) { continue; }
            if (cx + ew > (int16_t)(s_caja.x + s_caja.w)) { continue; }
            if (cy < s_caja.y) { continue; }
            if (cy + ETI_ALTO > (int16_t)(s_caja.y + s_caja.h)) { continue; }

            /*
             * EL ELEGIDO ENTRA SIEMPRE, y por eso solo el no mira si
             * choca: tocar un indicativo y que desaparezca porque uno
             * nuevo le ha pisado el sitio es la clase de cosa que se vive
             * como que la radio no ha entendido el toque.
             */
            if (!elegida) {
                uint8_t choque = 0U;
                for (i = 0U; i < s_n; i++) {
                    if (choca(cx, cy, ew, s_eti[i].ex, s_eti[i].ey,
                              s_eti[i].ew)) { choque = 1U; break; }
                }
                if (choque) { continue; }
            }
            ex = cx; ey = cy; vale = 1U;
            break;
        }
        if (!vale) { return 0U; }
    }

    copia(s_eti[s_n].call, dx->call, (uint8_t)MAPA_ETI_CALL);
    copia(s_eti[s_n].loc, dx->loc, (uint8_t)MAPA_ETI_LOC);
    s_eti[s_n].lon_c = lon_c;
    s_eti[s_n].lat_c = lat_c;
    s_eti[s_n].avion = dx->avion;
    copia(s_eti[s_n].extra, dx->extra ? dx->extra : "",
          (uint8_t)MAPA_ETI_EXTRA);
    s_eti[s_n].snr = dx->snr;
    s_eti[s_n].minuto = dx->minuto;
    s_eti[s_n].hz = dx->hz;
    s_eti[s_n].dt_x10 = dx->dt_x10;
    s_eti[s_n].px = px;
    s_eti[s_n].py = py;
    s_eti[s_n].ex = ex;
    s_eti[s_n].ey = ey;
    s_eti[s_n].ew = ew;
    s_eti[s_n].veces = 1U;
    s_eti[s_n].elegida = elegida;
    s_n++;

    if (elegida) { s_sel_visto = 1U; }

    /* El rayo. El elegido se lleva un hueco siempre; los demas, los que
     * queden. */
    if (s_hay_qth && s_arcos < (uint8_t)MAPA_ETI_RAYOS) {
        arco_calcula(s_arcos, lon_c, lat_c);
        s_arcos++;
    }
    return 1U;
}

void mapa_eti_cierra(void)
{
    /*
     * SI EL ELEGIDO YA NO SE OYE, SE SUELTA.
     *
     * La alternativa -dejar la ficha puesta con los datos de hace media
     * hora- es una pantalla que afirma algo que ya no es verdad, y encima
     * sin su etiqueta en el mapa, asi que no se puede ni ver de quien
     * habla. Que la ficha desaparezca dice exactamente lo que pasa: esa
     * estacion ya no esta en la lista.
     */
    uint8_t i;

    if (s_sel[0] == '\0') { return; }
    if (!s_sel_visto) { mapa_eti_suelta(); return; }

    /* Sigue ahi: la ficha se pone al dia -otro dB, otra hora, otro
     * recuento- en vez de quedarse con lo de la primera vez. */
    for (i = 0U; i < s_n; i++) {
        if (mismo(s_eti[i].call, s_sel)) { sel_copia(&s_eti[i]); return; }
    }
}

/* ------------------------------------------------------------------ */
/* ------------------------------------------------------------------ */
/*
 * UNA CIRCUNFERENCIA DE UN PIXEL, por el metodo del punto medio.
 *
 * gfx2 no tiene primitiva de circulo, y no vale gfx2_rrect() con el radio
 * a la mitad del lado: rr_tabla() solo llega a RR_TAB_MAX (16), o sea 32
 * px de diametro, y por encima devuelve un puntero nulo que el bucle de
 * gfx2_rrect() no mira.
 *
 * Son ocho octantes de una vez y solo enteros: ni una raiz ni un seno.
 * Cada punto es un gfx2_fill() de 1x1, que ya se recorta solo a la banda.
 */
static void anillo(gfx2_surf_t *s, int16_t cx, int16_t cy, int16_t r,
                   gfx2_rgba_t c)
{
    int16_t px = 0, py = r;
    int16_t d = (int16_t)(1 - r);

    if (r < 1) { return; }
    while (px <= py) {
        gfx2_fill(s, (int16_t)(cx + px), (int16_t)(cy + py), 1, 1, c);
        gfx2_fill(s, (int16_t)(cx - px), (int16_t)(cy + py), 1, 1, c);
        gfx2_fill(s, (int16_t)(cx + px), (int16_t)(cy - py), 1, 1, c);
        gfx2_fill(s, (int16_t)(cx - px), (int16_t)(cy - py), 1, 1, c);
        gfx2_fill(s, (int16_t)(cx + py), (int16_t)(cy + px), 1, 1, c);
        gfx2_fill(s, (int16_t)(cx - py), (int16_t)(cy + px), 1, 1, c);
        gfx2_fill(s, (int16_t)(cx + py), (int16_t)(cy - px), 1, 1, c);
        gfx2_fill(s, (int16_t)(cx - py), (int16_t)(cy - px), 1, 1, c);
        if (d < 0) {
            d = (int16_t)(d + 2 * px + 3);
        } else {
            d = (int16_t)(d + 2 * (px - py) + 5);
            py--;
        }
        px++;
    }
}

void mapa_eti_dibuja(gfx2_surf_t *s)
{
    mapa_tinte_t t;
    uint32_t tinta;
    uint8_t i, k;

    if (!s_hay_caja || s == 0) { return; }
    mapa_tinte(&t);
    tinta = tinta_legible(&t);

    /*
     * PRIMERO LOS RAYOS Y DESPUES LAS ETIQUETAS: el texto va encima de las
     * rayas y no al reves. Una raya cruzando un indicativo lo hace
     * ilegible, y el indicativo es el dato.
     */
    for (i = 0U; i < s_arcos; i++) {
        for (k = 1U; k < s_arco_pts[i]; k++) {
            int16_t x0 = s_arco[i][k - 1U][0], y0 = s_arco[i][k - 1U][1];
            int16_t x1 = s_arco[i][k][0],      y1 = s_arco[i][k][1];
            int16_t dx;

            /* Un extremo fuera del mapa: ese tramo no existe. */
            if (x0 == MAPA_ETI_FUERA || x1 == MAPA_ETI_FUERA) { continue; }
            dx = (int16_t)(x1 - x0);

            /*
             * EL SALTO DEL ANTIMERIDIANO. Este mapa no da la vuelta por el
             * borde (ver mapa_arrastra), asi que un arco que cruza los 180
             * grados sale proyectado con dos puntos en extremos opuestos de
             * la pantalla. Unirlos pintaria una raya horizontal de lado a
             * lado que no es ningun camino.
             *
             * Se reconoce sin ambiguedad: un tramo de verdad es como mucho
             * un dieciseisavo de una ortodromica, o sea unos 1.250 km, que
             * ni a escala 8 llegan a un cuarto de la pantalla. Medio mundo
             * de ancho solo puede ser el salto.
             */
            if (dx > (int16_t)(s_caja.w / 2) || dx < (int16_t)(-s_caja.w / 2)) {
                continue;
            }
            gfx2_line(s, x0, y0, x1, y1, gfx2_rgba(t.linea, 170U));
        }
    }

    /*
     * EL ANILLO DEL ELEGIDO - 06/12/2026, por el usuario.
     *
     * Hasta hoy, al elegir una estacion lo unico que cambiaba en el MAPA
     * era el color de su rotulo. Con quince rotulos encima de Europa eso
     * se pierde: la ficha de abajo dice un indicativo y hay que buscarlo
     * con la vista entre los demas.
     *
     * El anillo va alrededor del PUNTO, no del rotulo. El punto es donde
     * esta la estacion; el rotulo es una chapa que ha quedado a un lado o
     * a otro segun lo que cupiera, y rodear la chapa seria rodear el
     * texto en vez del sitio.
     *
     * Y va ANTES del bucle de los rotulos, para que ninguna chapa le
     * quede debajo: un anillo medio tapado parece un arco perdido.
     *
     * Dos circunferencias de un pixel y no un disco: el disco taparia la
     * marca de la estacion, que es lo que el anillo esta senalando.
     */
    for (i = 0U; i < s_n; i++) {
        const eti_t *e = &s_eti[i];

        if (!e->elegida) { continue; }
        if (e->px == MAPA_ETI_FUERA) { continue; }
        anillo(s, e->px, e->py, ETI_ANILLO_R, gfx2_rgb(t.casa));
        anillo(s, e->px, e->py, (int16_t)(ETI_ANILLO_R - 1), gfx2_rgb(t.casa));
    }

    for (i = 0U; i < s_n; i++) {
        const eti_t *e = &s_eti[i];

        gfx2_rrect(s, e->ex, e->ey, e->ew, ETI_ALTO, 4,
                   gfx2_rgba(t.boton, e->elegida ? 240U : 200U));
        if (e->elegida) {
            gfx2_rrect_outline(s, e->ex, e->ey, e->ew, ETI_ALTO, 4, 1,
                               gfx2_rgb(t.casa));
        }
        gfx2_text_in(s, (int16_t)(e->ex + ETI_PAD), (int16_t)(e->ey + 1),
                     (int16_t)(e->ew - 2 * ETI_PAD), e->call, &font_ui_14,
                     gfx2_rgb(e->elegida ? t.casa : tinta), GFX2_ALIGN_L);
    }
}

/* ------------------------------------------------------------------ */
/*
 * EL TEXTO DE LA FICHA, APARTE DEL DIBUJO - y no es manía de separar.
 *
 * Lo que hay que comprobar de esta ficha son los NUMEROS: que los
 * kilometros son los que son, que el azimut apunta a donde apunta, que el
 * "x4" cuenta de verdad y que "hace 3 min" cruza la medianoche sin
 * inventarse un numero negativo. Nada de eso se puede mirar en una
 * pantalla pintada sin ponerse a leer pixeles, y un banco que lee pixeles
 * para comprobar una resta mide el dibujo, no la cuenta.
 *
 * Asi que el texto se arma aqui, se devuelve, y el dibujo lo pinta. El
 * banco llama a esta y compara cadenas. Ver sim/mapa_eti.c.
 */
uint8_t mapa_eti_texto(char *buf, uint8_t tope, uint16_t ahora)
{
    uint8_t i = 0U;

    if (buf == 0 || tope < 8U) { return 0U; }
    buf[0] = '\0';
    if (s_sel[0] == '\0') { return 0U; }

    /*
     * "DX" SOLO PARA LAS ESTACIONES - 13/10/2026. Un avion no es un DX:
     * es un avion. Y por eso tampoco se le busca el pais mas abajo.
     */
    if (!s_sel_avion) { i = pon_txt(buf, i, tope, "DX "); }
    i = pon_txt(buf, i, tope, s_sel);
    if (s_sel_loc[0] != '\0') {
        i = pon_txt(buf, i, tope, " ");
        i = pon_txt(buf, i, tope, s_sel_loc);
    }
    /*
     * EL PAIS, ANTES DE LOS KILOMETROS - 13/10/2026.
     *
     * No se guarda: se busca aqui por el indicativo que ya esta en la
     * ficha. dxcc_pais() mira una tabla en flash y devuelve un puntero a
     * flash, asi que guardarlo en la seleccion costaria cuatro bytes de
     * SRAM para no ahorrar nada.
     *
     * Y si el prefijo no esta en la tabla NO SE PONE NADA: dxcc.h lo dice
     * con todas las letras -un hueco es una respuesta honrada, un pais
     * equivocado no-, y aqui ademas el hueco no se nota porque los puntos
     * medios los pone pon_punto() solo cuando hay algo que separar.
     */
    {
        /*
         * Y NO SE LE BUSCA EL PAIS A UN AVION, que es lo que el flag de
         * arriba evita de verdad. dxcc_pais() mira el PREFIJO, y un
         * distintivo de vuelo no es un indicativo: "UAL123" -United
         * Airlines- empieza por "UA", que en la tabla es Ucrania, y
         * "AFR447" por "AF". Un pais equivocado con cara de dato es peor
         * que ningun pais; eso ya lo dice dxcc.h para los huecos.
         */
        const char *pais = s_sel_avion ? (const char *)0 : dxcc_pais(s_sel);

        if (pais != 0) {
            i = pon_punto(buf, i, tope);
            i = pon_txt(buf, i, tope, pais);
        }
    }
    /*
     * Y LO QUE SE SEPA ADEMAS, detras del nombre y delante de la
     * distancia: en un avion, su direccion OACI y su modelo. Va aqui y no
     * al final porque es QUIEN ES, igual que el pais de una estacion dos
     * bloques mas arriba; los kilometros y el rumbo son donde esta.
     */
    if (s_sel_extra[0] != '\0') {
        i = pon_punto(buf, i, tope);
        i = pon_txt(buf, i, tope, s_sel_extra);
    }
    if (s_sel_km > 0U) {
        i = pon_punto(buf, i, tope);
        i = pon_u32(buf, i, tope, (uint32_t)s_sel_km);
        i = pon_txt(buf, i, tope, " km");
    }
    if (s_sel_az >= 0) {
        i = pon_punto(buf, i, tope);
        i = pon_txt(buf, i, tope, "AZ ");
        i = pon_u32(buf, i, tope, (uint32_t)s_sel_az);
    }
    /*
     * EL dB Y EL "HACE N MIN", SOLO PARA LAS ESTACIONES - 13/10/2026.
     *
     * De un avion de HFDL no se sabe ninguna de las dos cosas: la tabla
     * guarda cuantas veces se le ha oido, no con cuanta senal ni cuando.
     * Escribir "+0 dB · hace 0 min" seria inventarse dos datos y ademas
     * los dos salen creibles, que es lo peor. La ficha de un avion dice
     * lo que de verdad se sabe: quien es, a cuanto esta y en que rumbo.
     */
    if (!s_sel_avion) {
    i = pon_punto(buf, i, tope);
    if (s_sel_snr < 0) {
        i = pon_car(buf, i, tope, '-');
        i = pon_u32(buf, i, tope, (uint32_t)(-s_sel_snr));
    } else {
        i = pon_car(buf, i, tope, '+');
        i = pon_u32(buf, i, tope, (uint32_t)s_sel_snr);
    }
    i = pon_txt(buf, i, tope, " dB");
    }
    if (s_sel_veces > 1U) {
        i = pon_punto(buf, i, tope);
        i = pon_car(buf, i, tope, 'x');
        i = pon_u32(buf, i, tope, (uint32_t)s_sel_veces);
    }
    if (!s_sel_avion) {
        /*
         * HACE CUANTO, y la vuelta del dia se cuenta a mano: los minutos
         * UTC dan la vuelta en 1.440 y a las 00:03 un mensaje de las 23:58
         * no es "de hace menos cinco minutos", es de hace cinco.
         */
        int32_t d = (int32_t)ahora - (int32_t)s_sel_min;

        if (d < 0L) { d += 1440L; }
        if (d > 600L) { d = 600L; }   /* mas de diez horas no es "hace" */
        i = pon_punto(buf, i, tope);
        i = pon_txt(buf, i, tope, tr("hace ", ""));
        i = pon_u32(buf, i, tope, (uint32_t)d);
        i = pon_txt(buf, i, tope, tr(" min", " min ago"));
    }
    /* Y el cierre DENTRO. Con i == tope, buf[i] ya era el byte de
     * detras: el ultimo sitio donde se podia perder lo ganado arriba. */
    if (i > (uint8_t)(tope - 1U)) { i = (uint8_t)(tope - 1U); }
    buf[i] = '\0';
    return i;
}

/* ------------------------------------------------------------------ */
/*
 * EL CORTE DE LA FICHA EN TRES RENGLONES.
 *
 * Trabaja SOBRE la cadena que armo mapa_eti_texto(), metiendo ceros en
 * los separadores. Se hace asi y no armando tres cadenas aparte para que
 * siga habiendo UN solo sitio que decide que dice la ficha: si manana se
 * le anade un dato, aparece aqui solo.
 *
 * El primer separador parte "quien es" -que va en grande- de lo demas. El
 * segundo corte se busca en lo demas: el ULTIMO separador con el que la
 * primera mitad todavia quepa a lo ancho. Si no cabe ni hasta el primero,
 * no se corta y el tercer renglon se queda vacio; eso lo recortara
 * gfx2_text_in(), que es lo que pasaba antes con la cadena entera.
 */
#define FICHA_SEP_N 4   /* " \xC2\xB7 ": espacio, los dos bytes del punto, espacio */

static char *busca_sep(char *b)
{
    char *p;

    for (p = b; *p != '\0'; p++) {
        if (p[0] == ' ' && (unsigned char)p[1] == 0xC2U
            && (unsigned char)p[2] == 0xB7U && p[3] == ' ') {
            return p;
        }
    }
    return (char *)0;
}

static void parte_en_tres(char *b, int16_t tw, const char **l2, const char **l3)
{
    char *p = busca_sep(b);
    char *resto;
    char *corte = (char *)0;

    *l2 = "";
    *l3 = "";
    if (p == 0) { return; }
    *p = '\0';
    resto = p + FICHA_SEP_N;
    *l2 = resto;

    /*
     * Y SI CABE ENTERO, NO SE PARTE. Partir por partir deja la ficha con
     * dos renglones cortos y un hueco en medio cuando con uno bastaba: el
     * tercer renglon existe para lo que no cabe, no para rellenar.
     */
    if (gfx2_text_w(resto, &font_ui_14) <= tw) { return; }

    for (p = busca_sep(resto); p != 0; p = busca_sep(p + FICHA_SEP_N)) {
        char guarda = *p;

        *p = '\0';
        if (gfx2_text_w(resto, &font_ui_14) <= tw) { corte = p; }
        *p = guarda;
        if (corte != p) { break; }   /* este ya no cabe: los de detras menos */
    }
    if (corte != 0) {
        *corte = '\0';
        *l3 = corte + FICHA_SEP_N;
    }
}

/* ------------------------------------------------------------------ */
/* Lo que hace falta para la ficha con rotulos. Ver FICHA_COL0.        */

/* Dos cifras con cero delante: "07", "23". Para la hora. */
static uint8_t pon_u2(char *b, uint8_t i, uint8_t tope, uint32_t v)
{
    if (v > 99UL) { v = 99UL; }
    i = pon_car(b, i, tope, (char)('0' + (v / 10UL)));
    return pon_car(b, i, tope, (char)('0' + (v % 10UL)));
}

/*
 * Un numero en DECIMAS, escrito con su coma y su signo: -6 -> "-0,6".
 * Es para el DT de FT8; ver mapa_eti_dx_t::dt_x10.
 */
static uint8_t pon_dec1(char *b, uint8_t i, uint8_t tope, int16_t v)
{
    uint32_t a;

    if (v < 0) { i = pon_car(b, i, tope, '-'); a = (uint32_t)(-(int32_t)v); }
    else       { i = pon_car(b, i, tope, '+'); a = (uint32_t)v; }
    i = pon_u32(b, i, tope, a / 10UL);
    i = pon_car(b, i, tope, ',');
    return pon_car(b, i, tope, (char)('0' + (a % 10UL)));
}

/*
 * Grados con UN decimal y su letra: 6150 -> "61,5N", -2500 -> "25,0O".
 *
 * Entran en centesimas de grado, que es lo que maneja mapa.c, y salen con
 * una decima porque es toda la precision que tiene un localizador: un
 * cuadrado de cuatro letras mide un grado de alto y dos de ancho, asi que
 * la segunda decima seria inventada.
 */
static uint8_t pon_grados(char *b, uint8_t i, uint8_t tope, int32_t cent,
                          char mas, char menos)
{
    char letra = (cent < 0) ? menos : mas;
    uint32_t a = (uint32_t)((cent < 0) ? -cent : cent);
    uint32_t d = (a + 5UL) / 10UL;   /* a decimas, redondeando */

    i = pon_u32(b, i, tope, d / 10UL);
    i = pon_car(b, i, tope, ',');
    i = pon_car(b, i, tope, (char)('0' + (d % 10UL)));
    return pon_car(b, i, tope, letra);
}

/*
 * UNA COLUMNA DE LA FICHA: el rotulo en gris arriba y el numero debajo.
 *
 * El rotulo pesa MENOS que el numero -font_ui_14 y tinta apagada, contra
 * font_ui_14b- porque es la etiqueta, no el dato. Es el mismo criterio
 * que el renglon de titulos de las listas.
 *
 * `x` es donde EMPIEZA la columna, no donde se centra: los numeros
 * alineados a la izquierda se comparan de un vistazo entre estaciones, y
 * centrados no.
 */
static void ficha_dato(gfx2_surf_t *s, const mapa_tinte_t *t,
                       int16_t x, int16_t y, const char *rotulo,
                       const char *valor)
{
    gfx2_text_in(s, x, (int16_t)(y + FICHA_ROT_Y), (int16_t)(FICHA_COL_W - 6),
                 rotulo, &font_ui_14, gfx2_rgb(t->tinta_off), GFX2_ALIGN_L);
    gfx2_text_in(s, x, (int16_t)(y + FICHA_VAL_Y), (int16_t)(FICHA_COL_W - 6),
                 valor, &font_ui_14b, gfx2_rgb(tinta_legible(t)), GFX2_ALIGN_L);
}

/*
 * EL HUECO DE LETRA QUE TIENE LA FICHA, calculado por la MISMA cuenta que
 * usa el dibujo y no por una copia. Existe para el banco: desde que la
 * ficha lleva el pais (13/10/2026) el texto puede crecer 14 letras de
 * golpe, y lo que pasa cuando no cabe es que gfx2_text_in() lo recorta por
 * la derecha - o sea que se pierde el "hace N min" y nadie se entera.
 *
 * Devuelve 0 si no hay caja o si la ficha no se dibujaria.
 */
static int16_t ficha_hueco(void)
{
    int16_t x, w;

    if (!s_hay_caja) { return 0; }
    /*
     * EL ANCHO ENTERO - 05/12/2026. Antes empezaba detras de los dos
     * mandos del zoom, que vivian en esta misma esquina; desde que se han
     * mudado arriba a la derecha (ver mz_y() en mapa.c) aqui no hay nada
     * mas y la ficha coge la franja entera.
     */
    x = (int16_t)(s_caja.x + ETI_MARGEN);
    w = (int16_t)(s_caja.x + s_caja.w - ETI_MARGEN - x);
    if (w < 80) { return 0; }
    return (int16_t)(w - FICHA_TXT_X - 10);
}

int16_t mapa_eti_ficha_hueco_dbg(void)
{
    return ficha_hueco();
}

void mapa_eti_ficha_parte_dbg(char *buf, int16_t tw,
                              const char **l2, const char **l3)
{
    parte_en_tres(buf, tw, l2, l3);
}

void mapa_eti_caja_dbg(uint8_t i, int16_t *x, int16_t *y, int16_t *w)
{
    if (i >= s_n) {
        if (x) { *x = 0; } if (y) { *y = 0; } if (w) { *w = 0; }
        return;
    }
    if (x) { *x = s_eti[i].ex; }
    if (y) { *y = s_eti[i].ey; }
    if (w) { *w = s_eti[i].ew; }
}

const char *mapa_eti_call_dbg(uint8_t i)
{
    return (i < s_n) ? s_eti[i].call : "";
}

void mapa_eti_ficha(gfx2_surf_t *s, uint16_t ahora)
{
    char buf[80];
    mapa_tinte_t t;
    int16_t x, y, w;

    if (!s_hay_caja || s == 0) { return; }

    /*
     * LA GUARDA DE BANDA, QUE FALTABA - 13/10/2026.
     *
     * Esta es la unica cosa del fichero que no la tenia, y es de las caras:
     * mapa_eti_texto() arma la cadena entera -y desde hoy busca el pais,
     * que recorre los 329 prefijos de dxcc.c sin salida anticipada-. Sin
     * esta linea eso se hacia DIECIOCHO veces por fotograma, una por banda
     * de 16 filas, cuando la ficha mide 40 px y toca TRES. Las otras quince
     * armaban el texto, buscaban el pais entre 329 y dibujaban fuera de la
     * banda, o sea en nada.
     *
     * Son ~5.900 comparaciones de prefijo por fotograma para un pais que
     * solo cambia cuando cambias de estacion elegida.
     */
    {
        int16_t fy = (int16_t)(s_caja.y + s_caja.h - ETI_MARGEN - ETI_FICHA_H);

        if (!gfx2_band_hits(s, fy, ETI_FICHA_H)) { return; }
    }

    if (mapa_eti_texto(buf, (uint8_t)sizeof buf, ahora) == 0U) { return; }
    mapa_tinte(&t);

    /* El ancho entero: los mandos del zoom ya no estan aqui. */
    x = (int16_t)(s_caja.x + ETI_MARGEN);
    y = (int16_t)(s_caja.y + s_caja.h - ETI_MARGEN - ETI_FICHA_H);
    w = (int16_t)(s_caja.x + s_caja.w - ETI_MARGEN - x);
    if (w < 80) { return; }

    gfx2_rrect(s, x, y, w, ETI_FICHA_H, 8, gfx2_rgba(t.boton, 225U));
    gfx2_rrect_outline(s, x, y, w, ETI_FICHA_H, 8, 1, gfx2_rgb(t.borde));

    /*
     * LA BANDERA GRANDE. Un avion no tiene pais -ver mapa_eti_texto()- y
     * por eso ni se le busca: "UAL123" empieza por "UA", que en la tabla
     * es Ucrania, y una bandera equivocada con cara de dato es peor que
     * ninguna bandera.
     */
    if (!s_sel_avion && bandera_hay()) {
        uint8_t pais = dxcc_indice(s_sel);

        if (pais != DXCC_SIN_PAIS) {
            (void)bandera_pinta(s, (int16_t)(x + FICHA_BAN_X),
                                (int16_t)(y + (ETI_FICHA_H - BANDERA_ALTO_G) / 2),
                                pais, BANDERA_GRANDE);
        }
    }

    /* --- quien es, a la izquierda --- */
    {
        char b1[48], b2[64];
        uint8_t i;
        int16_t tx = (int16_t)(x + FICHA_TXT_X);
        int16_t tw = (int16_t)(FICHA_COL0 - 10 - FICHA_TXT_X);

        i = 0U;
        if (!s_sel_avion) { i = pon_txt(b1, i, (uint8_t)sizeof b1, "DX "); }
        i = pon_txt(b1, i, (uint8_t)sizeof b1, s_sel);
        if (s_sel_loc[0] != '\0') {
            i = pon_car(b1, i, (uint8_t)sizeof b1, ' ');
            i = pon_txt(b1, i, (uint8_t)sizeof b1, s_sel_loc);
        }
        b1[i] = '\0';

        /*
         * EL RENGLON DE DEBAJO: pais y coordenadas en una estacion, OACI
         * y modelo en un avion. Las coordenadas salen del localizador que
         * ya esta en la ficha -no se guarda nada mas- y son el CENTRO de
         * su cuadrado, que es todo lo que un localizador dice.
         */
        i = 0U;
        if (s_sel_avion) {
            i = pon_txt(b2, i, (uint8_t)sizeof b2, s_sel_extra);
        } else {
            const char *pais = dxcc_pais(s_sel);

            if (pais != 0) { i = pon_txt(b2, i, (uint8_t)sizeof b2, pais); }
            if (s_sel_loc[0] != '\0') {
                int32_t lon_c = 0, lat_c = 0;

                if (mapa_loc_a_cent(s_sel_loc, &lon_c, &lat_c)) {
                    if (i > 0U) { i = pon_punto(b2, i, (uint8_t)sizeof b2); }
                    i = pon_grados(b2, i, (uint8_t)sizeof b2, lat_c, 'N', 'S');
                    i = pon_car(b2, i, (uint8_t)sizeof b2, ' ');
                    i = pon_grados(b2, i, (uint8_t)sizeof b2, lon_c, 'E', 'O');
                }
            }
        }
        if (s_sel_veces > 1U) {
            i = pon_punto(b2, i, (uint8_t)sizeof b2);
            i = pon_car(b2, i, (uint8_t)sizeof b2, 'x');
            i = pon_u32(b2, i, (uint8_t)sizeof b2, (uint32_t)s_sel_veces);
        }
        b2[i] = '\0';

        gfx2_text_in(s, tx, (int16_t)(y + 10), tw, b1, &font_ui_18b,
                     gfx2_rgb(tinta_legible(&t)), GFX2_ALIGN_L);
        gfx2_text_in(s, tx, (int16_t)(y + 40), tw, b2, &font_ui_14,
                     gfx2_rgb(tinta_legible(&t)), GFX2_ALIGN_L);
    }

    /* --- y los numeros, cada uno bajo su rotulo --- */
    {
        char v[16];
        uint8_t k = 0U;
        int16_t cx = (int16_t)(x + FICHA_COL0);

        /* Distancia */
        if (s_sel_km > 0U) {
            uint8_t n = pon_u32(v, 0U, (uint8_t)sizeof v, (uint32_t)s_sel_km);
            v[n] = '\0';
            ficha_dato(s, &t, cx, y, tr("Dist km", "Dist km"), v);
        }
        cx = (int16_t)(cx + FICHA_COL_W);
        /* Rumbo */
        if (s_sel_az >= 0) {
            uint8_t n = pon_u32(v, 0U, (uint8_t)sizeof v, (uint32_t)s_sel_az);
            v[n] = '\0';
            ficha_dato(s, &t, cx, y, tr("Rumbo", "Bearing"), v);
        }
        cx = (int16_t)(cx + FICHA_COL_W);
        /*
         * De un avion de HFDL no se sabe ni la señal ni cuando se oyo -la
         * tabla guarda cuantas veces, no con cuanta- y los otros tres son
         * de FT8 y de nadie mas. Las columnas que no se saben SE QUEDAN
         * VACIAS: un rotulo con un hueco debajo dice "no se sabe", y un
         * cero diria otra cosa.
         */
        if (!s_sel_avion) {
            uint8_t n = 0U;

            if (s_sel_snr < 0) {
                n = pon_car(v, n, (uint8_t)sizeof v, '-');
                n = pon_u32(v, n, (uint8_t)sizeof v, (uint32_t)(-s_sel_snr));
            } else {
                n = pon_car(v, n, (uint8_t)sizeof v, '+');
                n = pon_u32(v, n, (uint8_t)sizeof v, (uint32_t)s_sel_snr);
            }
            v[n] = '\0';
            ficha_dato(s, &t, cx, y, tr("SNR dB", "SNR dB"), v);
        }
        cx = (int16_t)(cx + FICHA_COL_W);
        if (s_sel_dt != (int16_t)MAPA_ETI_SIN_DATO) {
            uint8_t n = pon_dec1(v, 0U, (uint8_t)sizeof v, s_sel_dt);
            v[n] = '\0';
            ficha_dato(s, &t, cx, y, tr("DT s", "DT s"), v);
        }
        cx = (int16_t)(cx + FICHA_COL_W);
        if (s_sel_hz != (uint16_t)MAPA_ETI_SIN_DATO) {
            uint8_t n = pon_u32(v, 0U, (uint8_t)sizeof v, (uint32_t)s_sel_hz);
            v[n] = '\0';
            ficha_dato(s, &t, cx, y, tr("Audio", "Audio"), v);
        }
        cx = (int16_t)(cx + FICHA_COL_W);
        /*
         * LA HORA A LA QUE SE OYO, Y NO "HACE N MIN" - 06/12/2026, por el
         * usuario con la foto de otra version delante.
         *
         * Y es mejor dato: "hace 3 min" obliga a saber que hora es para
         * situarlo, y ademas envejece solo mientras lo miras. La hora a la
         * que entro no cambia, y es la misma que sale en la lista, asi que
         * las dos pantallas dicen lo mismo y se pueden comparar.
         */
        if (!s_sel_avion && s_sel_min < 1440U) {
            uint8_t n = 0U;

            n = pon_u2(v, n, (uint8_t)sizeof v, (uint32_t)(s_sel_min / 60U));
            n = pon_car(v, n, (uint8_t)sizeof v, ':');
            n = pon_u2(v, n, (uint8_t)sizeof v, (uint32_t)(s_sel_min % 60U));
            v[n] = '\0';
            ficha_dato(s, &t, cx, y, tr("Oída", "Heard"), v);
        }
        (void)k;
    }
}

/* ------------------------------------------------------------------ */
/*
 * EL BLANCO DEL DEDO, Y POR QUE ES TAN GRANDE - 13/10/2026.
 *
 * Era un rectangulo de 24 x 24 alrededor del punto mas la caja del texto,
 * y 24 px es menos de la mitad de lo que este proyecto se exige a si mismo
 * para un blanco de dedo: sim/config.c comprueba que ninguna celda de los
 * ajustes baje de 47 px por ese mismo motivo. Un punto de seis pixeles con
 * un margen de doce es un blanco que hay que acertar mirando.
 *
 * Ahora son 44 x 44 alrededor del punto -casi los 47- y la caja del texto
 * con seis pixeles de aire por lado.
 */
#define ETI_DEDO  22   /* medio lado del cuadrado del punto */
#define ETI_AIRE   6   /* lo que se agranda la caja del texto */

uint8_t mapa_eti_toca(int16_t x, int16_t y)
{
    uint8_t i, mejor = 0xFFU;
    int32_t mejor_d = 0;

    if (!s_hay_caja) { return 0U; }

    /*
     * GANA EL MAS CERCANO, no el primero de la lista.
     *
     * Con los blancos agrandados dos estaciones vecinas se solapan, y
     * quedarse con la primera que contenga el punto significa quedarse con
     * la que mas reciente sea -que es el orden de la lista- y no con la que
     * se ha tocado. Tocas una y se elige la de al lado: eso no se vive como
     * "he fallado", se vive como que la radio no hace caso.
     */
    for (i = 0U; i < s_n; i++) {
        const eti_t *e = &s_eti[i];
        uint8_t dentro = 0U;
        int32_t dx, dy, d;

        if (x >= (int16_t)(e->ex - ETI_AIRE)
            && x < (int16_t)(e->ex + e->ew + ETI_AIRE)
            && y >= (int16_t)(e->ey - ETI_AIRE)
            && y < (int16_t)(e->ey + ETI_ALTO + ETI_AIRE)) {
            dentro = 1U;
        }
        if (!dentro) {
            int16_t ax = (int16_t)(x - e->px), ay = (int16_t)(y - e->py);

            if (ax > -ETI_DEDO && ax < ETI_DEDO
                && ay > -ETI_DEDO && ay < ETI_DEDO) { dentro = 1U; }
        }
        if (!dentro) { continue; }

        /* La distancia se mide al PUNTO, que es donde esta la estacion, y
         * no a su etiqueta: la etiqueta es un rotulo que puede haber
         * quedado a un lado o a otro segun lo que cupiera. */
        dx = (int32_t)x - (int32_t)e->px;
        dy = (int32_t)y - (int32_t)e->py;
        d = dx * dx + dy * dy;
        if (mejor == 0xFFU || d < mejor_d) { mejor = i; mejor_d = d; }
    }

    if (mejor != 0xFFU) {
        if (mismo(s_eti[mejor].call, s_sel)) { return 0U; }   /* ya estaba */
        sel_copia(&s_eti[mejor]);
        return 1U;
    }

    if (s_sel[0] != '\0') { mapa_eti_suelta(); return 1U; }
    return 0U;
}

const char *mapa_eti_sel(void) { return s_sel; }

void mapa_eti_suelta(void)
{
    s_sel[0] = '\0';
    s_sel_loc[0] = '\0';
    s_sel_km = 0U;
    s_sel_az = -1;
    s_sel_veces = 0U;
    s_sel_snr = 0;
    s_sel_min = 0U;
    s_sel_hz = (uint16_t)MAPA_ETI_SIN_DATO;
    s_sel_dt = (int16_t)MAPA_ETI_SIN_DATO;
    s_sel_avion = 0U;
    s_sel_extra[0] = '\0';
}
