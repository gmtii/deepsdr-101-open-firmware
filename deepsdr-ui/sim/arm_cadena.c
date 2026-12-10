/*
 * LA CADENA DEL ARMONICO, DE PUNTA A PUNTA Y CON LOS NUMEROS DE VERDAD.
 *
 * POR QUE EXISTE - 06/12/2026.
 *
 * El usuario no oye un repetidor de 70 cm que su walkie recibe a -93 dBm
 * con la misma antena, y que OTRO FIRMWARE DE LA MISMA PLACA recibe sin
 * problemas. O sea que no es hardware: es el camino que he escrito yo.
 *
 * Esta tarde he dado por buenas tres cosas razonando y las tres estaban
 * mal. Asi que esto no razona: mete un tono en 439,250 MHz en un modelo
 * del mezclador -el mismo de sim/qsd_armonico.c, interruptores con una
 * cuadrada y los dos osciladores a 90 grados- y MIDE donde sale.
 *
 * La pregunta es una sola: con el oscilador donde lo pone arm_rx_lo() y
 * con la vuelta de la I/Q que pone main.c, ¿la señal acaba en +24 kHz,
 * que es donde el demodulador la busca, o en -24 kHz, que es silencio?
 */
#include <stdio.h>
#include <math.h>
#include <stdint.h>

#include "armonico.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Muestras por periodo del oscilador. Ocho bastan: lo que se mide son
 * productos cerca de continua, no la forma de la cuadrada. */
#define SOBRE 8

static double cuadrada(double fase, double ciclo)
{
    double t = fase - floor(fase);
    return (t < ciclo) ? 1.0 : -1.0;
}

/*
 * Mete un tono en `f_tono` periodos del oscilador y devuelve la potencia
 * que sale en +delta y en -delta de la banda base, con z = I + jQ.
 *
 * `swap` cambia I por Q, que es la otra forma de dar la vuelta a la banda
 * lateral: la que de verdad usa la radio es intercambiar los dos registros
 * de fase del oscilador -ms5351_armonico(), ver ms5351.h-, pero lo que se
 * mide aqui es la fisica, y las dos dan el mismo espectro espejado.
 */
static void mide(double f_tono, double delta, long nper, int swap,
                 double *p_mas, double *p_menos)
{
    const long n = nper * (long)SOBRE;
    double mr = 0.0, mi = 0.0, nr = 0.0, ni = 0.0;
    long j;

    for (j = 0; j < n; j++) {
        double t  = (double)j / (double)SOBRE;
        double x  = cos(2.0 * M_PI * f_tono * t);
        double li = cuadrada(t, 0.5);
        double lq = cuadrada(t - 0.25, 0.5);
        double zi = x * li;
        double zq = x * lq;
        double wp, cp, sp;

        if (swap) { double tmp = zi; zi = zq; zq = tmp; }
        wp = 2.0 * M_PI * delta * t;
        cp = cos(wp); sp = sin(wp);
        mr += zi * cp + zq * sp;
        mi += zq * cp - zi * sp;
        nr += zi * cp - zq * sp;
        ni += zq * cp + zi * sp;
    }
    mr /= (double)n; mi /= (double)n;
    nr /= (double)n; ni /= (double)n;
    *p_mas   = mr * mr + mi * mi;
    *p_menos = nr * nr + ni * ni;
}

static double db(double p)
{
    return (p <= 1e-30) ? -300.0 : 10.0 * log10(p);
}

int main(void)
{
    const uint32_t IF = 24000UL;
    const uint32_t DIAL = 439250000UL;
    uint32_t lo = arm_rx_lo(DIAL, IF);
    double f_tono, delta;
    long nper;
    double a_mas, a_menos, b_mas, b_menos;

    printf("\nLA CADENA DEL ARMONICO, MEDIDA\n\n");
    printf("  dial          %9u Hz\n", (unsigned)DIAL);
    printf("  intermedia    %9u Hz\n", (unsigned)IF);
    printf("  oscilador     %9u Hz   (arm_rx_lo)\n", (unsigned)lo);
    printf("  3 x oscilador %9u Hz\n", (unsigned)(lo * 3UL));
    printf("  dial - 3xLO   %9d Hz   <- donde busca el demodulador\n\n",
           (int)((int64_t)DIAL - (int64_t)lo * 3));

    /* Todo en periodos del oscilador. */
    f_tono = (double)DIAL / (double)lo;
    delta  = (double)((int64_t)DIAL - (int64_t)lo * 3) / (double)lo;
    /* Periodos suficientes para resolver delta con holgura. */
    nper = (long)(64.0 / delta);

    printf("  el tono cae en %.6f periodos del oscilador\n", f_tono);
    printf("  delta = %.3e periodos; %ld periodos de integracion\n\n",
           delta, nper);

    /*
     * Y EL FUNDAMENTAL, CON LA MISMA VARA. Es la referencia: si el
     * armonico sale del mismo lado que el, no hay nada que invertir.
     */
    {
        double f1 = 1.0 + delta;
        double c_mas, c_menos;

        mide(f1, delta, nper, 0, &c_mas, &c_menos);
        printf("  el fundamental, de referencia:  +delta %7.1f dB   "
               "-delta %7.1f dB\n\n", db(c_mas), db(c_menos));
    }

    mide(f_tono, delta, nper, 0, &a_mas, &a_menos);
    mide(f_tono, delta, nper, 1, &b_mas, &b_menos);

    printf("                      en +delta    en -delta\n");
    printf("  I/Q tal cual       %8.1f dB  %8.1f dB\n",
           db(a_mas), db(a_menos));
    printf("  I/Q cambiadas      %8.1f dB  %8.1f dB\n",
           db(b_mas), db(b_menos));

    printf("\n  El demodulador escucha en +delta. Gana: %s\n",
           (b_mas > a_mas) ? "CON la vuelta" : "SIN la vuelta");
    printf("\n");
    return 0;
}
