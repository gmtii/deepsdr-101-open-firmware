/*
 * ======================================================================
 * RWM: DETECTAR DESPUES DE FILTRAR, Y CUANTO SE GANA - 14/11/2026
 * ======================================================================
 *
 * sim/rwm.c mide el decodificador con la ENVOLVENTE ya hecha. Este mide lo
 * de antes: de donde sale esa envolvente, que es lo que decide cuanto ruido
 * entra en la deteccion.
 *
 * LOS DOS CAMINOS, CON LA MISMA SENAL BIT A BIT:
 *
 *   A  como estaba: magnitud de I y Q a 96 kHz -o sea con TODO el ruido
 *      que deja pasar el filtro de canal de AM, unos 4 kHz- y despues
 *      promediar 32 magnitudes por trozo.
 *   B  lo nuevo: promediar I y Q por separado, un paso bajo complejo
 *      estrecho, y la magnitud al final.
 *
 * POR QUE NO ES LO MISMO. El detector de envolvente es no lineal: por
 * debajo de cierta relacion senal/ruido no se limita a dejar pasar el ruido
 * que le sobra, lo CONVIERTE en ruido de amplitud. Una vez convertido ya no
 * hay filtro que lo quite, y por eso promediar magnitudes no recupera lo que
 * se habria ganado filtrando antes.
 *
 * Y LO QUE PONE EL LIMITE POR ARRIBA NO ES LA SENAL, ES EL DIAL. Un polo
 * complejo estrecho centrado en continua se come la portadora si la
 * sintonia esta desviada. Por eso aqui se mide SIEMPRE con desvio, y el
 * veredicto no es "cuanto ruido aguanta" sino "cuanto ruido aguanta
 * estando el dial donde de verdad va a estar".
 *
 * LA SENAL. Portadora de amplitud 1 a `foff` hercios de continua, conmutada
 * segun la norma, mas ruido gaussiano complejo de desviacion `sigma` por
 * cuadratura, todo a 96 kHz, y pasado por dos polos a 4 kHz en I y en Q que
 * es lo que hace el filtro de canal de AM. `sigma` NO es comparable con la
 * de sim/rwm.c: alli es ruido sobre la envolvente y aqui sobre cada
 * cuadratura antes de detectar.
 *
 * EL BARRIDO DE RWM_IQ_HZ, cuatro semillas por casilla, midiendo el sigma
 * mas alto que engancha el tren de 10 Hz con su borde de minuto:
 *
 * PRIMER BARRIDO, CON EL POLO CLAVADO EN CONTINUA -como estaba el 14/11 por
 * la tarde-. Cuatro semillas por casilla, midiendo el sigma mas alto que
 * engancha el tren de 10 Hz con su borde de minuto:
 *
 *      polo IQ   dial clavado   +100 Hz   +200 Hz   +400 Hz
 *       40 Hz        5,00         0,70      0,30      0,10   <- lo mejor y lo peor
 *      200 Hz        4,00         3,50      4,00      2,00
 *      300 Hz        3,50         3,00      3,00      2,50
 *     (camino A)     1,00         1,00      1,00      1,00
 *
 * Y ahi esta la trampa: con 40 Hz la medida de laboratorio es la mejor de
 * la tabla y con 100 Hz de desvio de dial se queda PEOR QUE NO FILTRAR. Un
 * polo estrecho clavado en continua no perdona que el dial no lo este, y el
 * dial de una radio lo mueve una persona.
 *
 * SEGUNDO BARRIDO, CON EL POLO SIGUIENDO A LA PORTADORA. La columna del
 * desvio se aplana -ya no hay que elegir entre ganancia y dial- pero
 * aparece una columna nueva que el primer barrido no tenia:
 *
 *      polo IQ    0 Hz   +400 Hz   +800 Hz   TRENES FALSOS en 30 min de ruido
 *       60 Hz     5,00     3,50      2,50     30 de 30   <- resuena
 *      120 Hz     4,00     3,50      3,00      3 de 30
 *      160 Hz     4,00     4,00      3,00      0 de 30
 *      200 Hz     4,00     4,00      3,50      0 de 30   <- elegido
 *      250 Hz     3,50     4,00      3,50      0 de 30
 *
 * *** Y ESA COLUMNA NACIO DE UN FALLO QUE SE METIO AQUI MISMO. *** Con el
 * polo centrandose solo y estrecho, sesenta segundos de ruido puro bastaban
 * para que el decodificador declarase «tren de 10 Hz»: sin portadora el
 * seguidor se centra en cualquier cosa, y un polo estrecho resuena. El
 * borde de minuto no llego a salir, pero solo porque marca_minuto() exige
 * ritmo, o sea que el ultimo cerrojo estaba aguantando SOLO. Con tres
 * sigmas no se ve; con treinta semillas, si. Por eso existe la prueba 4.
 *
 * El polo esta en 200 Hz y no en 60 por esa columna, aunque 60 mida mejor
 * en la primera: el precipicio esta entre 120 y 160, y 200 queda dos
 * escalones por encima. Es la misma regla con la que se eligio el polo de
 * envolvente de sim/rwm.c.
 *
 * Y el seguidor -RWM_GIRO_A-: 0,0001 y 0,0005 empatan, 0,002 y 0,01
 * empeoran. Seguir mas deprisa es seguir tambien al ruido.
 */
#include "hora_rwm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define FS_RF   96000.0          /* donde vive el filtro de canal */
#define SUB     8                /* trozos por bloque, como k_emisoras[] */
#define BLOQUE  256              /* SDR_RX_BLOCK_SAMPLES */
#define TAM     (BLOQUE / SUB)   /* 32 muestras por trozo */
#define FS_DEC  (FS_RF / (double)TAM)   /* 3.000 Hz, lo que ve el decodificador */

static int fallos = 0;
static void comprueba(int ok, const char *que)
{
    printf("    %-58s %s\n", que, ok ? "ok" : "MAL");
    if (!ok) { fallos++; }
}

static unsigned long g_sem = 2026UL;
static double ruido(void)
{
    double a, b;
    g_sem = g_sem * 1103515245UL + 12345UL;
    a = (double)((g_sem >> 8) & 0xFFFFFF) / 16777216.0;
    g_sem = g_sem * 1103515245UL + 12345UL;
    b = (double)((g_sem >> 8) & 0xFFFFFF) / 16777216.0;
    if (a < 1e-12) { a = 1e-12; }
    return sqrt(-2.0 * log(a)) * cos(2.0 * M_PI * b);
}

/* Dos polos a 4 kHz en cada cuadratura: el filtro de canal de AM. */
typedef struct { double y1, y2; } polo2_t;
static double k_a;
static double polo2(polo2_t *p, double x)
{
    p->y1 += k_a * (x - p->y1);
    p->y2 += k_a * (p->y1 - p->y2);
    return p->y2;
}

static int      g_camino;        /* 0 = A (como estaba), 1 = B (filtrando) */
/* Una emisora vecina DENTRO del filtro de canal: portadora quieta, siempre
 * encendida. Ver la prueba 5. */
static double   g_vec_amp, g_vec_hz, g_vec_fase;
static double   g_sigma, g_foff;
static polo2_t  g_ci, g_cq;
static double   g_fase;
/* El acumulador del trozo: magnitudes en A, I y Q por separado en B. */
static double   g_sm, g_si, g_sq;
static int      g_k;

static void arranca(void)
{
    memset(&g_ci, 0, sizeof g_ci);
    memset(&g_cq, 0, sizeof g_cq);
    g_fase = 0.0; g_vec_fase = 0.0; g_sm = 0.0; g_si = 0.0; g_sq = 0.0; g_k = 0;
    rwm_init((float)FS_DEC);
}

/* `on` = portadora encendida, durante `ms` milisegundos. */
static void emite(int on, double ms)
{
    long n = (long)(FS_RF * ms / 1000.0 + 0.5), t;

    for (t = 0; t < n; t++) {
        double i = g_sigma * ruido();
        double q = g_sigma * ruido();

        if (on) {
            i += cos(g_fase);
            q += sin(g_fase);
        }
        if (g_vec_amp > 0.0) {
            i += g_vec_amp * cos(g_vec_fase);
            q += g_vec_amp * sin(g_vec_fase);
            g_vec_fase += 2.0 * M_PI * g_vec_hz / FS_RF;
        }
        g_fase += 2.0 * M_PI * g_foff / FS_RF;
        if (g_fase > 2.0 * M_PI) { g_fase -= 2.0 * M_PI; }

        i = polo2(&g_ci, i);
        q = polo2(&g_cq, q);

        if (g_camino == 0) { g_sm += sqrt(i * i + q * q); }
        else               { g_si += i; g_sq += q; }

        if (++g_k == TAM) {
            if (g_camino == 0) { rwm_feed((float)(g_sm / (double)TAM)); }
            else               { rwm_feed_iq((float)g_si, (float)g_sq); }
            g_sm = 0.0; g_si = 0.0; g_sq = 0.0; g_k = 0;
        }
    }
}

static void seg_1hz(int m)
{
    if (m) { emite(1, 500.0); emite(0, 500.0); }
    else   { emite(1, 100.0); emite(0, 900.0); }
}

static void seg_10hz(int m)
{
    int k;
    if (m) { emite(1, 500.0); emite(0, 500.0); }
    else   { emite(1, 40.0);  emite(0, 60.0);  }
    for (k = 0; k < 9; k++) { emite(1, 20.0); emite(0, 80.0); }
}

/* 1 si engancha el tren Y encuentra su borde de minuto Y cuenta bien. */
static int corre(int diez, int camino, double sigma, double foff, unsigned sem)
{
    rwm_info_t in;
    int s, antes = diez ? 4 : 6, luego = diez ? 10 : 20;

    g_camino = camino; g_sigma = sigma; g_foff = foff; g_sem = sem;
    arranca();
    emite(0, 500.0);
    for (s = 0; s < antes; s++) { if (diez) { seg_10hz(0); } else { seg_1hz(0); } }
    if (diez) { seg_10hz(1); } else { seg_1hz(1); }
    for (s = 0; s < luego; s++) { if (diez) { seg_10hz(0); } else { seg_1hz(0); } }
    rwm_info(&in);
    return in.marca_hay
        && in.estado == (uint8_t)(diez ? RWM_10HZ : RWM_1HZ)
        && in.segundo >= (unsigned)(luego - 2) && in.segundo <= (unsigned)(luego + 2);
}

/* El sigma mas alto con el que enganchan al menos `minimo` de `n` semillas. */
static double techo(int diez, int camino, double foff, int n, int minimo)
{
    static const double S[] = { 0.05, 0.10, 0.20, 0.30, 0.50, 0.70,
                                1.00, 1.50, 2.00, 2.50, 3.00, 3.50,
                                4.00, 5.00, 6.00, 7.00, 8.50, 10.00 };
    double t = 0.0;
    unsigned i;

    for (i = 0U; i < sizeof S / sizeof S[0]; i++) {
        int ok = 0, k;
        for (k = 1; k <= n; k++) { ok += corre(diez, camino, S[i], foff, (unsigned)k * 7919U); }
        if (ok >= minimo) { t = S[i]; } else { break; }
    }
    return t;
}

int main(void)
{
    double a1, b1, a10, b10;

    k_a = 1.0 - exp(-2.0 * M_PI * 4000.0 / FS_RF);

    printf("RWM: DETECTAR DESPUES DE FILTRAR\n");
    printf("  filtro de canal 4 kHz, bloque %d, sub %d -> %.0f Hz al decodificador\n",
           BLOQUE, SUB, FS_DEC);

    printf("\n1. los dos caminos, dial clavado (desvio 0 Hz)\n");
    a1  = techo(0, 0, 0.0, 4, 4);
    b1  = techo(0, 1, 0.0, 4, 4);
    a10 = techo(1, 0, 0.0, 4, 4);
    b10 = techo(1, 1, 0.0, 4, 4);
    printf("    tren de 1 Hz    A %.2f    B %.2f    %+.1f dB\n",
           a1, b1, 20.0 * log10((b1 > 0 ? b1 : 1e-9) / (a1 > 0 ? a1 : 1e-9)));
    printf("    tren de 10 Hz   A %.2f    B %.2f    %+.1f dB\n",
           a10, b10, 20.0 * log10((b10 > 0 ? b10 : 1e-9) / (a10 > 0 ? a10 : 1e-9)));
    comprueba(b1  >= a1,  "filtrando antes, el tren de 1 Hz no pierde");
    comprueba(b10 >= a10, "filtrando antes, el tren de 10 Hz no pierde");

    /*
     * 2. EL DESVIO DE SINTONIA, que es lo que puede tumbar esto.
     *
     * El polo complejo esta centrado en continua. Si el dial no lo esta, la
     * portadora entra por el hombro del filtro y se atenua. Lo que se mide
     * aqui es hasta donde da igual.
     */
    printf("\n2. con el dial desviado\n");
    {
        static const double k_off[] = { 0.0, 100.0, 400.0, 800.0,
                                        1000.0, 1500.0 };
        unsigned i;
        double peor = 1e9;

        for (i = 0U; i < sizeof k_off / sizeof k_off[0]; i++) {
            double ta = techo(1, 0, k_off[i], 4, 4);
            double tb = techo(1, 1, k_off[i], 4, 4);
            printf("    %+5.0f Hz ->  A %.2f   B %.2f\n", k_off[i], ta, tb);
            if (k_off[i] <= 100.0 && tb < peor) { peor = tb; }
        }
        printf("    -> hasta +/-100 Hz de desvio, B aguanta %.2f\n", peor);
        comprueba(peor >= a10,
                  "con 100 Hz de desvio B sigue sin perder contra A");
    }

    /*
     * 3. Y QUE NO SE INVENTE UN BORDE DE MINUTO. Es la unica prueba que no
     * se puede fallar: un borde falso pone el reloj mal y con cara de estar
     * bien. Se mira con ruido que tumba de sobra al decodificador.
     */
    printf("\n3. ruido solo por el camino nuevo\n");
    {
        static const double k_sig[] = { 0.50, 2.00, 10.00 };
        unsigned i;

        for (i = 0U; i < sizeof k_sig / sizeof k_sig[0]; i++) {
            rwm_info_t in;
            char que[72];

            g_camino = 1; g_sigma = k_sig[i]; g_foff = 0.0; g_sem = 99991UL;
            arranca();
            emite(0, 60000.0);
            rwm_info(&in);
            printf("    sigma %5.2f -> estado %u, marca %u, pulsos %u\n",
                   k_sig[i], in.estado, in.marca_hay, (unsigned)in.pulsos);
            snprintf(que, sizeof que,
                     "con sigma %.2f de ruido solo no inventa borde", k_sig[i]);
            comprueba(in.marca_hay == 0U, que);
        }
    }

    /*
     * 4. Y LO MISMO CON MUCHAS SEMILLAS, que es donde esto se juega.
     *
     * *** ESTA PRUEBA NACIO DE UN FALLO QUE SE METIO AQUI MISMO. *** Al
     * poner el filtro que se centra solo, con ruido puro se centraba en
     * cualquier cosa y un polo estrecho resuena: el decodificador declaraba
     * «tren de 10 Hz» sesenta segundos seguidos de ruido. El borde de
     * minuto no llego a salir, pero solo porque marca_minuto() exige ritmo,
     * o sea que el ultimo cerrojo estaba aguantando solo. Tres sigmas no
     * bastan para ver eso con confianza: hacen falta muchas tiradas.
     */
    printf("\n4. treinta minutos de ruido, semilla a semilla\n");
    {
        unsigned k, trenes = 0U, bordes = 0U;

        for (k = 1U; k <= 30U; k++) {
            rwm_info_t in;

            g_camino = 1; g_sigma = 1.0; g_foff = 0.0; g_sem = k * 15485863U;
            arranca();
            emite(0, 60000.0);
            rwm_info(&in);
            if (in.marca_hay) { bordes++; }
            if (in.estado == (uint8_t)RWM_1HZ
                || in.estado == (uint8_t)RWM_10HZ) { trenes++; }
        }
        printf("    30 minutos de ruido -> %u trenes, %u bordes\n",
               trenes, bordes);
        comprueba(bordes == 0U, "ni un borde de minuto en 30 min de ruido");
        comprueba(trenes == 0U, "ni un tren declarado en 30 min de ruido");
    }

    /*
     * 5. UNA EMISORA VECINA DENTRO DEL FILTRO DE CANAL.
     *
     * Levantado por el usuario que reporto RWM: en AM de banda ancha entra
     * la emisora de al lado. Y aqui no es un problema de "ruido": el filtro
     * que sigue a la portadora se centra en LO QUE MAS SE PARECE A SI MISMO
     * de una muestra a la siguiente, y una emisora vecina con portadora
     * QUIETA esta encendida el 100% del tiempo mientras que RWM, en el tren
     * lento, lo esta el 10%. O sea que una vecina MAS DEBIL puede pesar mas
     * en el acumulador que la buena.
     *
     * Se mide con la vecina a +1.500 Hz -dentro de los 4 kHz del filtro de
     * canal de AM- y amplitudes desde la decima parte de RWM hasta el doble.
     */
    printf("\n5. con una emisora vecina a +1.500 Hz dentro del canal\n");
    {
        static const double k_amp[] = { 0.0, 0.1, 0.3, 0.5, 1.0, 2.0 };
        unsigned i;
        double tope = -1.0;

        g_vec_hz = 1500.0;
        for (i = 0U; i < sizeof k_amp / sizeof k_amp[0]; i++) {
            int ok = 0, k;

            g_vec_amp = k_amp[i];
            for (k = 1; k <= 4; k++) {
                ok += corre(0, 1, 0.20, 0.0, (unsigned)k * 7919U);
            }
            printf("    vecina x%.1f de RWM -> engancha %d de 4\n",
                   k_amp[i], ok);
            if (ok == 4) { tope = k_amp[i]; }
        }
        g_vec_amp = 0.0;
        printf("    -> aguanta una vecina de hasta x%.1f\n", tope);
        comprueba(tope >= 0.3, "aguanta una vecina del 30% de RWM");
    }

    printf("\n  %s (%d fallos)\n",
           fallos ? "HAY FALLOS" : "TODO CORRECTO", fallos);
    return fallos ? 1 : 0;
}
