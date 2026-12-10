/*
 * LA PANTALLA DE BALIZAS NCDXF: EL PANEL Y EL MAPA, PARA MIRARLOS.
 *
 * POR QUE EXISTE - 10/12/2026: una foto de la radio con el modo puesto
 * enseño que faltaban las dos cosas de aqui abajo.
 *
 * 1. EL BOTON DE LA FRECUENCIA NO SE DIBUJABA.
 *
 *    Estaba puesto en btn3, que es donde HFDL pone el suyo. Pero el hueco
 *    de btn3 se mide desde donde acaba la barra de progreso, y este panel
 *    no tiene barra: se le puso barra_w = 0, que bar_w() entiende como
 *    "la barra de siempre, 300 px" y NO como "no hay barra". Resultado:
 *    ancho negativo, por debajo del minimo de 70 px, y ui_digi.c -con
 *    razon- no lo pinta. Y ui_digi_boton3_hit() devuelve cero, asi que el
 *    toque tampoco entraba. La rotacion de frecuencias estaba escrita
 *    entera y era inalcanzable.
 *
 *    Un rotulo puesto en el estado y un boton que no existe en pantalla
 *    es un fallo MUDO: no hay aviso, no hay compilacion rota, no hay
 *    pixel raro. Simplemente no esta. Por eso la primera prueba de aqui
 *    es la general: TODO boton con rotulo tiene que dibujarse con ancho
 *    de verdad Y responder al toque en su propio centro.
 *
 * 2. NO HABIA MAPA.
 *
 *    El mapa del panel lo tenian FT8, HFDL, AIS, JTTY y WSPR, y balizas
 *    no estaba en la lista. Es el modo donde mas dice: dieciocho balizas
 *    repartidas por el mundo y una sola emitiendo en cada momento.
 *
 * Y las dos salen a fichero -out/baliza_panel.ppm y out/baliza_mapa.ppm-
 * porque una pantalla se mira. Lo que se mide aqui es lo que mirando no
 * se ve.
 */
#include "lcd_sim.h"
#include "gfx2.h"
#include "palette.h"
#include "ui_digi.h"
#include "mapa.h"
#include "baliza.h"
#include "font_ui_14.h"
#include "font_ui_14b.h"
#include <stdio.h>
#include <string.h>

const palette_t *g_pal = &k_pal_oscura;
static int fallos = 0;

static void exige(int cond, const char *que)
{
    printf("    %-62s %s\n", que, cond ? "bien" : "MAL");
    if (!cond) { fallos++; }
}

/*
 * EL PANEL DE VERDAD, no uno inventado. FT8_PANEL_Y es SPEC_Y y
 * FT8_PANEL_H sale de dos constantes mas de main.c, que aqui no se puede
 * compilar; los numeros son los que ya usa sim/mapa_pant.c para el mismo
 * hueco, y de ahi salen los del mapa:
 *
 *     FT8_MAPA_Y = FT8_PANEL_Y + UDG_HDR_H = 134
 *     FT8_MAPA_H = FT8_PANEL_H - UDG_HDR_H = 288
 *
 * La primera version de este banco puso 134 como el ALTO del panel en vez
 * de como el alto del mapa, y entonces la fila de botones y el mapa caian
 * los dos donde no era: salio que ningun boton se podia tocar -falso- y
 * que VE8AT se salia del mapa por arriba -tambien falso-. Un banco con la
 * geometria mal acusa al codigo de lo que es suyo.
 */
#define PANEL_Y 104
#define PANEL_H 318
#define MAPA_Y  (PANEL_Y + UDG_HDR_H)
#define MAPA_W  800
#define MAPA_AL (PANEL_H - UDG_HDR_H)

static void fondo(gfx2_surf_t *s, void *ctx)
{
    (void)ctx;
    gfx2_fill(s, 0, 0, GFX2_W, GFX2_H, gfx2_rgb(PAL_SURF_0));
}

/* El mapa se pinta por bandas, como en la radio: gfx2_render le da a cada
 * banda su trozo de buffer. Por eso la caja y la baliza que emite viven
 * aqui fuera y no en main(). */
static mapa_caja_t g_caja;
static uint8_t     g_emite;
static int16_t     g_rot_x;      /* donde acabo el rotulo, para medirlo */
static int16_t     g_rot_w;

static void pinta_mapa(gfx2_surf_t *s, void *ctx)
{
    mapa_caja_t c = g_caja;
    int16_t x, y;
    uint8_t i;

    (void)ctx;
    gfx2_fill(s, 0, MAPA_Y, (int16_t)MAPA_W, MAPA_AL, gfx2_rgb(0x06101AUL));
    mapa_dibuja(s, &c);
    for (i = 0U; i < (uint8_t)BALIZA_N; i++) {
        if (i == g_emite) { continue; }
        if (!mapa_loc_a_px(&c, baliza_loc(i), &x, &y)) { continue; }
        mapa_marca(s, &c, x, y, 0U, gfx2_rgb(0x2E8C68UL));
    }
    if (mapa_loc_a_px(&c, baliza_loc(g_emite), &x, &y)) {
        const char *q = baliza_call(g_emite);
        int16_t     w = gfx2_text_w(q, &font_ui_14b);
        int16_t     tx = (int16_t)(x + 8);

        mapa_marca(s, &c, x, y, 1U, gfx2_rgb(0x46E0A0UL));
        if (tx + w > (int16_t)MAPA_W - 2) { tx = (int16_t)(x - 8 - w); }
        if (tx < 2) { tx = 2; }
        gfx2_text(s, tx, (int16_t)(y - 8), q, &font_ui_14b,
                  gfx2_rgb(0x46E0A0UL));
        g_rot_x = tx;
        g_rot_w = w;
    }
}

/*
 * EL CORAZON DE ESTE BANCO.
 *
 * Para un estado cualquiera: cada boton con rotulo tiene que tener ancho
 * y tiene que responder en su centro. Se pregunta a ui_digi.c por la
 * geometria -no se escribe aqui el rectangulo- porque la geometria es
 * suya y una copia seria la que se quedara vieja.
 *
 * La geometria no esta expuesta boton a boton, asi que el centro se busca
 * barriendo: si en toda la fila de botones no hay NI UN pixel donde el
 * hit de ese boton diga que si, ese boton no se puede tocar. Es lento y
 * da igual: son 800 columnas una vez.
 */
static int vivo(const ui_digi_state_t *st,
                uint8_t (*hit)(const ui_digi_state_t *, uint16_t, uint16_t),
                const char *nombre, const char *rotulo)
{
    /* La fila de botones va ARRIBA del panel: btn_y() es st->y + 3. */
    int16_t  y = (int16_t)(st->y + 3 + UDG_BTN_H / 2);
    uint16_t x;
    int      desde = -1, hasta = -1;

    if (!rotulo) { return 1; }                    /* sin rotulo, nada que ver */

    for (x = 0U; x < (uint16_t)GFX2_W; x++) {
        uint16_t yy;
        int dentro = 0;

        for (yy = (uint16_t)(y - 2); yy < (uint16_t)(y + 2); yy++) {
            if (hit(st, x, yy)) { dentro = 1; break; }
        }
        if (dentro) {
            if (desde < 0) { desde = (int)x; }
            hasta = (int)x;
        }
    }
    printf("    %-10s \"%-8s\"  zona tactil x %3d..%-3d  %s\n",
           nombre, rotulo, desde, hasta,
           (desde >= 0 && hasta - desde >= 40) ? "se puede tocar"
                                               : "NO SE PUEDE TOCAR");
    if (desde < 0 || hasta - desde < 40) { fallos++; return 0; }
    return 1;
}

int main(void)
{
    ui_digi_state_t st;
    mapa_caja_t     caja;
    uint8_t         i;

    printf("\n  LA PANTALLA DE BALIZAS NCDXF\n");

    /* ---------------------------------------------------------------
     * 1. EL PANEL, tal como lo deja main.c
     * --------------------------------------------------------------- */
    memset(&st, 0, sizeof st);
    st.y     = PANEL_Y;
    st.h     = PANEL_H;
    st.filas = (uint8_t)BALIZA_FRECS;
    /* La ficha entera, como la deja bal_btn_rotulo(): el pais mas largo
     * de las dieciocho y un rumbo de cinco cifras, que es el peor caso. */
    st.btn   = "4U1UN  Naciones Unidas  262\xC2\xB0  12345 km";
    st.btn_w = 442;
    st.barra_dcha = 1U;
    st.barra_on   = 1U;
    st.barra_max  = 10U;
    st.barra_v    = 7U;
    st.barra_txt  = "17:53:15 UTC";
    /*
     * Y SIN QUINTO BOTON: en balizas el mapa va puesto desde que entras,
     * asi que no hay nada que conmutar. Un boton que solo puede estar
     * pulsado no es un boton. Ver mapa_puesto() en main.c.
     */
    st.btn5  = 0;
    /* La chapa no se usa: su sitio lo ocupa la barra, que lleva la hora.
     * Ver el panel de balizas en main.c. */
    st.chip  = 0;

    {
        static char fila[BALIZA_FRECS][48];
        for (i = 0U; i < (uint8_t)BALIZA_FRECS; i++) {
            uint8_t q = baliza_en(i, 0UL);   /* ranura 0: la primera de cada */

            snprintf(fila[i], sizeof fila[i], "%lu\t%s\t%s",
                     (unsigned long)(baliza_frec_hz(i) / 1000000UL),
                     baliza_call(q), baliza_pais(q));
            st.fila[i] = fila[i];
        }
    }

    lcd_sim_reset(0x0000);
    gfx2_render_screen(fondo, 0);
    ui_digi_draw_texto(&st);
    ui_digi_draw_chip(&st);
    ui_digi_draw_boton(&st);
    ui_digi_draw_boton5(&st);
    ui_digi_draw_barra(&st);
    lcd_sim_write_ppm("out/baliza_panel.ppm");

    /*
     * Y QUE LA BARRA SE PINTE DE VERDAD, CONTANDO PIXELES.
     *
     * Esto no es celo: al montar esta pantalla la barra no salia, y la
     * causa era que el estado la encendia arriba y una linea de mas
     * abajo la volvia a apagar. Todo lo demas cuadraba -el ancho de la
     * ventana de repintado salia en sus 336 px- porque esos numeros se
     * calculan sin mirar barra_on.
     *
     * Un banco que pregunta por la geometria da verde con la barra
     * apagada. Este cuenta los pixeles del color de relleno en la fila de
     * la barra, que es lo unico que no se puede fingir.
     *
     * Se pinta sola, sin el resto del panel, porque asi tambien queda
     * medido el camino que usa la radio una vez por segundo:
     * ui_digi_draw_barra() y nada mas.
     */
    {
        gfx2_rgba_t acento = gfx2_rgb(PAL_ACCENT);
        const uint16_t *fb;
        int x, pintados = 0;

        lcd_sim_reset(0x0000);
        gfx2_render_screen(fondo, 0);
        ui_digi_draw_barra(&st);
        fb = lcd_sim_fb();
        for (x = 0; x < LCD_W; x++) {
            uint16_t p = fb[(st.y + 3 + UDG_BTN_H / 2) * LCD_W + x];
            uint16_t a = (uint16_t)(((acento.r & 0xF8U) << 8)
                                  | ((acento.g & 0xFCU) << 3)
                                  | (acento.b >> 3));
            if (p == a) { pintados++; }
        }
        printf("    %d px del color de relleno en la fila de la barra\n",
               pintados);
        exige(pintados > 100,
              "la barra se pinta de verdad, no solo cuadra la geometria");
    }
    printf("\n    out/baliza_panel.ppm escrito\n");

    printf("\n  la barra de la ranura\n");
    printf("    ventana de repintado: %d px\n",
           (int)ui_digi_barra_ventana_w_dbg(&st));

    printf("\n  la ficha cabe en el boton\n");
    {
        int w = gfx2_text_w(st.btn, &font_ui_14b);

        printf("    \"%s\"\n      %d px en %d\n", st.btn, w, (int)st.btn_w);
        /* gfx2_text_in() centra en el ancho que se le da y lo que sobra se
         * pinta FUERA, encima de lo de al lado: un rotulo que no cabe no
         * avisa. Seis px de aire a cada lado. */
        exige(w <= (int)st.btn_w - 12,
              "la ficha mas larga posible cabe con aire a los lados");
    }

    printf("\n  los botones del panel, uno a uno\n");
    (void)vivo(&st, ui_digi_boton_hit,  "boton",  st.btn);
    (void)vivo(&st, ui_digi_boton2_hit, "boton2", st.btn2);
    (void)vivo(&st, ui_digi_boton3_hit, "boton3", st.btn3);
    (void)vivo(&st, ui_digi_boton4_hit, "boton4", st.btn4);
    (void)vivo(&st, ui_digi_boton5_hit, "boton5", st.btn5);

    /*
     * Y LA TRAMPA, MEDIDA: el mismo panel con el rotulo en btn3.
     * Tiene que salir MUERTO. Si algun dia ui_digi.c cambiara y esto
     * empezara a funcionar, mejor enterarse por aqui que por una foto.
     */
    printf("\n  la trampa del 09/12: el mismo rotulo en btn3, sin barra\n");
    {
        ui_digi_state_t mal = st;
        uint16_t x, y = (uint16_t)(st.y + 3 + UDG_BTN_H / 2);
        int toca = 0;

        /* La configuracion EXACTA del 09/12: sin barra y con la barra a la
         * izquierda. Con barra_dcha el tercer boton tiene hueco fijo y la
         * trampa no existe, asi que reproducirla pide volver a aquello. */
        mal.btn       = 0;
        mal.btn_w     = 0;
        mal.barra_dcha = 0U;
        mal.barra_on   = 0U;
        mal.barra_w    = 0;
        mal.btn3 = "14 MHz";
        for (x = 0U; x < (uint16_t)GFX2_W && !toca; x++) {
            if (ui_digi_boton3_hit(&mal, x, y)) { toca = 1; }
        }
        exige(!toca, "en btn3 sin barra el boton NO se puede tocar (por eso se movio)");
    }

    /* ---------------------------------------------------------------
     * 2. EL MAPA con las dieciocho balizas
     * --------------------------------------------------------------- */
    printf("\n  las dieciocho balizas en el mapa\n");
    mapa_pon(&caja, 0, MAPA_Y, MAPA_W, MAPA_AL);

    {
        int16_t px[BALIZA_N], py[BALIZA_N];
        uint8_t caben = 0U;
        uint8_t fuera = 0U;

        for (i = 0U; i < (uint8_t)BALIZA_N; i++) {
            if (!mapa_loc_a_px(&caja, baliza_loc(i), &px[i], &py[i])) {
                printf("    %-8s localizador %-8s NO SE ENTIENDE\n",
                       baliza_call(i), baliza_loc(i));
                fallos++;
                px[i] = py[i] = -1;
                continue;
            }
            caben++;
            if (px[i] < 0 || px[i] >= (int16_t)MAPA_W
                || py[i] < (int16_t)MAPA_Y
                || py[i] >= (int16_t)(MAPA_Y + MAPA_AL)) {
                fuera++;
                printf("    %-8s %-8s cae FUERA del mapa en %d,%d\n",
                       baliza_call(i), baliza_loc(i), px[i], py[i]);
            }
        }
        /*
         * UNA SE SALE: VE8AT, en Eureka (Nunavut), a 80 grados norte. El
         * mapa del mundo de esta radio no llega tan arriba y su pixel cae
         * siete por encima del borde.
         *
         * La primera version la dejaba sin pintar, porque mapa_marca() se
         * recorta sola. En la radio eso se veia asi: el boton decia
         * "VE8AT Canada" y en el mapa no habia ninguna marca encendida.
         * Peor que arrimarla.
         *
         * Ahora main.c la PEGA AL BORDE -bal_al_borde()-, y el rotulo
         * tambien, porque gfx2_text() no se recorta y acabaria escrito
         * sobre la cabecera del panel.
         *
         * Se exige que sea UNA y no mas: si manana el mapa cambia de
         * recorte y se salen cuatro, hay que mirarlo.
         */
        printf("    %u de las %u se salen del mapa\n",
               (unsigned)fuera, (unsigned)BALIZA_N);
        exige(fuera <= 1U,
              "como mucho una se sale (VE8AT, 80 N, fuera del mapa)");
        exige(caben == (uint8_t)BALIZA_N,
              "las dieciocho tienen un localizador que el mapa entiende");

        /*
         * Y QUE NO ESTEN TODAS EN EL MISMO SITIO. Un fallo de signo o de
         * escala en el parser deja las dieciocho en un pegote y el mapa
         * sigue "funcionando": sale un punto. Se exige que ocupen de
         * verdad el ancho del mundo, que es lo que son - de Hawai a
         * Nueva Zelanda pasando por Finlandia.
         */
        {
            int16_t minx = 32767, maxx = -32768, miny = 32767, maxy = -32768;

            for (i = 0U; i < (uint8_t)BALIZA_N; i++) {
                if (px[i] < 0) { continue; }
                if (px[i] < minx) { minx = px[i]; }
                if (px[i] > maxx) { maxx = px[i]; }
                if (py[i] < miny) { miny = py[i]; }
                if (py[i] > maxy) { maxy = py[i]; }
            }
            printf("    reparto: x %d..%d (%d px de %d), y %d..%d (%d px de %d)\n",
                   minx, maxx, maxx - minx, (int)MAPA_W,
                   miny, maxy, maxy - miny, (int)MAPA_AL);
            exige(maxx - minx > (int16_t)(MAPA_W / 2),
                  "estan repartidas por el mundo, no amontonadas");
            exige(maxy - miny > 60,
                  "y tambien de norte a sur");
        }
    }

    /* El dibujo: las diecisiete huecas y la que emite rellena, encima. */
    g_caja  = caja;
    g_emite = baliza_en(0U, 0UL);
    g_rot_x = -1;
    lcd_sim_reset(0x0000);
    gfx2_render_screen(fondo, 0);
    gfx2_render(0, MAPA_Y, (int16_t)MAPA_W, MAPA_AL, pinta_mapa, 0);
    lcd_sim_write_ppm("out/baliza_mapa.ppm");
    printf("\n    out/baliza_mapa.ppm escrito\n");
    printf("    la que emite en 14 MHz en la ranura 0 es %s, rotulo en x %d\n",
           baliza_call(g_emite), (int)g_rot_x);
    exige(g_rot_x >= 0 && g_rot_x + g_rot_w <= (int16_t)MAPA_W,
          "su indicativo cabe entero dentro del mapa");

    printf("\n  %s (%d fallos)\n",
           fallos ? "HAY FALLOS" : "TODO CORRECTO", fallos);
    return fallos ? 1 : 0;
}
