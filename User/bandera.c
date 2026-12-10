/*
 * bandera.c - las banderas de BD.BIN. Ver bandera.h para el porque.
 */
#include "bandera.h"
#include "zona_alta.h"

#define CAB      18U            /* magia, version, medidas, cuantas, suma */
#define COLORES  16U
#define BYTES    (BANDERA_ANCHO * BANDERA_ALTO / 2U)       /* 192 */
#define BYTES_G  (BANDERA_ANCHO_G * BANDERA_ALTO_G / 2U)   /* 768 */

static void (*s_lee)(uint32_t, uint8_t *, uint32_t);
static uint32_t s_base;         /* donde empieza la PRIMERA chica */
static uint32_t s_base_g;       /* y la primera grande, detras de todas */
static uint16_t s_n;            /* cuantas trae el fichero */
static uint16_t s_pal[COLORES]; /* RGB565, la unica tabla que se queda en RAM */
static uint8_t  s_hay;

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint8_t bandera_abre(void (*lee)(uint32_t addr, uint8_t *buf, uint32_t len),
                     uint32_t suma)
{
    uint8_t cab[CAB + COLORES * 2U];
    uint32_t addr = 0UL, tam = 0UL;
    uint16_t i;

    s_hay = 0U;
    s_lee = 0;
    if (lee == 0) { return 0U; }
    if (!zona_alta_abre(lee)) { return 0U; }
    if (!zona_alta_donde(ZA_TIPO_BANDERA, &addr, &tam)) { return 0U; }
    if (tam < (uint32_t)sizeof cab + (uint32_t)BYTES + (uint32_t)BYTES_G) {
        return 0U;
    }

    lee(addr, cab, (uint32_t)sizeof cab);
    if (cab[0] != 'B' || cab[1] != 'A' || cab[2] != 'N' || cab[3] != 'D') {
        return 0U;
    }
    if (cab[4] != 2U) { return 0U; }                       /* version */
    if (cab[5] != BANDERA_ANCHO || cab[6] != BANDERA_ALTO) { return 0U; }
    if (cab[7] != COLORES) { return 0U; }

    s_n = (uint16_t)((uint16_t)cab[8] | ((uint16_t)cab[9] << 8));
    if (s_n == 0U) { return 0U; }
    if (cab[10] != BANDERA_ANCHO_G || cab[11] != BANDERA_ALTO_G) { return 0U; }

    /* Que el fichero mida lo que dice que mide. Si no, los
     * desplazamientos de abajo mandarian a leer fuera de la seccion. */
    if ((uint32_t)sizeof cab
        + (uint32_t)s_n * ((uint32_t)BYTES + (uint32_t)BYTES_G) != tam) {
        return 0U;
    }

    /*
     * LA SUMA. Ver bandera_hay(): una tabla corrida pinta la bandera
     * equivocada, y eso no se nota mirando, que es lo que lo hace
     * peligroso.
     */
    if (le32(&cab[14]) != suma) { return 0U; }

    for (i = 0U; i < COLORES; i++) {
        s_pal[i] = (uint16_t)((uint16_t)cab[CAB + 2U * i]
                 | ((uint16_t)cab[CAB + 2U * i + 1U] << 8));
    }

    s_lee = lee;
    s_base = addr + (uint32_t)sizeof cab;
    s_base_g = s_base + (uint32_t)s_n * (uint32_t)BYTES;
    s_hay = 1U;
    return 1U;
}

uint8_t bandera_hay(void) { return s_hay; }

/* RGB565 -> lo que pide gfx2_fill(). Los tres bits de menos peso se
 * rellenan con los de mas peso del propio canal: asi el blanco sale 255 y
 * no 248, que en una bandera se nota porque casi todas lo llevan. */
static gfx2_rgba_t color(uint16_t v)
{
    gfx2_rgba_t c;
    uint8_t r = (uint8_t)((v >> 11) & 0x1FU);
    uint8_t g = (uint8_t)((v >> 5) & 0x3FU);
    uint8_t b = (uint8_t)(v & 0x1FU);

    c.r = (uint8_t)((r << 3) | (r >> 2));
    c.g = (uint8_t)((g << 2) | (g >> 4));
    c.b = (uint8_t)((b << 3) | (b >> 2));
    c.a = 255U;
    return c;
}

uint8_t bandera_pinta(gfx2_surf_t *s, int16_t x, int16_t y, uint8_t pais,
                      uint8_t tam)
{
    uint8_t b[BYTES_G];          /* el mayor de los dos: 768 */
    uint8_t ancho, alto, fila;
    uint16_t i, cuantos;

    if (!s_hay || s == 0 || (uint16_t)pais >= s_n) { return 0U; }
    if (tam > BANDERA_GRANDE) { return 0U; }

    if (tam == BANDERA_GRANDE) {
        ancho = BANDERA_ANCHO_G; alto = BANDERA_ALTO_G; cuantos = BYTES_G;
        s_lee(s_base_g + (uint32_t)pais * (uint32_t)BYTES_G, b,
              (uint32_t)BYTES_G);
    } else {
        ancho = BANDERA_ANCHO; alto = BANDERA_ALTO; cuantos = BYTES;
        s_lee(s_base + (uint32_t)pais * (uint32_t)BYTES, b, (uint32_t)BYTES);
    }
    (void)cuantos;

    for (fila = 0U; fila < alto; fila++) {
        const uint8_t *p = &b[(uint16_t)fila * ((uint16_t)ancho / 2U)];
        uint16_t ini = 0U;
        uint8_t act = (uint8_t)(p[0] >> 4);

        /*
         * POR TRAMOS, NO PIXEL A PIXEL. Una bandera son 384 pixeles y
         * tres o cuatro colores por fila: pintar uno a uno serian 384
         * llamadas a gfx2_fill() por bandera y unas cinco mil por
         * repintado de la lista. Juntando los iguales quedan del orden de
         * cincuenta.
         */
        for (i = 1U; i <= (uint16_t)ancho; i++) {
            uint8_t v = 0U;

            if (i < (uint16_t)ancho) {
                v = (uint8_t)((i & 1U) ? (p[i >> 1] & 0x0FU) : (p[i >> 1] >> 4));
                if (v == act) { continue; }
            }
            gfx2_fill(s, (int16_t)(x + (int16_t)ini), (int16_t)(y + fila),
                      (int16_t)(i - (uint16_t)ini), 1, color(s_pal[act]));
            ini = i;
            act = v;
        }
    }
    return 1U;
}
