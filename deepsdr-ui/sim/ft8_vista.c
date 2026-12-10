/*
 * LAS DOS PANTALLAS CON BANDERAS DE VERDAD, DIBUJADAS.
 *
 * POR QUE EXISTE - 05/12/2026.
 *
 * sim/banderas.c comprueba que cada bandera que sale de BD.BIN es, byte a
 * byte, la que metio el generador. sim/dxcc_test.c comprueba que el
 * nombre mas largo cabe en su columna con la bandera puesta. Los dos
 * miran numeros, y ninguno de los dos mira LO QUE SE VE.
 *
 * Esto dibuja las dos pantallas que cambiaron -la lista de FT8 y la ficha
 * del mapa- CON un BD.BIN cargado, y comprueba sobre los pixeles las dos
 * cosas que ningun numero dice:
 *
 *   - que la bandera de la lista acaba donde acaba la columna y no se
 *     mete por debajo del nombre;
 *   - que la ficha pinta la bandera grande y la rosa del rumbo.
 *
 * Y deja las dos fotos para mirarlas, que es lo unico que dice si esto
 * esta bien puesto o solo esta bien medido.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bandera.h"
#include "dxcc.h"
#include "zona_alta.h"
#include "mapa.h"
#include "mapa_eti.h"
#include "ui_digi.h"
#include "gfx2.h"
#include "palette.h"
#include "lcd_sim.h"
#include "idioma.h"

const palette_t *g_pal = &k_pal_oscura;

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
    printf("    %-58s %s\n", que, bien ? "bien" : "MAL ");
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
    if (p == 0 || fread(p, 1U, (size_t)t, f) != (size_t)t) { exit(2); }
    fclose(f);
    *n = (uint32_t)t;
    return p;
}

/* ------------------------------------------------------------------ */
/* La lista de FT8                                                     */

#define LIS_W 800
#define LIS_H 220

static ui_digi_state_t g_st;
static char g_lin[8][96];

/* La misma funcion que le pasa main.c a ui_digi.c. */
static uint8_t pinta_bandera(gfx2_surf_t *s, int16_t x, int16_t y, uint8_t pais)
{
    return bandera_pinta(s, x, (int16_t)(y - 1), pais, BANDERA_CHICA);
}

static void pon_fila(uint8_t i, const char *hhmm, int hz, int db,
                     const char *dt, const char *msg, int km, const char *call)
{
    char kms[8];

    if (km > 0) { snprintf(kms, sizeof kms, "%d", km); }
    else        { kms[0] = '\0'; }
    snprintf(g_lin[i], sizeof g_lin[0], "%s\t%04d\t%+d\t%s\t%s\t%s\t%s",
             hhmm, hz, db, dt, msg, kms,
             dxcc_pais(call) ? dxcc_pais(call) : "");
    g_st.fila[i] = g_lin[i];
    g_st.fila_pais[i] = dxcc_indice(call);
}

/* ------------------------------------------------------------------ */
/* La ficha del mapa                                                   */

#define MAP_W 800
#define MAP_H 288

static mapa_caja_t g_caja;

/* El trozo de mapa alrededor del elegido, ANTES de elegirlo. Ver la
 * prueba del anillo. */
static uint16_t g_sin[32 * 32];

static uint8_t mete(const char *call, const char *loc, int16_t db, uint16_t min)
{
    mapa_eti_dx_t dx;
    size_t n;

    memset(&dx, 0, sizeof dx);
    /* Como main.c: cero no es "no se sabe". Ver mapa_eti_dx_t. */
    dx.hz     = 2128U;
    dx.dt_x10 = -6;
    n = strlen(call); if (n > sizeof dx.call - 1U) { n = sizeof dx.call - 1U; }
    memcpy(dx.call, call, n); dx.call[n] = '\0';
    n = strlen(loc); if (n > sizeof dx.loc - 1U) { n = sizeof dx.loc - 1U; }
    memcpy(dx.loc, loc, n); dx.loc[n] = '\0';
    dx.snr = db;
    dx.minuto = min;
    return mapa_eti_pon(&dx);
}

static void pinta_mapa(gfx2_surf_t *s, void *ctx)
{
    (void)ctx;
    mapa_dibuja(s, &g_caja);
    mapa_eti_dibuja(s);
    mapa_zoom_botones(s, &g_caja);
    mapa_eti_ficha(s, 700U);
}

/* Cuenta cuantos pixeles de la banda `y`..`y+h` dentro de `x`..`x+w` NO
 * son del color de fondo. Es lo que distingue "hay algo dibujado" de "ese
 * trozo se quedo vacio". */
static int pintados(int x, int y, int w, int h, uint16_t fondo)
{
    const uint16_t *fb = lcd_sim_fb();
    int i, j, n = 0;

    for (j = y; j < y + h; j++) {
        for (i = x; i < x + w; i++) {
            if (fb[(size_t)j * LCD_W + (size_t)i] != fondo) { n++; }
        }
    }
    return n;
}

/*
 * CUANTOS COLORES DISTINTOS HAY EN LA FRANJA. Mas de uno quiere decir que
 * ahi dentro se ha dibujado algo.
 *
 * Se cuenta asi y no contra un color fijo porque el fondo del panel no es
 * negro -lo pinta ui_digi.c- y preguntar por un color concreto seria
 * apuntar en el banco un numero de la paleta: el dia que alguien cambie
 * el tema, la prueba pasaria a medir el tema en vez de la bandera.
 */
static int colores_en(int x, int y, int w, int h)
{
    const uint16_t *fb = lcd_sim_fb();
    uint16_t primero = fb[(size_t)y * LCD_W + (size_t)x];
    int i, j, n = 0;

    for (j = y; j < y + h; j++) {
        for (i = x; i < x + w; i++) {
            if (fb[(size_t)j * LCD_W + (size_t)i] != primero) { n++; }
        }
    }
    return n;
}

int main(int argc, char **argv)
{
    const char *ruta = (argc > 1) ? argv[1] : "out/BD_ban.bin";
    int16_t px, py;

    printf("\nLAS DOS PANTALLAS CON BANDERAS\n");

    g_bd = carga(ruta, &g_bd_n);
    idioma_pon(IDIOMA_ES);
    di(bandera_abre(lee, dxcc_suma_tabla()) && bandera_hay(),
       "el fichero abre y hay banderas");

    /* ---------------------------------------------------------------- */
    printf("\n  1) la lista de FT8\n");
    {
        int16_t fin_col;
        int y0;

        memset(&g_st, 0, sizeof g_st);
        g_st.y      = 104;
        g_st.h      = 318;
        g_st.filas  = 15;
        g_st.btn    = "Borrar";
        g_st.chip   = "6/15";
        g_st.cols   = ui_digi_cols_ft8;
        g_st.ncols  = UI_DIGI_COLS_FT8_N;
        g_st.titulos = "Hora\tHz\tdB\tDT\tMensaje\tkm\tPaís";
        g_st.bandera   = pinta_bandera;
        g_st.bandera_w = (int16_t)(BANDERA_ANCHO + 4);
        g_st.col_bandera = UI_DIGI_COLS_FT8_N;

        pon_fila(0, "20:15", 1263, -8,  "+0,2", "CQ DX EA4ABC IN80", 1049, "F1BHB");
        pon_fila(1, "20:15",  842, +3,  "-0,1", "DL5AN TA3NK KM39",  2744, "TA3NK");
        pon_fila(2, "20:16", 1570, -15, "+0,4", "CQ ZL2AB RF80",    19904, "ZL2AB");
        pon_fila(3, "20:16",  365, -3,  "+0,1", "EA4ABC K1ABC FN42", 5620, "K1ABC");
        pon_fila(4, "20:16", 2011, -19, "-0,3", "CQ DX JA5AFW PM64", 10720, "JA5AFW");
        pon_fila(5, "20:17",  911, +12, "+0,0", "CQ HI3TEJ FK49",    6780, "HI3TEJ");

        lcd_sim_reset(0x0000);
        ui_digi_draw_texto(&g_st);
        lcd_sim_write_ppm("out/ft8_lista_banderas.ppm");

        /*
         * LA BANDERA, PEGADA AL FINAL DE LA COLUMNA. La ultima columna de
         * ui_digi_cols_ft8 es negativa: dice donde TERMINA.
         */
        fin_col = (int16_t)(-ui_digi_cols_ft8[UI_DIGI_COLS_FT8_N - 1]);
        y0 = 104 + UDG_HDR_H + UDG_LINE_H;   /* cabecera + renglon de titulos */
        di(colores_en((int)fin_col - BANDERA_ANCHO, y0, BANDERA_ANCHO,
                      6 * UDG_LINE_H) > 300,
           "hay banderas pegadas al final de la columna");
        /*
         * Y EL AIRE ENTRE LA BANDERA Y EL NOMBRE, VACIO. Si el nombre se
         * metiera por debajo de la bandera, esta franja de cuatro pixeles
         * tendria letra dentro.
         */
        di(colores_en((int)fin_col - BANDERA_ANCHO - 4, y0, 4,
                      6 * UDG_LINE_H) == 0,
           "y el aire que las separa del nombre sigue vacio");
        printf("    foto en out/ft8_lista_banderas.ppm\n");
    }

    /* ---------------------------------------------------------------- */
    printf("\n  2) la ficha del mapa\n");
    {
        int cuerpo;

        mapa_pon(&g_caja, 0, 0, MAP_W, MAP_H);
        mapa_eti_empieza(&g_caja, "IN80");
        (void)mete("TA3NK", "KM39", -8, 700U);
        (void)mete("K1ABC", "FN42", -3, 700U);
        mapa_eti_cierra();
        (void)mapa_loc_a_px(&g_caja, "KM39", &px, &py);
        di(mapa_eti_toca(px, py) != 0U, "se elige una estacion");

        /*
         * Y SE VUELVE A LLENAR LA LISTA, que es lo que hace la radio: las
         * etiquetas se rehacen en cada fotograma y `elegida` se decide al
         * crearlas, comparando con quien este elegido ENTONCES. Sin esta
         * segunda vuelta el banco dibujaria el fotograma anterior al
         * toque, o sea sin anillo y sin rotulo resaltado, y estaria
         * midiendo algo que en la radio no pasa nunca.
         */
        mapa_eti_empieza(&g_caja, "IN80");
        (void)mete("TA3NK", "KM39", -8, 700U);
        (void)mete("K1ABC", "FN42", -3, 700U);
        mapa_eti_cierra();

        lcd_sim_reset(0xF81F);
        gfx2_render(0, 0, MAP_W, MAP_H, pinta_mapa, 0);

        /* La bandera grande, en su hueco de la ficha. */
        cuerpo = pintados(8 + 10, MAP_H - 8 - 76 + 22, BANDERA_ANCHO_G,
                          BANDERA_ALTO_G, 0xF81F);
        di(cuerpo > (BANDERA_ANCHO_G * BANDERA_ALTO_G) / 2,
           "la ficha pinta la bandera grande");

        /*
         * EL ANILLO DEL ELEGIDO. Se mira el cuadrado que lo contiene y se
         * cuenta lo que no es fondo; un anillo de radio 9 son unos 100
         * pixeles entre las dos circunferencias, asi que con 40 basta
         * para distinguir "esta" de "no esta" sin atarse al antialias.
         */
        {
            int r = 9, n, i, j;
            const uint16_t *fb;

            /*
             * CONTRA EL MISMO FOTOGRAMA SIN ELEGIDO, y no contra un color
             * de fondo: ahi debajo esta el mapa, asi que "cuantos pixeles
             * no son del fondo" cuenta tambien las costas y da 441 de 441
             * aunque no se haya pintado nada. Lo que dice si el anillo
             * esta es QUE CAMBIA al elegir.
             */
            mapa_eti_suelta();
            mapa_eti_empieza(&g_caja, "IN80");
            (void)mete("TA3NK", "KM39", -8, 700U);
            (void)mete("K1ABC", "FN42", -3, 700U);
            mapa_eti_cierra();
            lcd_sim_reset(0xF81F);
            gfx2_render(0, 0, MAP_W, MAP_H, pinta_mapa, 0);
            fb = lcd_sim_fb();
            for (j = 0; j < 2 * r + 3; j++) {
                for (i = 0; i < 2 * r + 3; i++) {
                    int xx = (int)px - r - 1 + i, yy = (int)py - r - 1 + j;

                    g_sin[j * 32 + i] = fb[(size_t)yy * LCD_W + (size_t)xx];
                }
            }

            /* y otra vez con el elegido */
            (void)mapa_eti_toca(px, py);
            mapa_eti_empieza(&g_caja, "IN80");
            (void)mete("TA3NK", "KM39", -8, 700U);
            (void)mete("K1ABC", "FN42", -3, 700U);
            mapa_eti_cierra();
            lcd_sim_reset(0xF81F);
            gfx2_render(0, 0, MAP_W, MAP_H, pinta_mapa, 0);
            lcd_sim_write_ppm("out/mapa_ficha_bandera.ppm");
            fb = lcd_sim_fb();
            n = 0;
            for (j = 0; j < 2 * r + 3; j++) {
                for (i = 0; i < 2 * r + 3; i++) {
                    int xx = (int)px - r - 1 + i, yy = (int)py - r - 1 + j;

                    if (fb[(size_t)yy * LCD_W + (size_t)xx] != g_sin[j * 32 + i]) {
                        n++;
                    }
                }
            }
            printf("    al elegir cambian %d pixeles alrededor del punto\n", n);
            di(n > 40, "el elegido lleva su anillo en el mapa");
        }
        printf("    foto en out/mapa_ficha_bandera.ppm\n");
    }

    printf("\n%s (%d fallos)\n\n",
           g_fallos ? "HAY FALLOS" : "TODO CORRECTO", g_fallos);
    return g_fallos ? 1 : 0;
}
