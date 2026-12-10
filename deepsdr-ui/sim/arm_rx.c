/*
 * RECIBIR POR EL TERCER ARMONICO: LAS CUENTAS Y EL GIRO DE LA I/Q.
 *
 * POR QUE EXISTE - 06/12/2026.
 *
 * El dial llega a 480 MHz poniendo el oscilador en un tercio y dejando
 * que mezcle su tercer armonico. Eso son dos cuentas y un giro, y las tres
 * se pueden equivocar EN SILENCIO:
 *
 *   - la division por tres: si el oscilador no queda donde toca, la radio
 *     sintoniza otra cosa y el dial no se entera;
 *   - la resta sintonia-oscilador, que SE HACE EN TRES SITIOS y arriba
 *     lleva un "por tres". El que importa es el desplazamiento del
 *     demodulador -el unico que se oye-; los otros dos son chapas. Si se
 *     escapa una chapa, la radio suena bien y miente en pantalla;
 *   - y el giro de la banda lateral. Esto es lo peor de todo, porque
 *     PROBANDO CON UNA PORTADORA NO SE VE: una portadora es simetrica.
 *     Se ve con voz, y se ve tarde.
 *
 * LO QUE ESTE BANCO NO PUEDE DECIR: si en 70 cm se oye algo, ni con cuanta
 * sensibilidad. Eso es antena, y aqui no hay. Lo que dice es que, SI entra,
 * sale por donde el dial dice y con la banda lateral del lado bueno.
 *
 * La fisica -los -9,6 dB y el lado contrario- la mide sim/qsd_armonico.c,
 * que es otro banco y es anterior a todo esto.
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "armonico.h"

static int fallos;

static void di(int bien, const char *que)
{
    printf("    %-58s %s\n", que, bien ? "bien" : "MAL ");
    if (!bien) { fallos++; }
}

/* El desplazamiento de frecuencia intermedia, el de 96 kHz. */
#define OFF 24000UL

/*
 * LO QUE HACE main.c, copiado aqui en seis lineas para poder medirlo.
 *
 * No es una copia de la logica: es la MISMA llamada -arm_rx_lo() y
 * arm_rx_n() son las de verdad, de User/armonico.c- mas la resta que
 * main.c hace en lo_efectivo_hz(). Lo unico que se reproduce es el
 * cableado, que es justo lo que no tiene banco en el firmware.
 */
/*
 * EL CENTRO EFECTIVO, que es lo que decide. Copiado de arm_centro_hz()
 * de main.c, que son dos lineas. 10/12/2026: antes aqui se preguntaba por
 * el DIAL, igual que el firmware, y por eso este banco no vio nunca la
 * franja de 24 kHz de la que habla la prueba 5.
 */
static uint32_t centro_hz(uint32_t dial, uint32_t off)
{
    return (dial > off) ? (dial - off) : dial;
}

static int32_t mezcla_hz(uint32_t dial)
{
    uint32_t lo  = arm_rx_lo(dial, OFF);
    uint32_t lef = lo * (uint32_t)arm_rx_n(centro_hz(dial, OFF));

    return (int32_t)((int64_t)dial - (int64_t)lef);
}

int main(void)
{
    printf("\nEL TERCER ARMONICO COMO VIA DE RECEPCION\n");

    printf("\n  1) por que armonico se recibe cada tramo\n");
    {
        di(arm_rx_n(centro_hz(100000UL, OFF))    == 1U, "en onda larga, por el fundamental");
        di(arm_rx_n(centro_hz(14200000UL, OFF))  == 1U, "en 20 metros, por el fundamental");
        di(arm_rx_n(centro_hz(145500000UL, OFF)) == 1U, "en 2 metros, por el fundamental");
        di(arm_rx_n(ARM_RX_FUND_MAX_HZ) == 1U,
           "justo en 180 MHz todavia el fundamental");
        di(arm_rx_n(ARM_RX_FUND_MAX_HZ + 1UL) == 3U,
           "un hercio mas arriba, ya el tercero");
        di(arm_rx_n(centro_hz(433500000UL, OFF)) == 3U, "en 70 cm, por el tercero");
        di(arm_rx_n(centro_hz(480000000UL, OFF)) == 3U, "y en el tope del dial tambien");
    }

    printf("\n  2) donde queda el oscilador\n");
    {
        /* Abajo es la resta de siempre. */
        di(arm_rx_lo(14200000UL, OFF) == 14176000UL,
           "en 20 metros, la sintonia menos la intermedia");
        /*
         * Arriba, esa misma resta entre tres. 433,500 MHz - 24 kHz son
         * 433.476.000, que entre tres son 144.492.000 justos.
         */
        di(arm_rx_lo(433500000UL, OFF) == 144492000UL,
           "en 433,500 el oscilador se va a 144,492");
        /* Y eso cae DENTRO de donde el oscilador llega en cuadratura. */
        di(arm_rx_lo(480000000UL, OFF) < 180000000UL,
           "ni en el tope del dial se sale de donde el oscilador llega");
    }

    printf("\n  3) lo que acaba oyendo el demodulador\n");
    {
        /*
         * ESTA ES LA PRUEBA QUE IMPORTA. El demodulador espera la señal a
         * OFF hercios del centro; si la cuenta del "por tres" se cae, esto
         * da cualquier otra cosa y el filtro de canal se la come.
         */
        di(mezcla_hz(14200000UL) == (int32_t)OFF,
           "en 20 metros cae en la intermedia de siempre");
        di(mezcla_hz(433500000UL) == (int32_t)OFF,
           "y en 70 cm, en la misma, con el oscilador en un tercio");

        /*
         * Y QUE EL RESTO DE LA DIVISION NO SE DESMADRE. Un hercio de mas
         * en el oscilador son TRES en la intermedia, asi que el error
         * maximo es de dos hercios. El filtro de canal mas estrecho de
         * esta radio -el de CW- son cientos.
         */
        {
            uint32_t f;
            int32_t peor = 0;

            for (f = 420000000UL; f <= 480000000UL; f += 1234UL) {
                int32_t d = mezcla_hz(f) - (int32_t)OFF;

                if (d < 0) { d = -d; }
                if (d > peor) { peor = d; }
            }
            printf("    el peor resto de la division en todo 70 cm: %d Hz\n",
                   (int)peor);
            di(peor <= 2, "y no pasa de dos hercios en toda la banda");
        }
    }

    printf("\n  4) el giro de la banda lateral\n");
    {
        /*
         * Aqui no se puede llamar a ms5351_armonico() -eso es firmware
         * con un bus I2C detras-, asi que lo que se comprueba es la
         * REGLA: el giro va con el armonico y con nada mas. main.c
         * escribe exactamente esto, en la misma funcion que recorta el
         * dial, y lo que hace el chip con ello -intercambiar los dos
         * registros de fase- esta en ms5351.h.
         */
        di((arm_rx_n(centro_hz(14200000UL, OFF))  != 1U) == 0, "abajo, la I/Q no se toca");
        di((arm_rx_n(centro_hz(145500000UL, OFF)) != 1U) == 0, "en 2 metros tampoco");
        di((arm_rx_n(centro_hz(433500000UL, OFF)) != 1U) == 1, "en 70 cm se da la vuelta");
        /*
         * Y LA OTRA MITAD, que es la que se olvida: al VOLVER abajo hay
         * que deshacerlo. Si el giro se pusiera al entrar y no se quitara
         * al salir, bajar de 70 cm a 20 metros dejaria toda la onda corta
         * con la banda lateral del reves hasta reiniciar.
         */
        di((arm_rx_n(centro_hz(433500000UL, OFF)) != 1U) == 1
           && (arm_rx_n(centro_hz(14200000UL, OFF)) != 1U) == 0,
           "y al bajar se deshace, que es la mitad que se olvida");
    }

    printf("\n  5) los bordes\n");
    {
        di(arm_rx_lo(0UL, OFF) == 0UL,
           "con el dial a cero no se resta por debajo de cero");
        di(arm_rx_lo(OFF, OFF) == 0UL, "ni justo en la intermedia");
        di(arm_rx_lo(OFF - 1UL, OFF) == 0UL, "ni un hercio por debajo");
    }

    /*
     * ==================================================================
     * *** LA FRANJA DE 24 kHz, QUE ES POR LO QUE SE CAMBIO LA REGLA
     * - 10/12/2026. ***
     * ==================================================================
     *
     * Quien tiene que cruzar los 180 MHz es el mezclador, no el dial. Con
     * la regla vieja -preguntar por el dial- todo lo que esta entre
     * 180,000 y 180,024 MHz se subia al armonico para mezclar POR DEBAJO
     * de 180, o sea pagaba 9,5 dB por una frecuencia a la que el
     * oscilador llega de frente.
     *
     * Son 24 kHz, que es exactamente el desplazamiento de la intermedia.
     * En WFM, que va centrada, no hay franja: el centro ES el dial.
     */
    printf("\n  6) los 24 kHz de encima de 180 MHz\n");
    {
        const uint32_t T = (uint32_t)ARM_RX_FUND_MAX_HZ;   /* 180.000.000 */

        di(arm_rx_n(centro_hz(T + 1UL, OFF)) == 1U,
           "un hercio por encima de 180, todavia el fundamental");
        di(arm_rx_n(centro_hz(T + OFF, OFF)) == 1U,
           "y en todo lo ancho del desplazamiento, igual");
        di(arm_rx_n(centro_hz(T + OFF + 1UL, OFF)) == 3U,
           "un hercio mas y ya es el mezclador el que cruza: el tercero");

        /* En WFM no hay desplazamiento, asi que no hay franja. */
        di(arm_rx_n(centro_hz(T + 1UL, 0UL)) == 3U,
           "en WFM, que va centrada, el borde es el dial mismo");

        /*
         * Y LO QUE IMPORTA: en toda la franja el oscilador se pide SIN
         * dividir, o sea el fundamental, y la mezcla sigue cayendo donde
         * el demodulador la espera.
         */
        {
            uint32_t f;
            uint8_t  todas = 1U;

            for (f = T + 1UL; f <= T + OFF; f += 97UL) {
                if (arm_rx_lo(f, OFF) != (f - OFF)) { todas = 0U; }
                if (mezcla_hz(f) != (int32_t)OFF)   { todas = 0U; }
            }
            di(todas, "en los 24 kHz el oscilador va de frente y cuadra");
        }

        /* Y justo encima de la franja, ya dividido entre tres. */
        di(arm_rx_lo(T + OFF + 3UL, OFF) == (T + 3UL) / 3UL,
           "y pasada la franja, la misma resta entre tres");
    }

    printf("\n%s (%d fallos)\n\n",
           fallos ? "HAY FALLOS" : "TODO CORRECTO", fallos);
    return fallos ? 1 : 0;
}
