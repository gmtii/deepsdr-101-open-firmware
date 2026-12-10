/*
 * QUE EL RUIDO NO SE ENSENE COMO SI FUERA TRAFICO.
 *
 * POR QUE EXISTE - 24/11/2026.
 *
 * *** Reportado con una foto: la radio en 145,925 MHz, APRS9K6, el
 * espectro completamente plano -solo ruido, S4- y dos renglones en el
 * panel de texto con su hora delante, como si hubiera pasado un
 * satelite. ***
 *
 *     17:05 /QS O;-10>DR^5# -9:&.a
 *     17:09 kGKtD-10>d3Ko ]-9,P@'6bJ-8:5.....5.B...h...R...o?.9...
 *
 * No eran tramas. Un indicativo de AX.25 solo puede llevar A-Z y 0-9, y
 * ahi hay barras, corchetes, comillas y caracteres que ni se imprimen.
 *
 * LA CAUSA es que la comprobacion de AX.25 son DIECISEIS BITS: una de
 * cada 65.536 cadenas de ruido la pasa por casualidad. Y candidatas hay
 * de sobra, porque el HDLC ve una bandera 0x7E cada 256 bits por azar.
 * Medido con ruido blanco en el camino de 9.600: 6,2 tramas candidatas
 * por segundo, o sea MEDIA TRAMA FALSA POR HORA en pantalla.
 *
 * Media por hora parece poco hasta que se piensa en lo que hay al otro
 * lado: en 145,925 pasa un satelite unos minutos al dia. Dejado asi, la
 * primera trama que vea un usuario es casi seguro mentira.
 *
 * QUE MIDE ESTE BANCO, Y POR QUE CADA COSA:
 *
 *   1. Que una trama de verdad entra. Si esto falla, lo demas sobra: un
 *      filtro que tira ruido y trafico no vale para nada.
 *   2. Que una trama con un caracter imposible en el indicativo Y LA
 *      COMPROBACION REHECHA no entra. Es el filtro a pelo: la
 *      comprobacion esta bien y aun asi tiene que caer.
 *   3. DOSCIENTAS tramas de contenido aleatorio con la comprobacion
 *      correcta. Eso es EXACTAMENTE lo que el ruido fabrica cada dos
 *      horas, pero sin esperar dos horas. Ninguna puede salir.
 *   4. Los casos legitimos que un filtro escrito con prisa rompe:
 *      indicativo corto con relleno, SSID 0, SSID 15 y camino con
 *      repetidores.
 *   5. Y ruido de verdad por la cadena entera, que es de donde salio el
 *      numero de arriba.
 *
 * LO QUE NO MIDE: si en antena hay mas candidatas que con ruido blanco.
 * El ruido de una banda real lleva impulsos y portadoras al lado, y eso
 * sube el ritmo de candidatas, no lo baja. O sea que el numero de arriba
 * es el SUELO, no el techo.
 */
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "ax25.h"

#define FS    96000.0f
#define SPB   10            /* 96000 / 9600, exactas */

static int g_fallos;

static void bien(const char *que, int ok, const char *dato)
{
    printf("    %-52s %s", que, ok ? "bien" : "MAL ");
    if (dato) { printf("  %s", dato); }
    printf("\n");
    if (!ok) { g_fallos++; }
}

/* ------------------------------------------------------------------ */
/* El transmisor, el mismo de sim/g3ruh.c                              */
/* ------------------------------------------------------------------ */

static void dir(uint8_t *d, const char *ind, int ssid, int ultima)
{
    int i, n = (int)strlen(ind);

    for (i = 0; i < 6; i++) {
        char c = (i < n) ? ind[i] : ' ';
        d[i] = (uint8_t)(((uint8_t)c) << 1);
    }
    d[6] = (uint8_t)(0x60U | ((uint8_t)ssid << 1) | (ultima ? 1U : 0U));
}

static void pon_fcs(uint8_t *d, uint16_t *n)
{
    uint16_t fcs = (uint16_t)(ax25_fcs(d, *n) ^ 0xFFFFU);
    d[(*n)++] = (uint8_t)(fcs & 0xFFU);
    d[(*n)++] = (uint8_t)(fcs >> 8);
}

typedef struct {
    uint32_t lfsr;
    int      nrzi, unos;
    float   *buf;
    int      n, max;
    float    ant;
} tx_t;

static int scram(tx_t *t, int bit)
{
    int s = bit ^ (int)((t->lfsr >> 11) & 1U) ^ (int)((t->lfsr >> 16) & 1U);
    t->lfsr = (t->lfsr << 1) | (uint32_t)s;
    return s;
}

static void emite_nivel(tx_t *t, int nivel)
{
    float obj = nivel ? 1.0f : -1.0f;
    int i;
    for (i = 0; i < SPB; i++) {
        t->ant += 0.55f * (obj - t->ant);
        if (t->n < t->max) { t->buf[t->n++] = t->ant; }
    }
}

static void emite_bit(tx_t *t, int bit)
{
    if (!bit) { t->nrzi = !t->nrzi; }
    emite_nivel(t, scram(t, t->nrzi));
}

static void emite_dato(tx_t *t, int bit)
{
    emite_bit(t, bit);
    if (bit) {
        t->unos++;
        if (t->unos == 5) { emite_bit(t, 0); t->unos = 0; }
    } else {
        t->unos = 0;
    }
}

static void emite_bandera(tx_t *t)
{
    int i;
    emite_bit(t, 0);
    for (i = 0; i < 6; i++) { emite_bit(t, 1); }
    emite_bit(t, 0);
    t->unos = 0;
}

static void emite_trama(tx_t *t, const uint8_t *d, uint16_t n)
{
    int i, b;
    for (i = 0; i < 8; i++) { emite_bandera(t); }
    for (i = 0; i < (int)n; i++) {
        for (b = 0; b < 8; b++) { emite_dato(t, (d[i] >> b) & 1); }
    }
    for (i = 0; i < 3; i++) { emite_bandera(t); }
}

/* ------------------------------------------------------------------ */

#define MAX_MUESTRAS 2000000
static float g_audio[MAX_MUESTRAS];
static char  g_texto[8192];

/* Mete una trama por la cadena y devuelve lo que ha salido por pantalla. */
static void pasa(const uint8_t *d, uint16_t n, ax25_info_t *in)
{
    tx_t t;
    int i, k = 0;
    char c;

    memset(&t, 0, sizeof t);
    t.lfsr = 0x1A2B3U; t.buf = g_audio; t.max = MAX_MUESTRAS;
    emite_trama(&t, d, n);

    (void)ax25_start_g3ruh(FS);
    for (i = 0; i + 64 <= t.n; i += 64) { ax25_process(&g_audio[i], 64U); }
    while (ax25_get_char(&c) && k < (int)sizeof g_texto - 1) { g_texto[k++] = c; }
    g_texto[k] = '\0';
    ax25_info(in);
}

static uint32_t s_rnd = 2026U;
static uint32_t aleat(void)
{
    s_rnd = s_rnd * 1664525u + 1013904223u;
    return s_rnd >> 8;
}
static float gauss(void)
{
    int i; float s = 0.0f;
    for (i = 0; i < 12; i++) { s += (float)(aleat() & 0xFFFFFu) * (1.0f / 1048576.0f) - 0.5f; }
    return s;
}

int main(void)
{
    uint8_t d[AX25_TRAMA_MAX];
    uint16_t n;
    ax25_info_t in;

    printf("\nQUE EL RUIDO NO SE ENSENE COMO SI FUERA TRAFICO\n");

    /* --- 1. una trama de verdad entra ------------------------------ */
    printf("\n  1. una trama de verdad, que es lo que no se puede romper\n");
    n = 0;
    dir(&d[n], "APRS", 0, 0); n = (uint16_t)(n + 7);
    dir(&d[n], "EA4XYZ", 9, 1); n = (uint16_t)(n + 7);
    d[n++] = 0x03U; d[n++] = 0xF0U;
    memcpy(&d[n], "hola", 4); n = (uint16_t)(n + 4);
    pon_fcs(d, &n);
    pasa(d, n, &in);
    bien("entra y sale en pantalla", in.tramas_ok == 1U, g_texto);
    bien("y no se cuenta como falsa", in.tramas_falsas == 0U, NULL);

    /* --- 2. el filtro a pelo --------------------------------------- */
    printf("\n  2. un caracter imposible en el indicativo, con la\n");
    printf("     comprobacion REHECHA para que este bien\n");
    n = 0;
    dir(&d[n], "APRS", 0, 0); n = (uint16_t)(n + 7);
    dir(&d[n], "EA4XYZ", 9, 1); n = (uint16_t)(n + 7);
    d[n++] = 0x03U; d[n++] = 0xF0U;
    memcpy(&d[n], "hola", 4); n = (uint16_t)(n + 4);
    d[8] = (uint8_t)('/' << 1);          /* segundo caracter del origen */
    pon_fcs(d, &n);
    bien("la comprobacion de esta trama ESTA BIEN",
         ax25_fcs(d, n) == 0xF0B8U, NULL);
    pasa(d, n, &in);
    bien("y aun asi NO sale en pantalla", in.tramas_ok == 0U, NULL);
    bien("se cuenta como falsa", in.tramas_falsas == 1U, NULL);
    bien("y el panel se queda vacio", g_texto[0] == '\0', NULL);

    /* --- 3. doscientas colisiones de la comprobacion --------------- */
    printf("\n  3. 200 tramas de contenido ALEATORIO con la comprobacion\n");
    printf("     correcta: lo que el ruido fabrica cada dos horas\n");
    {
        int k, salieron = 0, falsas = 0;
        for (k = 0; k < 200; k++) {
            uint16_t i, largo = (uint16_t)(17U + (aleat() % 40U));
            n = 0;
            for (i = 0; i < largo; i++) { d[n++] = (uint8_t)(aleat() & 0xFFU); }
            pon_fcs(d, &n);
            pasa(d, n, &in);
            salieron += (int)in.tramas_ok;
            falsas   += (int)in.tramas_falsas;
        }
        {
            char dato[64];
            sprintf(dato, "%d salieron, %d tiradas", salieron, falsas);
            bien("ninguna sale en pantalla", salieron == 0, dato);
            bien("y la cadena las ha visto todas", falsas >= 190, NULL);
        }
    }

    /* --- 4. lo legitimo que un filtro con prisa rompe --------------- */
    printf("\n  4. casos legitimos que NO se pueden tirar\n");
    {
        struct { const char *o; int so; const char *dd; int sd; int digis;
                 const char *que; } cc[] = {
            { "EA1A",   0, "APRS", 0, 0, "indicativo corto, con relleno" },
            { "EA4XYZ", 0, "APRS", 0, 0, "SSID 0 en los dos" },
            { "EA4XYZ",15, "APRS",15, 0, "SSID 15" },
            { "EA4XYZ", 9, "APRS", 0, 2, "con dos repetidores" },
        };
        size_t k;
        for (k = 0; k < sizeof cc / sizeof cc[0]; k++) {
            int g;
            n = 0;
            dir(&d[n], cc[k].dd, cc[k].sd, 0); n = (uint16_t)(n + 7);
            dir(&d[n], cc[k].o,  cc[k].so, cc[k].digis == 0); n = (uint16_t)(n + 7);
            for (g = 0; g < cc[k].digis; g++) {
                dir(&d[n], (g == 0) ? "WIDE1" : "WIDE2",
                    g + 1, g == cc[k].digis - 1);
                n = (uint16_t)(n + 7);
            }
            d[n++] = 0x03U; d[n++] = 0xF0U;
            memcpy(&d[n], "ok", 2); n = (uint16_t)(n + 2);
            pon_fcs(d, &n);
            pasa(d, n, &in);
            bien(cc[k].que, in.tramas_ok == 1U, g_texto);
        }
    }

    /* --- 5. ruido de verdad, por la cadena entera ------------------- */
    printf("\n  5. ruido blanco por la cadena entera\n");
    {
        long total = (long)(FS * 60.0f * 5.0f);   /* cinco minutos */
        long i;
        float buf[64];
        char c;
        int salio = 0;

        (void)ax25_start_g3ruh(FS);
        for (i = 0; i < total; i += 64) {
            int k;
            for (k = 0; k < 64; k++) { buf[k] = 0.30f * gauss(); }
            ax25_process(buf, 64U);
            while (ax25_get_char(&c)) { salio++; }
        }
        ax25_info(&in);
        {
            char dato[96];
            sprintf(dato, "%lu candidatas en 5 min = %.1f/s",
                    (unsigned long)in.tramas_mal, in.tramas_mal / 300.0);
            bien("el ruido abre candidatas a buen ritmo", in.tramas_mal > 1000U, dato);
            bien("y NINGUNA llega a la pantalla", salio == 0, NULL);
        }
    }

    printf("\n%s (%d fallos)\n\n",
           g_fallos ? "HAY FALLOS" : "TODO CORRECTO", g_fallos);
    return g_fallos ? 1 : 0;
}
