/*
 * LA VISTA DEL ESPECTRO EN MUESTRA REAL: QUE EL BIN SEA EL HERCIO.
 *
 * Con el oscilador parado lo que se digitaliza es una señal REAL, y el
 * espectro de una señal real es simetrico: la mitad de los bins es la
 * copia espejo de la otra. La ventana que se pinta se recorta a la mitad
 * util y, con el zoom, a un trozo de esa mitad centrado en el dial.
 *
 * Lo que puede salir mal ahi no es sutil: que el bin donde esta el dial se
 * quede FUERA de la ventana que se pinta, o que la regla de frecuencias
 * diga un numero y el bin de debajo tenga otro. Las dos cosas se ven en la
 * radio como "esto no sintoniza donde dice", y las dos se miden aqui.
 *
 * LO QUE SE MIDE, para cada tamaño de transformada -64, 128, 256 y 512- y
 * cada zoom -1x, 2x, 4x y 8x-, con el dial recorriendo HERCIO A HERCIO todo
 * el margen de VLF y un poco mas:
 *
 *   1. que la ventana cabe: empieza en n/2 o mas arriba -o sea que NUNCA
 *      enseña un bin de la copia espejo- y acaba dentro de la
 *      transformada;
 *   2. que el bin del dial esta DENTRO de la ventana que se pinta, en 1x,
 *      con zoom, y pegado a los dos bordes;
 *   3. que ese bin lleva el hercio del dial: la diferencia no pasa de medio
 *      bin -mas un hercio de redondeo entero-;
 *   4. que el centro que se le da a la regla de frecuencias es el centro de
 *      verdad de la ventana, no una formula paralela;
 *   5. y la vuelta completa POR LA PANTALLA: el dial baja a bin, el bin a
 *      columna de los 756 pixeles de la traza, la columna otra vez a bin, y
 *      ese bin tiene que volver a llevar el hercio del dial. Esto es lo que
 *      de verdad pasa cuando se toca el espectro con el dedo.
 *
 * Y el caso de 1x comprobado aparte, porque es el unico que coincide con
 * como lo resuelve la version ajena: primer bin n/2, n/2 bins.
 */
#include "vlf.h"
#include <stdio.h>
#include <stdlib.h>

/* El ancho de la traza del espectro en esta radio. Lo dice el comentario de
 * fft.h al contar cuantas columnas hay por bin. */
#define COLUMNAS 756U

static long f_cabe, f_dentro, f_hercio, f_centro, f_pantalla, f_1x, f_mono;
static unsigned long casos;

static void caso(uint32_t n, uint32_t zoom, uint32_t dial)
{
    uint32_t primero = vlf_vista_primero(n, zoom, dial);
    uint32_t cuantos = vlf_vista_cuantos(n, zoom);
    uint32_t centro  = vlf_vista_centro_hz(n, zoom, dial);
    uint32_t bin     = vlf_hz_bin(n, dial);
    uint32_t hz      = vlf_bin_hz(n, bin);
    uint32_t medio   = (VLF_TASA_HZ / n) / 2U + 1U;  /* medio bin, con holgura de 1 Hz */
    /*
     * Las pruebas 2, 3 y 5 se piden SOLO donde el dial puede estar de
     * verdad. Por encima de VLF_MAX_HZ el dial no llega -lo impide la
     * regla, y eso lo mide sim/vlf_regla.c-, y el ultimo bin de la
     * transformada esta un bin por debajo de Fs/2, asi que pedir alli que
     * un bin lleve el hercio exacto seria medir un caso que no existe.
     */
    uint8_t sintonizable = (uint8_t)(dial <= VLF_MAX_HZ);
    long dif;

    casos++;

    /* 1. la ventana cabe y no toca la copia espejo */
    if (primero < n / 2U || primero + cuantos > n || cuantos == 0U) {
        if (f_cabe < 5) {
            printf("    cabe: n=%u zoom=%u dial=%u -> primero=%u cuantos=%u\n",
                   n, zoom, dial, primero, cuantos);
        }
        f_cabe++;
    }

    /* 2. el bin del dial se ve */
    if (sintonizable && (bin < primero || bin >= primero + cuantos)) {
        if (f_dentro < 5) {
            printf("    fuera: n=%u zoom=%u dial=%u -> bin=%u, ventana %u..%u\n",
                   n, zoom, dial, bin, primero, primero + cuantos - 1U);
        }
        f_dentro++;
    }

    /* 3. ese bin lleva el hercio del dial */
    dif = (long)hz - (long)dial;
    if (dif < 0) { dif = -dif; }
    if (sintonizable && (uint32_t)dif > medio) {
        if (f_hercio < 5) {
            printf("    hercio: n=%u dial=%u -> bin=%u = %u Hz (%ld de diferencia,"
                   " tope %u)\n", n, dial, bin, hz, dif, medio);
        }
        f_hercio++;
    }

    /* 4. el centro es el centro de verdad */
    if (centro != vlf_bin_hz(n, primero + cuantos / 2U)) {
        if (f_centro < 5) { printf("    centro: n=%u zoom=%u dial=%u\n", n, zoom, dial); }
        f_centro++;
    }

    /*
     * 5. la vuelta por la pantalla: bin -> columna -> bin -> hercios.
     *
     * CADA BIN OCUPA UNA FRANJA DE COLUMNAS, no una columna. Con 512 bins
     * y 756 pixeles son casi tres columnas por bin, asi que "la columna del
     * bin" es la de EN MEDIO de su franja -de ahi el medio ancho de franja
     * que se suma- y no la primera. Al volver, la columna cae en el bin que
     * la pantalla pinta ahi, que es la cuenta directa. Con la primera
     * columna de la franja la vuelta se queda un bin corta por el redondeo
     * entero, y eso en la radio es tocar una emisora y sintonizar la de al
     * lado.
     */
    {
        uint32_t col  = (((bin - primero) * COLUMNAS) + COLUMNAS / 2U) / cuantos;
        uint32_t otro = primero + ((col * cuantos) / COLUMNAS);
        uint32_t hz2  = vlf_bin_hz(n, otro);
        long d2 = (long)hz2 - (long)dial;

        if (d2 < 0) { d2 = -d2; }
        if (sintonizable && (col >= COLUMNAS || (uint32_t)d2 > medio)) {
            if (f_pantalla < 5) {
                printf("    pantalla: n=%u zoom=%u dial=%u -> bin=%u col=%u"
                       " vuelve a bin=%u = %u Hz\n",
                       n, zoom, dial, bin, col, otro, hz2);
            }
            f_pantalla++;
        }
    }

    /* y el caso de 1x, que es el que coincide con la version ajena */
    if (zoom == 1U && (primero != n / 2U || cuantos != n / 2U)) {
        if (f_1x < 5) {
            printf("    1x: n=%u -> primero=%u cuantos=%u, esperado %u y %u\n",
                   n, primero, cuantos, n / 2U, n / 2U);
        }
        f_1x++;
    }
}

int main(void)
{
    static const uint32_t TAM[4]  = { 64U, 128U, 256U, 512U };
    static const uint32_t ZOOM[4] = { 1U, 2U, 4U, 8U };
    int fallos;
    unsigned t, z;
    uint32_t dial;

    printf("\nLA VISTA DEL ESPECTRO CON MUESTRA REAL\n");
    printf("--------------------------------------\n");
    printf("  la mitad de los bins es espejo y no se enseña; con el zoom se\n");
    printf("  recorta un trozo de la mitad util, centrado en el dial.\n\n");

    /* la monotonia de las dos conversiones, antes que nada */
    for (t = 0; t < 4; t++) {
        uint32_t n = TAM[t];
        uint32_t b, ant = 0U;

        for (b = n / 2U; b < n; b++) {
            uint32_t h = vlf_bin_hz(n, b);
            if (b > n / 2U && h <= ant) { f_mono++; }
            /* y la vuelta exacta: de bin a hercios y otra vez a bin */
            if (vlf_hz_bin(n, h) != b) { f_mono++; }
            ant = h;
        }
    }

    for (t = 0; t < 4; t++) {
        for (z = 0; z < 4; z++) {
            /* todo el margen de VLF hercio a hercio, y un poco por fuera
             * para ver los dos bordes de la transformada */
            for (dial = 0U; dial <= 48000U; dial++) {
                caso(TAM[t], ZOOM[z], dial);
            }
        }
    }

    printf("  %lu casos mirados (tamaño x zoom x dial)\n\n", casos);

    printf("  1. la ventana cabe y no toca el espejo  %s",
           f_cabe == 0 ? "todas   ok\n" : "");
    if (f_cabe) { printf("%ld FALLOS   MAL\n", f_cabe); }
    printf("  2. el bin del dial se ve                %s",
           f_dentro == 0 ? "todas   ok\n" : "");
    if (f_dentro) { printf("%ld FALLOS   MAL\n", f_dentro); }
    printf("  3. ese bin lleva el hercio del dial     %s",
           f_hercio == 0 ? "todas   ok\n" : "");
    if (f_hercio) { printf("%ld FALLOS   MAL\n", f_hercio); }
    printf("  4. el centro de la regla es el de verdad%s",
           f_centro == 0 ? " todas  ok\n" : "");
    if (f_centro) { printf("%ld FALLOS   MAL\n", f_centro); }
    printf("  5. ida y vuelta por los %u pixeles     %s", COLUMNAS,
           f_pantalla == 0 ? "todas   ok\n" : "");
    if (f_pantalla) { printf("%ld FALLOS   MAL\n", f_pantalla); }
    printf("  6. en 1x, primer bin n/2 y n/2 bins     %s",
           f_1x == 0 ? "todas   ok\n" : "");
    if (f_1x) { printf("%ld FALLOS   MAL\n", f_1x); }
    printf("  7. bin y hercio, ida y vuelta exacta    %s",
           f_mono == 0 ? "todas   ok\n" : "");
    if (f_mono) { printf("%ld FALLOS   MAL\n", f_mono); }

    printf("\n  La ventana con 512 bins, en los dos bordes y en medio:\n");
    printf("      zoom     dial   primero  cuantos   centro   tramo\n");
    {
        static const uint32_t D[3] = { 10000U, 25000U, 43000U };
        unsigned i;

        for (z = 0; z < 4; z++) {
            for (i = 0; i < 3; i++) {
                printf("      %2ux   %7u   %7u  %7u  %7u   %6u Hz\n",
                       ZOOM[z], D[i],
                       vlf_vista_primero(512U, ZOOM[z], D[i]),
                       vlf_vista_cuantos(512U, ZOOM[z]),
                       vlf_vista_centro_hz(512U, ZOOM[z], D[i]),
                       vlf_vista_span_hz(512U, ZOOM[z]));
            }
        }
    }
    printf("\n  Con 512 bins a 96 kHz el bin son 187,5 Hz, y el recorte NO lo\n");
    printf("  mejora: reparte los mismos bins sobre las mismas columnas.\n");

    fallos = (f_cabe != 0) + (f_dentro != 0) + (f_hercio != 0)
           + (f_centro != 0) + (f_pantalla != 0) + (f_1x != 0) + (f_mono != 0);
    printf("\n%s (%d fallos)\n", fallos ? "HAY FALLOS" : "TODO CORRECTO", fallos);
    return fallos ? 1 : 0;
}
