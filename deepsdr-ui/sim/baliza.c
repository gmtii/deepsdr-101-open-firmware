/*
 * LAS BALIZAS DEL NCDXF/IARU - BANCO DE PRUEBAS.
 *
 * Compila el User/baliza.c DE VERDAD, no una copia de la cuenta escrita
 * aqui. Si la cuenta de ahi cambia, esto se pone rojo; si se reescribe
 * aqui, el banco se aprueba a si mismo y no mide nada.
 *
 * QUE COMPRUEBA, Y POR QUE CADA COSA:
 *
 *  1. LAS TRES OBSERVACIONES DE UNA RADIO DE VERDAD. Son el ancla: tres
 *     instantes anotados con el reloj delante y la baliza oida. Una
 *     cuenta que encaja con el papel pero no con estas tres esta mal, por
 *     muy bien que se le vea la aritmetica. Van una a una y con su
 *     nombre, para que al fallar se sepa CUAL falla y no "las balizas".
 *
 *  2. QUE LAS CINCO FRECUENCIAS DEN CINCO BALIZAS DISTINTAS, en los 180
 *     segundos del ciclo. Es lo que hace util el sistema: cinco puntos
 *     del mundo A LA VEZ. Si dos frecuencias dieran la misma estacion, se
 *     perderia uno de los cinco y encima la pantalla diria dos veces lo
 *     mismo sin que se notara que falta algo.
 *
 *  3. QUE EN UN CICLO ENTERO CADA UNA DE LAS 18 EMITA EXACTAMENTE UNA VEZ
 *     EN CADA FRECUENCIA. Ni cero -una baliza que no sale nunca- ni dos
 *     -una que se come el turno de otra-. Es la comprobacion que caza un
 *     modulo mal puesto, que es el fallo tipico de esta clase de cuenta y
 *     el que no se ve mirando un solo instante.
 *
 *  4. QUE LA CUENTA ATRAS VAYA DE 10 A 1 Y NO SE SALGA. Un 0 o un 11 en
 *     la barra se ven en la pantalla, pero tarde y solo si uno esta
 *     mirando ese segundo. Aqui se miran los 86.400 del dia.
 *
 *  5. LOS BORDES: la medianoche, el ultimo segundo del dia y el salto de
 *     un ciclo al siguiente. El dia tiene 86.400 segundos y 86.400 es
 *     multiplo de 180, asi que el ciclo NO se parte a medianoche; eso hay
 *     que comprobarlo, porque si se partiera la baliza de las 00:00:00
 *     saltaria sin motivo.
 *
 *  6. Que una hora absurda no saque un indice fuera de la tabla, y que
 *     los accesos por indice digan "no se" en vez de leer de donde no
 *     deben.
 *
 * Y DE PASO, LA FORMA DE LOS LOCALIZADORES. No se comprueba DONDE cae
 * cada baliza -eso es un dato de la lista publicada, no una cuenta de
 * este fichero-, pero si que los seis caracteres sean un Maidenhead
 * legal: dos letras de campo A..R, dos cifras y dos letras de subcuadro
 * a..x. Un localizador mal escrito no lo rechaza nadie mas abajo: lo
 * unico que pasa es que el punto sale en otro sitio del mapa.
 */
#include "baliza.h"
#include "idioma.h"
#include <stdio.h>
#include <string.h>

static int fallos = 0;

static void pasa(const char *que, int bien)
{
    printf("    %-62s %s\n", que, bien ? "ok" : "*** MAL ***");
    if (!bien) { fallos++; }
}

/* Segundos del dia UTC. */
static uint32_t utc(unsigned h, unsigned m, unsigned s)
{
    return (uint32_t)(h * 3600U + m * 60U + s);
}

/* El nombre corto de cada frecuencia, para los mensajes. */
static const char *k_banda[BALIZA_FRECS] = {
    "14 MHz", "18 MHz", "21 MHz", "24 MHz", "28 MHz"
};

/*
 * UNA OBSERVACION: a tal hora, en tal frecuencia, se oyo a tal estacion.
 * El mensaje lleva la hora, la banda, lo que se esperaba y lo que sale,
 * que es todo lo que hace falta para entender un fallo sin abrir el
 * fichero.
 */
static void observada(unsigned h, unsigned m, unsigned s,
                      uint8_t f, const char *call)
{
    uint32_t t = utc(h, m, s);
    uint8_t  i = baliza_en(f, t);
    const char *sale = baliza_call(i);
    char q[120];

    sprintf(q, "%02u:%02u:%02u en %s -> %s (%s), se esperaba %s",
            h, m, s, k_banda[f],
            sale ? sale : "(nada)",
            baliza_pais(i) ? baliza_pais(i) : "?", call);
    pasa(q, sale != 0 && strcmp(sale, call) == 0);
}

/* Un Maidenhead de seis bien formado. */
static int loc_legal(const char *l)
{
    if (l == 0 || strlen(l) != 6U) { return 0; }
    if (l[0] < 'A' || l[0] > 'R') { return 0; }
    if (l[1] < 'A' || l[1] > 'R') { return 0; }
    if (l[2] < '0' || l[2] > '9') { return 0; }
    if (l[3] < '0' || l[3] > '9') { return 0; }
    if (l[4] < 'a' || l[4] > 'x') { return 0; }
    if (l[5] < 'a' || l[5] > 'x') { return 0; }
    return 1;
}

int main(void)
{
    uint32_t t;
    uint8_t  f, i;

    printf("BALIZAS DEL NCDXF/IARU (%u estaciones, %u frecuencias,"
           " ciclo de %u s)\n\n",
           (unsigned)BALIZA_N, (unsigned)BALIZA_FRECS,
           (unsigned)BALIZA_CICLO_S);

    /* ---------------------------------------------------------------- */
    printf("  LO QUE SE OYO EN LA RADIO\n");
    observada(17U, 53U, 13U, 0U, "OH2B");   /* Finlandia */
    observada(17U, 53U, 28U, 0U, "CS3B");   /* Madeira   */
    observada(17U, 53U, 53U, 1U, "OA4B");   /* Peru      */

    /* ---------------------------------------------------------------- */
    printf("\n  LA TABLA\n");
    {
        int locs = 0, paises = 0, calls = 0;
        uint8_t idiomas;

        for (i = 0U; i < (uint8_t)BALIZA_N; i++) {
            const char *c = baliza_call(i);
            if (c == 0 || c[0] == '\0' || strlen(c) >= BALIZA_CALL) { calls++; }
            if (!loc_legal(baliza_loc(i))) {
                locs++;
                printf("      indice %u: localizador \"%s\"\n",
                       (unsigned)i, baliza_loc(i) ? baliza_loc(i) : "(nada)");
            }
        }

        /*
         * El pais, EN LOS DOS IDIOMAS. Con IDIOMA_N a 2 esto recorre los
         * dos; con un binario de un solo idioma, IDIOMA_N es 1 y el bucle
         * da una vuelta - y sigue valiendo.
         */
        for (idiomas = 0U; idiomas < (uint8_t)IDIOMA_N; idiomas++) {
            idioma_pon(idiomas);
            for (i = 0U; i < (uint8_t)BALIZA_N; i++) {
                const char *p = baliza_pais(i);
                if (p == 0 || p[0] == '\0') { paises++; }
            }
        }
        idioma_pon(IDIOMA_ES);

        pasa("las 18 tienen indicativo y cabe en BALIZA_CALL", calls == 0);
        pasa("los 18 localizadores son Maidenhead de seis bien formados",
             locs == 0);
        pasa("las 18 tienen pais en los dos idiomas", paises == 0);

        pasa("las cinco frecuencias son las de la lista",
             baliza_frec_hz(0U) == 14100000UL &&
             baliza_frec_hz(1U) == 18110000UL &&
             baliza_frec_hz(2U) == 21150000UL &&
             baliza_frec_hz(3U) == 24930000UL &&
             baliza_frec_hz(4U) == 28200000UL);
    }

    /* ---------------------------------------------------------------- */
    printf("\n  CINCO FRECUENCIAS, CINCO BALIZAS DISTINTAS\n");
    {
        int repes = 0;
        uint32_t peor_t = 0U;

        for (t = 0U; t < 86400U; t++) {
            uint8_t v[BALIZA_FRECS];
            uint8_t a, b;
            for (f = 0U; f < (uint8_t)BALIZA_FRECS; f++) {
                v[f] = baliza_en(f, t);
            }
            for (a = 0U; a + 1U < (uint8_t)BALIZA_FRECS; a++) {
                for (b = (uint8_t)(a + 1U); b < (uint8_t)BALIZA_FRECS; b++) {
                    if (v[a] == v[b]) {
                        if (repes == 0) { peor_t = t; }
                        repes++;
                    }
                }
            }
        }
        if (repes) {
            printf("      primer choque en el segundo %u del dia\n",
                   (unsigned)peor_t);
        }
        pasa("en los 86.400 segundos del dia, nunca se repite una", repes == 0);

        /* Y el ejemplo que se puede leer: un instante cualquiera, escrito. */
        t = utc(17U, 53U, 13U);
        printf("      a las 17:53:13 (ranura %u, quedan %u s):\n",
               (unsigned)baliza_ranura(t), (unsigned)baliza_resto_seg(t));
        for (f = 0U; f < (uint8_t)BALIZA_FRECS; f++) {
            i = baliza_en(f, t);
            printf("        %-7s %-7s %-7s %s\n", k_banda[f],
                   baliza_call(i), baliza_loc(i), baliza_pais(i));
        }
    }

    /* ---------------------------------------------------------------- */
    printf("\n  UN CICLO ENTERO: CADA UNA, UNA VEZ EN CADA FRECUENCIA\n");
    {
        /*
         * Se cuenta POR SEGUNDOS y no por ranuras a proposito: asi se
         * comprueba de paso que la misma baliza se queda los diez
         * segundos enteros y no cambia a mitad de ranura. Cada casilla
         * tiene que salir exactamente 10.
         */
        int cuenta[BALIZA_FRECS][BALIZA_N];
        int malos = 0;
        uint32_t base = utc(17U, 51U, 0U);   /* un ciclo cualquiera */

        memset(cuenta, 0, sizeof cuenta);
        for (t = 0U; t < (uint32_t)BALIZA_CICLO_S; t++) {
            for (f = 0U; f < (uint8_t)BALIZA_FRECS; f++) {
                cuenta[f][baliza_en(f, base + t)]++;
            }
        }
        for (f = 0U; f < (uint8_t)BALIZA_FRECS; f++) {
            for (i = 0U; i < (uint8_t)BALIZA_N; i++) {
                if (cuenta[f][i] != (int)BALIZA_RANURA_S) {
                    malos++;
                    printf("      %s / %-7s sale %d s, tendria que salir %u\n",
                           k_banda[f], baliza_call(i), cuenta[f][i],
                           (unsigned)BALIZA_RANURA_S);
                }
            }
        }
        pasa("las 18 x 5 salen una ranura entera, ni mas ni menos", malos == 0);

        /* Y el turno es el que es: la que esta en 18 MHz es la que hace
         * diez segundos estaba en 14 MHz. */
        {
            int desfases = 0;
            for (t = 0U; t < 86400U; t++) {
                for (f = 1U; f < (uint8_t)BALIZA_FRECS; f++) {
                    uint32_t antes = t + 86400U
                                   - (uint32_t)f * (uint32_t)BALIZA_RANURA_S;
                    if (baliza_en(f, t) != baliza_en(0U, antes)) {
                        desfases++;
                    }
                }
            }
            pasa("cada frecuencia va una ranura por detras de la de arriba",
                 desfases == 0);
        }
    }

    /* ---------------------------------------------------------------- */
    printf("\n  LA CUENTA ATRAS DE LA RANURA\n");
    {
        int fuera = 0, salto = 0;
        uint8_t ant = baliza_resto_seg(0U);

        for (t = 0U; t < 86400U; t++) {
            uint8_t r = baliza_resto_seg(t);
            if (r < 1U || r > (uint8_t)BALIZA_RANURA_S) { fuera++; }
            if (t > 0U) {
                /* O baja de uno en uno, o vuelve a 10 porque entro otra
                 * ranura. Cualquier otra cosa es un salto. */
                if (!((ant > 1U && r == (uint8_t)(ant - 1U)) ||
                      (ant == 1U && r == (uint8_t)BALIZA_RANURA_S))) {
                    salto++;
                }
            }
            ant = r;
        }
        pasa("la cuenta atras se queda siempre entre 1 y 10", fuera == 0);
        pasa("baja de uno en uno y vuelve a 10 al cambiar de ranura",
             salto == 0);
        pasa("al empezar la ranura quedan los 10 enteros",
             baliza_resto_seg(utc(17U, 51U, 0U)) == 10U &&
             baliza_resto_seg(utc(17U, 51U, 10U)) == 10U);
        pasa("en el ultimo segundo de la ranura queda 1",
             baliza_resto_seg(utc(17U, 51U, 9U)) == 1U);
    }

    /* ---------------------------------------------------------------- */
    printf("\n  LOS BORDES\n");
    {
        uint32_t medianoche = utc(0U, 0U, 0U);
        uint32_t ultimo     = utc(23U, 59U, 59U);

        pasa("00:00:00 es la ranura 0 y le quedan 10 s",
             baliza_ranura(medianoche) == 0U &&
             baliza_resto_seg(medianoche) == 10U);
        pasa("00:00:00 en 14 MHz es la primera de la tabla",
             baliza_en(0U, medianoche) == 0U);
        pasa("23:59:59 es la ranura 17 y le queda 1 s",
             baliza_ranura(ultimo) == 17U &&
             baliza_resto_seg(ultimo) == 1U);
        /*
         * El dia entero son 480 ciclos justos, asi que la medianoche NO
         * parte ningun ciclo: el segundo siguiente a las 23:59:59 es el
         * primero de un ciclo nuevo y la tabla arranca por el principio.
         */
        pasa("la medianoche no parte el ciclo: 23:59:59 -> 00:00:00 encadena",
             baliza_en(0U, ultimo) == 17U &&
             baliza_en(0U, ultimo + 1U) == 0U);

        /* El salto de ciclo, dentro de una hora cualquiera. */
        pasa("el salto de ciclo: 17:53:59 es la 17 y 17:54:00 vuelve a la 0",
             baliza_ranura(utc(17U, 53U, 59U)) == 17U &&
             baliza_ranura(utc(17U, 54U, 0U)) == 0U &&
             baliza_en(0U, utc(17U, 54U, 0U)) == 0U);

        /* El ciclo empieza en los minutos multiplos de tres. */
        {
            int malos = 0;
            unsigned h, m;
            for (h = 0U; h < 24U; h++) {
                for (m = 0U; m < 60U; m++) {
                    uint8_t r = baliza_ranura(utc(h, m, 0U));
                    if (r != (uint8_t)((m % 3U) * 6U)) { malos++; }
                }
            }
            pasa("el ciclo arranca en los minutos 0, 3, 6... de cada hora",
                 malos == 0);
        }
    }

    /* ---------------------------------------------------------------- */
    printf("\n  UNA HORA ABSURDA NO SACA NADA DE LA TABLA\n");
    {
        int fuera = 0;
        static const uint32_t raros[] = {
            86400UL, 86401UL, 100000UL, 1000000UL, 0x7FFFFFFFUL, 0xFFFFFFFFUL
        };
        unsigned k;

        for (k = 0U; k < sizeof raros / sizeof raros[0]; k++) {
            if (baliza_ranura(raros[k]) >= (uint8_t)BALIZA_N) { fuera++; }
            if (baliza_resto_seg(raros[k]) < 1U ||
                baliza_resto_seg(raros[k]) > (uint8_t)BALIZA_RANURA_S) {
                fuera++;
            }
            for (f = 0U; f < (uint8_t)BALIZA_FRECS; f++) {
                if (baliza_en(f, raros[k]) >= (uint8_t)BALIZA_N) { fuera++; }
                if (baliza_call(baliza_en(f, raros[k])) == 0) { fuera++; }
            }
        }
        pasa("con un reloj sin poner en hora sigue saliendo una fila valida",
             fuera == 0);

        pasa("un indice fuera de la tabla no devuelve nada",
             baliza_call((uint8_t)BALIZA_N) == 0 &&
             baliza_pais((uint8_t)BALIZA_N) == 0 &&
             baliza_loc((uint8_t)BALIZA_N) == 0 &&
             baliza_call(255U) == 0);
        pasa("una frecuencia fuera de las cinco no devuelve una frecuencia",
             baliza_frec_hz((uint8_t)BALIZA_FRECS) == 0UL &&
             baliza_frec_hz(255U) == 0UL);
        pasa("una frecuencia fuera de las cinco se trata como la de 14 MHz",
             baliza_en((uint8_t)BALIZA_FRECS, utc(17U, 53U, 13U))
             == baliza_en(0U, utc(17U, 53U, 13U)));
    }

    /*
     * EL BOTON TIENE QUE CAMBIAR LA FRECUENCIA SIEMPRE - 10/12/2026.
     *
     * Esta es la propiedad que se le pide con la mano, no con la teoria:
     * das al boton y suena otra cosa en otra frecuencia. Lo que rota son
     * las cinco bandas, asi que:
     *
     *   - las cinco frecuencias son distintas entre si (si no, dos toques
     *     seguidos dejarian el dial donde estaba);
     *   - y en CUALQUIER instante las cinco llevan cinco balizas
     *     DISTINTAS, o sea que cada toque tambien cambia de estacion.
     *
     * Lo segundo no es evidente: sale de que el desfase entre bandas es
     * una ranura y de que dieciocho es mayor que cinco. Se comprueba en
     * las dieciocho ranuras del ciclo, no en una.
     */
    printf("\n  cada toque del boton cambia de frecuencia Y de baliza\n");
    {
        uint8_t r, a, b;
        int malas = 0;

        for (a = 0U; a < (uint8_t)BALIZA_FRECS; a++) {
            for (b = (uint8_t)(a + 1U); b < (uint8_t)BALIZA_FRECS; b++) {
                if (baliza_frec_hz(a) == baliza_frec_hz(b)) { malas++; }
            }
        }
        pasa("las cinco frecuencias son distintas", malas == 0);

        malas = 0;
        for (r = 0U; r < (uint8_t)BALIZA_N; r++) {
            uint32_t t = (uint32_t)r * (uint32_t)BALIZA_RANURA_S;

            for (a = 0U; a < (uint8_t)BALIZA_FRECS; a++) {
                for (b = (uint8_t)(a + 1U); b < (uint8_t)BALIZA_FRECS; b++) {
                    if (baliza_en(a, t) == baliza_en(b, t)) { malas++; }
                }
            }
        }
        printf("    %d coincidencias en las %d ranuras del ciclo\n",
               malas, (int)BALIZA_N);
        pasa("en cualquier ranura, las cinco bandas llevan cinco balizas "
           "distintas", malas == 0);
    }

    printf("\n  %s\n", fallos ? "HAY FALLOS" : "TODO CORRECTO (0 fallos)");
    return fallos ? 1 : 0;
}
