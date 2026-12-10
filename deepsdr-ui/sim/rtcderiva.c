/*
 * ======================================================================
 * LA DERIVA DEL CRISTAL DEL RELOJ - 18/11/2026
 * ======================================================================
 *
 * Mide User/rtc_deriva.c, que es el mismo fichero que se compila para el
 * GD32. Lo que se comprueba aqui:
 *
 *   1. que de dos puestas en hora separadas un dia salga la deriva buena;
 *   2. que la deriva se ACUMULE y no se sustituya, que es lo que hace que
 *      la calibracion converja en vez de oscilar;
 *   3. que una medida tomada demasiado pronto no se use;
 *   4. que una medida absurda -alguien puso mal la hora- no se cuele;
 *   5. que la traduccion a los campos del registro no pierda el signo,
 *      que es donde un error multiplica la deriva por dos en vez de
 *      quitarla;
 *   6. y que una simulacion de varios dias CONVERJA de verdad.
 */
#include "rtc_deriva.h"
#include <stdio.h>
#include <stdlib.h>

static int fallos = 0;
static void di(const char *que, int bien)
{
    printf("    %-58s %s\n", que, bien ? "ok" : "MAL");
    if (!bien) { fallos++; }
}

#define DIA 86400UL

int main(void)
{
    printf("LA DERIVA DEL CRISTAL DEL RELOJ\n");

    /* ---- 1. la medida basica ------------------------------------- */
    printf("\n1. tres dias, poniendo el reloj en hora cada dia\n");
    {
        rtc_deriva_r_t r;
        int d;

        rtc_deriva_borra();
        r = rtc_deriva_ancla(1000000UL, 0);
        di("el primer anclaje no mide nada", r == RTC_DERIVA_PRIMERA);

        /* 2.592 ms al dia son 30,00 ppm clavados. */
        for (d = 1; d <= 3; d++) {
            r = rtc_deriva_ancla(1000000UL + (uint32_t)d * DIA, 2592);
            printf("    dia %d: sumado %lu s -> %s\n", d,
                   (unsigned long)rtc_deriva_sumado_s(),
                   (r == RTC_DERIVA_OK) ? "MEDIDO" : "aun no");
        }
        printf("    deriva %ld,%02ld ppm  (%ld,%02ld s/dia)\n",
               (long)(rtc_deriva_x100() / 100), (long)labs(rtc_deriva_x100() % 100),
               (long)(rtc_deriva_sdia_x100() / 100),
               (long)labs(rtc_deriva_sdia_x100() % 100));
        di("al tercer dia ya mide", r == RTC_DERIVA_OK);
        di("salen 30,00 ppm", rtc_deriva_x100() == 3000);
        di("y eso son 2,59 s/dia", rtc_deriva_sdia_x100() == 259);
        di("y la suma se vacia para la siguiente", rtc_deriva_sumado_s() == 0U);
    }

    /*
     * ---- 2. LO QUE HACE QUE ESTO SIRVA DE VERDAD -------------------
     *
     * Poner el reloj en hora BORRA el error, asi que midiendo un solo
     * intervalo, quien aplique RWM dos veces al dia no acumularia nunca
     * un intervalo largo y la radio no aprenderia nada: cuanto mejor
     * cuida su reloj, menos sabria la radio. Al reves de lo que tiene
     * que ser.
     *
     * Sumando error Y tiempo de cada tramo, seis correcciones de medio
     * dia tienen que dar exactamente lo mismo que tres de un dia.
     */
    printf("\n2. seis correcciones de MEDIO dia dan lo mismo\n");
    {
        int k;
        rtc_deriva_r_t r = RTC_DERIVA_PRIMERA;

        rtc_deriva_borra();
        rtc_deriva_ancla(1000000UL, 0);
        for (k = 1; k <= 6; k++) {
            r = rtc_deriva_ancla(1000000UL + (uint32_t)k * (DIA / 2UL), 1296);
        }
        printf("    deriva %ld,%02ld ppm\n",
               (long)(rtc_deriva_x100() / 100), (long)labs(rtc_deriva_x100() % 100));
        di("tambien salen 30,00 ppm", rtc_deriva_x100() == 3000);
        di("y la ultima es la que la cierra", r == RTC_DERIVA_OK);
    }

    /* ---- 3. todavia no hay bastante ------------------------------- */
    printf("\n3. mientras no hay bastante tiempo, no toca la deriva\n");
    {
        rtc_deriva_r_t r;

        rtc_deriva_borra();
        rtc_deriva_ancla(1000000UL, 0);
        r = rtc_deriva_ancla(1000000UL + DIA, 2592);
        di("lo dice", r == RTC_DERIVA_PRONTO);
        di("no toca la deriva", rtc_deriva_x100() == 0);
        di("pero guarda el tramo", rtc_deriva_sumado_s() == DIA);
    }

    /* ---- 4. un tramo absurdo no envenena la suma ------------------ */
    printf("\n4. alguien arregla una hora mal puesta\n");
    {
        rtc_deriva_r_t r;
        uint32_t sumado;

        sumado = rtc_deriva_sumado_s();
        r = rtc_deriva_ancla(1000000UL + 2UL * DIA, 3600000);
        di("lo descarta por raro", r == RTC_DERIVA_RARA);
        di("y NO lo mete en la suma", rtc_deriva_sumado_s() == sumado);
        /* Y la radio sigue aprendiendo: el tramo siguiente entra normal. */
        r = rtc_deriva_ancla(1000000UL + 4UL * DIA, 5184);
        di("el tramo siguiente entra como si nada",
           r == RTC_DERIVA_OK || rtc_deriva_sumado_s() > sumado);
    }

    /* ---- 5. el registro ------------------------------------------ */
    printf("\n5. la traduccion a los campos del registro\n");
    {
        uint16_t cmsk; uint8_t mas;

        di("0 ppm -> no quita ni añade",
           rtc_deriva_registro(0, &cmsk, &mas) && cmsk == 0U && mas == 0U);

        /* +30 ppm: el reloj adelanta, hay que QUITAR 31 pulsos
         * (30 / 0,95367 = 31,46). */
        rtc_deriva_registro(3000, &cmsk, &mas);
        printf("    +30,00 ppm -> quita %u pulsos, mas=%u\n", cmsk, mas);
        di("adelantar se corrige QUITANDO pulsos", mas == 0U && cmsk == 31U);

        /* -30 ppm: atrasa, hay que añadir. */
        rtc_deriva_registro(-3000, &cmsk, &mas);
        printf("    -30,00 ppm -> mas=%u y quita %u (512-31)\n", mas, cmsk);
        di("atrasar se corrige AÑADIENDO", mas == 1U && cmsk == 481U);

        di("fuera del alcance del periferico dice que no",
           rtc_deriva_registro(60000, &cmsk, &mas) == 0U);

        /*
         * Y QUE EL VIAJE DE IDA Y VUELTA NO PIERDA NADA. Se recorre todo
         * el alcance y se comprueba que lo que el registro corregiria se
         * parece a lo pedido dentro de medio pulso. Un signo cambiado
         * aqui no se ve mirando dos casos: se ve barriendo.
         */
        {
            int32_t p, peor = 0;

            for (p = -RTC_DERIVA_REG_X100; p <= RTC_DERIVA_REG_X100; p += 7) {
                long vuelta, err;

                if (!rtc_deriva_registro(p, &cmsk, &mas)) { continue; }
                /* (512*mas - cmsk) * 1e6 / 2^20, en centesimas de ppm */
                vuelta = ((long)(512L * (long)mas - (long)cmsk) * 100000000L)
                         / 1048576L;
                /* el registro corrige al REVES de la deriva */
                err = labs(-vuelta - (long)p);
                if (err > peor) { peor = err; }
            }
            printf("    barrido completo: el peor error son %ld centesimas\n",
                   (long)peor);
            di("ida y vuelta dentro de medio pulso (48 centesimas)",
               peor <= 48);
        }
    }

    /* ---- 6. que converja DE VERDAD ------------------------------ */
    printf("\n6. quince dias de un cristal que adelanta 37,5 ppm\n");
    {
        /*
         * *** Y AQUI LA CORRECCION PASA POR EL REGISTRO, QUE ES LO QUE
         * PASA EN LA RADIO. *** La primera version de esta prueba
         * aplicaba la deriva guardada tal cual y convergia en un dia, que
         * es una mentira comoda: el periferico corrige en pasos de 0,95
         * ppm, asi que SIEMPRE sobra un resto. Lo que hay que saber no es
         * si converge en el mundo ideal, sino si ese resto se queda
         * quieto o se va sumando.
         *
         * Y ademas la medida no es exacta: quien pone la hora acierta a
         * una decima si es RWM y a medio segundo si es a dedo. Aqui se le
         * mete un error alternante de +/-100 ms, que es lo que haria una
         * fuente buena.
         */
        const double real = 37.5;
        uint32_t t = 2000000UL;
        int d;
        long peor_sdia = 0;

        rtc_deriva_borra();
        rtc_deriva_ancla(t, 0);
        for (d = 1; d <= 15; d++) {
            uint16_t cmsk; uint8_t mas;
            double puesto = 0.0;
            double sobra;
            int32_t err_ms;
            long sd;

            /* Lo que el periferico esta corrigiendo DE VERDAD. */
            if (rtc_deriva_registro(rtc_deriva_x100(), &cmsk, &mas)) {
                puesto = -((double)(512L * (long)mas - (long)cmsk)
                           * 1000000.0) / 1048576.0;
            }
            sobra = real - puesto;
            err_ms = (int32_t)(sobra * 0.0864 * 1000.0 + 0.5);
            err_ms += (d & 1) ? 100 : -100;      /* la fuente no es exacta */

            t += DIA;
            rtc_deriva_ancla(t, err_ms);

            sd = labs((long)(sobra * 86.4));     /* ms/dia que sobran */
            if (d >= 5 && sd > peor_sdia) { peor_sdia = sd; }
            if (d <= 5 || d == 15) {
                printf("    dia %2d: el periferico corrige %6.2f ppm,"
                       " sobran %4ld ms/dia\n", d, puesto, sd);
            }
        }
        printf("    -> del dia 5 en adelante nunca sobran mas de %ld ms al dia\n",
               peor_sdia);
        /*
         * 150 ms y no 10: el error de la propia medida son los +/-100 ms
         * que se le meten arriba, y un lazo no puede corregir mejor de lo
         * que mide. Lo que esta prueba sujeta no es la perfeccion, es que
         * el resto SE QUEDE QUIETO en el orden de la medida en vez de
         * irse sumando - que es como se porta mal un lazo de este tipo.
         *
         * El numero que importa esta arriba: de 3.240 ms al dia el primer
         * dia a 26 el dia quince. Eso son 3,2 segundos diarios contra
         * tres centesimas.
         */
        di("del dia 5 en adelante se queda dentro de 150 ms al dia",
           peor_sdia <= 150);
    }

    printf("\n  %s (%d fallos)\n",
           fallos ? "HAY FALLOS" : "TODO CORRECTO", fallos);
    return fallos ? 1 : 0;
}
