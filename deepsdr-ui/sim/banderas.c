/*
 * LAS BANDERAS DE BD.BIN: QUE SE PINTEN, Y QUE NO SE PINTEN CORRIDAS.
 *
 * POR QUE EXISTE - 05/12/2026.
 *
 * Las banderas entran por el mismo sitio que la fuente del arranque: un
 * fichero que graba el USUARIO y del que el firmware saca numeros con los
 * que indexa. O sea que la pregunta interesante no es si la buena carga
 * -esa es la mitad facil- sino si las ROTAS no.
 *
 * Y aqui hay un modo de fallo propio que no tenia la fuente. El indice de
 * pais es una POSICION en la tabla de dxcc.c. Si alguien mete un pais por
 * el medio y no regenera el BD.BIN, las banderas a partir de ahi salen
 * todas una de mas: Rumania con la bandera de Serbia, al lado del nombre
 * "Rumania", escrito bien. Eso NO se ve mirando la pantalla, que es
 * exactamente lo que lo hace peligroso - la misma clase de fallo que las
 * tramas de ruido con su hora delante -.
 *
 * Por eso el fichero trae una suma de la tabla de prefijos y la prueba 4
 * comprueba que una suma que no cuadra deja la columna VACIA en vez de
 * llenarla de banderas plausibles.
 *
 * LO QUE ESTE BANCO NO PUEDE DECIR: si la bandera de Ghana esta bien
 * dibujada. Eso lo dice un ojo sobre la hoja de contacto que saca
 * tools/bandera_pack.py --hoja. Lo que si dice es que la que se pinta es
 * la del pais que se pidio, byte a byte la que metio el generador.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bandera.h"
#include "dxcc.h"
#include "zona_alta.h"
#include "gfx2.h"
#include "palette.h"

const palette_t *g_pal = &k_pal_oscura;

/*
 * Lo unico que zona_alta.c pide de la flash de verdad: cuanto mide. Aqui
 * se contesta con el chip de serie, que es el caso apretado -con el
 * soldado sobra sitio y nada de esto cambia-.
 */
uint32_t spi_flash_capacidad(void) { return 2U * 1024U * 1024U; }

static uint8_t *g_bd;
static uint32_t g_bd_n;
static int g_fallos;

static void lee(uint32_t addr, uint8_t *buf, uint32_t len)
{
    uint32_t off = addr - (uint32_t)za_base();
    uint32_t i;
    for (i = 0U; i < len; i++) {
        uint32_t k = off + i;
        buf[i] = (k < g_bd_n) ? g_bd[k] : 0xFFU;
    }
}

static void di(int bien, const char *que)
{
    printf("    %-56s %s\n", que, bien ? "bien" : "MAL ");
    if (!bien) { g_fallos++; }
}

static uint8_t *carga(const char *ruta, uint32_t *n)
{
    FILE *f = fopen(ruta, "rb");
    uint8_t *p;
    long t;
    if (!f) { printf("no encuentro %s\n", ruta); exit(2); }
    fseek(f, 0, SEEK_END); t = ftell(f); fseek(f, 0, SEEK_SET);
    p = (uint8_t *)malloc((size_t)t);
    if (fread(p, 1U, (size_t)t, f) != (size_t)t) { exit(2); }
    fclose(f);
    *n = (uint32_t)t;
    return p;
}

/* Una superficie de mentira del tamano justo para una bandera y su aire. */
#define SW 96
#define SH 48
static uint16_t *g_pix;

static void limpia(void)
{
    memset(g_pix, 0, (size_t)SW * SH * sizeof *g_pix);
}

int main(int argc, char **argv)
{
    gfx2_surf_t s;
    static uint16_t pix[SW * SH];
    g_pix = pix;
    uint32_t suma;
    int i;

    if (argc < 3) {
        printf("uso: banderas BD_con.bin BANDERA.BIN [BD_sin.bin]\n");
        return 2;
    }
    printf("\nLAS BANDERAS DE BD.BIN\n");

    memset(&s, 0, sizeof s);
    s.px = pix; s.w = SW; s.h = SH;

    suma = dxcc_suma_tabla();
    printf("\n  la tabla de prefijos de esta imagen suma %08lX\n",
           (unsigned long)suma);

    /* --- 1. el fichero bueno ---------------------------------------- */
    printf("\n  1. el BD.BIN con su seccion de banderas\n");
    g_bd = carga(argv[1], &g_bd_n);
    di(bandera_abre(lee, suma) == 1U, "se abre");
    di(bandera_hay() == 1U, "y dice que hay banderas");

    /* --- 2. las 153, y que sean las del generador -------------------- */
    printf("\n  2. las %u, pintadas y comparadas con el generador\n",
           dxcc_cuantos() ? 153U : 153U);
    {
        uint32_t fn = 0;
        uint8_t *f = carga(argv[2], &fn);
        int malas = 0, pintadas = 0;
        uint16_t npais = (uint16_t)(f[8] | (f[9] << 8));

        for (i = 0; i < (int)npais; i++) {
            int x, y, mal = 0;
            const uint8_t *orig = f + 18 + 16 * 2 + (size_t)i * 192;

            limpia();
            if (!bandera_pinta(&s, 0, 0, (uint8_t)i, BANDERA_CHICA)) { malas++; continue; }
            pintadas++;
            for (y = 0; y < (int)BANDERA_ALTO && !mal; y++) {
                for (x = 0; x < (int)BANDERA_ANCHO; x++) {
                    uint8_t idx = (uint8_t)((x & 1) ? (orig[(y * 24 + x) / 2] & 0x0F)
                                                    : (orig[(y * 24 + x) / 2] >> 4));
                    uint16_t esp = (uint16_t)(f[18 + 2 * idx]
                                 | (f[18 + 2 * idx + 1] << 8));
                    if (pix[y * SW + x] != esp) { mal = 1; break; }
                }
            }
            if (mal) { malas++; }
        }
        free(f);
        {
            char t[80];
            sprintf(t, "las %d se pintan", (int)npais);
            di(pintadas == (int)npais, t);
            di(malas == 0, "y cada una es, pixel a pixel, la del generador");
        }
    }

    /* --- 2b. LA GRANDE, que no es la chica ampliada ------------------ */
    printf("\n  2b. la grande (48x32), que es la del panel del mapa\n");
    {
        uint32_t fn = 0;
        uint8_t *f = carga(argv[2], &fn);
        uint16_t npais = (uint16_t)(f[8] | (f[9] << 8));
        const uint8_t *gr = f + 18 + 16 * 2 + (size_t)npais * 192;
        int i2, malas = 0, distintas = 0;

        di(f[4] == 2U, "el fichero es del formato de dos tamanos");
        di(f[10] == 48U && f[11] == 32U, "y dice 48x32 para la grande");

        for (i2 = 0; i2 < (int)npais; i2++) {
            int x, y, mal = 0, dif = 0;
            const uint8_t *o = gr + (size_t)i2 * 768;

            limpia();
            if (!bandera_pinta(&s, 0, 0, (uint8_t)i2, BANDERA_GRANDE)) {
                malas++; continue;
            }
            for (y = 0; y < (int)BANDERA_ALTO_G && !mal; y++) {
                for (x = 0; x < (int)BANDERA_ANCHO_G; x++) {
                    uint8_t idx = (uint8_t)((x & 1) ? (o[(y * 48 + x) / 2] & 0x0F)
                                                    : (o[(y * 48 + x) / 2] >> 4));
                    uint16_t esp = (uint16_t)(f[18 + 2 * idx]
                                 | (f[18 + 2 * idx + 1] << 8));
                    if (pix[y * SW + x] != esp) { mal = 1; break; }
                    /* y comparada con la chica ampliada x2: si fueran lo
                     * mismo, el juego grande no estaria aportando nada */
                    {
                        const uint8_t *c0 = f + 18 + 16 * 2 + (size_t)i2 * 192;
                        int xc = x / 2, yc = y / 2;
                        uint8_t ic = (uint8_t)((xc & 1)
                                     ? (c0[(yc * 24 + xc) / 2] & 0x0F)
                                     : (c0[(yc * 24 + xc) / 2] >> 4));
                        if (ic != idx) { dif = 1; }
                    }
                }
            }
            if (mal) { malas++; }
            if (dif) { distintas++; }
        }
        free(f);
        {
            char t[96];
            sprintf(t, "las %d grandes, pixel a pixel", (int)npais);
            di(malas == 0, t);
            sprintf(t, "%d de %d llevan detalle que la chica no tiene",
                    distintas, (int)npais);
            di(distintas > 30, t);
        }
        limpia();
        di(bandera_pinta(&s, 0, 0, 0U, 9U) == 0U, "un tamano que no existe no pinta");
    }

    /* --- 3. un pais que no existe ----------------------------------- */
    printf("\n  3. lo que no hay\n");
    limpia();
    di(bandera_pinta(&s, 0, 0, 200U, BANDERA_CHICA) == 0U, "un indice fuera de la tabla no pinta");
    di(bandera_pinta(&s, 0, 0, DXCC_SIN_PAIS, BANDERA_CHICA) == 0U,
       "y DXCC_SIN_PAIS tampoco");

    /* --- 4. LA PRUEBA QUE IMPORTA: la suma que no cuadra -------------- */
    printf("\n  4. la tabla corrida, que es el fallo que no se ve\n");
    di(bandera_abre(lee, suma ^ 1UL) == 0U, "con otra suma NO se abre");
    di(bandera_hay() == 0U, "y dice que no hay banderas");
    limpia();
    di(bandera_pinta(&s, 0, 0, 0U, BANDERA_CHICA) == 0U, "y no pinta ni una");

    /* --- 5. ficheros rotos ------------------------------------------- */
    printf("\n  5. ficheros rotos\n");
    {
        uint32_t base = (uint32_t)za_base();
        uint32_t dir = 0UL, tam = 0UL;
        (void)zona_alta_abre(lee);
        if (!zona_alta_donde(ZA_TIPO_BANDERA, &dir, &tam)) {
            printf("    no encuentro la seccion para romperla  MAL\n");
            g_fallos++;
        } else {
            uint32_t o = dir - base;
            uint8_t guarda[16];
            memcpy(guarda, &g_bd[o], 16U);

            g_bd[o] = 'X';
            di(bandera_abre(lee, suma) == 0U, "la magia cambiada se rechaza");
            memcpy(&g_bd[o], guarda, 16U);

            g_bd[o + 4U] = 9U;
            di(bandera_abre(lee, suma) == 0U, "una version desconocida se rechaza");
            memcpy(&g_bd[o], guarda, 16U);

            g_bd[o + 5U] = 32U;
            di(bandera_abre(lee, suma) == 0U, "otro ancho se rechaza");
            memcpy(&g_bd[o], guarda, 16U);

            g_bd[o + 8U] = 0xFFU; g_bd[o + 9U] = 0xFFU;
            di(bandera_abre(lee, suma) == 0U,
               "un numero de paises que no cuadra con el tamano se rechaza");
            memcpy(&g_bd[o], guarda, 16U);

            di(bandera_abre(lee, suma) == 1U, "y restaurado vuelve a abrir");
        }
    }

    /* --- 6. un BD.BIN sin banderas ----------------------------------- */
    if (argc > 3) {
        printf("\n  6. un BD.BIN de los de siempre, sin la seccion\n");
        free(g_bd);
        g_bd = carga(argv[3], &g_bd_n);
        di(bandera_abre(lee, suma) == 0U, "no se abre, y no es un fallo");
        di(bandera_hay() == 0U, "quien dibuja preguntara y dejara la columna como estaba");
        limpia();
        di(bandera_pinta(&s, 0, 0, 0U, BANDERA_CHICA) == 0U, "no pinta nada");
    }

    /* --- 7. el indice y el nombre, del mismo pais --------------------- */
    printf("\n  7. el indice y el nombre salen de la misma busqueda\n");
    {
        static const char *k[] = { "EA4ABC", "EA8XYZ", "DL1AB", "F6ABC",
                                   "RA6AVP", "YO8YMG", "9A2NA", "ZZ9ZZZ" };
        int ok = 1;
        for (i = 0; i < (int)(sizeof k / sizeof k[0]); i++) {
            const char *n = dxcc_pais(k[i]);
            uint8_t x = dxcc_indice(k[i]);
            if ((n == 0) != (x == DXCC_SIN_PAIS)) { ok = 0; }
            printf("      %-8s %-16s indice %d\n", k[i], n ? n : "(no se sabe)",
                   (x == DXCC_SIN_PAIS) ? -1 : (int)x);
        }
        di(ok, "los dos dicen lo mismo sobre si lo conocen");
        di(dxcc_indice("EA8XYZ") != dxcc_indice("EA4ABC"),
           "y Canarias no es Espana peninsular");
    }

    printf("\n%s (%d fallos)\n\n",
           g_fallos ? "HAY FALLOS" : "TODO CORRECTO", g_fallos);
    return g_fallos ? 1 : 0;
}
