/*
 * LA REGLA DEL MUESTREO DIRECTO DE VLF, BARRIDA ENTERA.
 *
 * User/vlf.h decide UNA cosa: cuando la radio para el oscilador y digitaliza
 * la antena tal cual. Esa decision es tres comparaciones, y tres
 * comparaciones no hace falta razonarlas: se barren.
 *
 * LO QUE SE MIDE
 * --------------
 *   1. que vlf_directo() dice que SI exactamente en el rectangulo que tiene
 *      que decirlo -sin WFM, a 96 kHz, y con el dial entre VLF_MIN_HZ y
 *      VLF_MAX_HZ, los dos inclusive- y que no en todo lo demas;
 *   2. QUE POR ENCIMA DE VLF_MAX_HZ NO CAMBIA NADA. Esta es la importante,
 *      y es la que protege a toda la radio: por encima del techo las tres
 *      funciones tienen que ser la identidad o el cero, o sea que el camino
 *      normal no se mueve ni un hercio. Si esto se pone rojo, lo que se ha
 *      roto no es VLF: es la radio entera;
 *   3. que vlf_clamp() nunca devuelve por debajo del suelo que toca, que
 *      nunca BAJA un dial, y que no toca nada por encima del suelo;
 *   4. que vlf_fija_tasa() y vlf_directo() son coherentes: donde hay
 *      directo, la tasa esta fijada;
 *   5. y que el suelo de siempre que vlf.h repite -VLF_SUELO_HZ- sigue
 *      siendo el TUNE_MIN_HZ que main.c usa de verdad. Ese numero esta
 *      copiado en dos ficheros y los numeros copiados se separan; aqui se
 *      le saca a main.c con un sed desde local.mk y se comparan.
 *
 * EL BARRIDO: de 10 Hz a 480 MHz -el margen entero del dial de esta radio,
 * TUNE_MAX_HZ- de diez en diez hercios, por las tres tasas y con WFM y sin
 * el. Y encima, una pasada HERCIO A HERCIO de 0 a 60 kHz, que es donde
 * viven los tres bordes -10 kHz, 30 kHz y 43 kHz- y donde un error de un
 * hercio seria invisible en el barrido grueso.
 *
 * LO QUE ESTE BANCO NO DICE: si la radio OYE algo en 20 kHz. Eso no lo
 * contesta ningun barrido de numeros; hace falta una antena. Aqui solo se
 * mide que la regla dice lo que dice que dice.
 */
#include "vlf.h"
#include <stdio.h>

#ifndef TUNE_MIN_ES_NOMBRE
#define TUNE_MIN_ES_NOMBRE 0
#endif
#ifndef TUNE_MIN_DE_MAIN
#define TUNE_MIN_DE_MAIN 0UL
#endif

#define DIAL_MAX   480000000UL   /* TUNE_MAX_HZ de main.c */
#define PASO       10UL
#define FINO_MAX   60000UL

static const unsigned long TASAS[3] = { 48000UL, 96000UL, 192000UL };

static long fallos_directo;
static long fallos_arriba;
static long fallos_clamp;
static long fallos_tasa;
static unsigned long casos;

/* El SI de verdad, escrito aparte de vlf.h a proposito: si el banco llamara
 * a la misma funcion que mide, no mediria nada. */
static int debe_ser_directo(unsigned long dial, int wfm, unsigned long tasa)
{
    if (wfm) { return 0; }
    if (tasa != 96000UL) { return 0; }
    if (dial < 10000UL) { return 0; }
    if (dial > 43000UL) { return 0; }
    return 1;
}

static void mira(unsigned long dial, int wfm, unsigned long tasa)
{
    uint8_t  d = vlf_directo((uint32_t)dial, (uint8_t)wfm, (uint32_t)tasa);
    uint8_t  f = vlf_fija_tasa((uint32_t)dial, (uint8_t)wfm);
    uint32_t c = vlf_clamp((uint32_t)dial, (uint8_t)wfm, (uint32_t)tasa);
    unsigned long suelo = (!wfm && tasa == VLF_TASA_HZ) ? VLF_MIN_HZ
                                                        : VLF_SUELO_HZ;

    casos++;

    /* 1. el rectangulo */
    if ((int)d != debe_ser_directo(dial, wfm, tasa)) {
        if (fallos_directo < 5) {
            printf("    directo: dial=%lu wfm=%d tasa=%lu -> %u, esperado %d\n",
                   dial, wfm, tasa, (unsigned)d, debe_ser_directo(dial, wfm, tasa));
        }
        fallos_directo++;
    }

    /* 2. por encima del techo, NADA se mueve */
    if (dial > VLF_MAX_HZ) {
        if (d != 0U || f != 0U || c != (uint32_t)dial) {
            if (fallos_arriba < 5) {
                printf("    arriba de %lu: dial=%lu wfm=%d tasa=%lu -> "
                       "directo=%u fija=%u clamp=%lu\n",
                       (unsigned long)VLF_MAX_HZ, dial, wfm, tasa,
                       (unsigned)d, (unsigned)f, (unsigned long)c);
            }
            fallos_arriba++;
        }
    }

    /* 3. el acotado */
    if ((unsigned long)c < suelo || (unsigned long)c < dial
        || (dial >= suelo && (unsigned long)c != dial)) {
        if (fallos_clamp < 5) {
            printf("    clamp: dial=%lu wfm=%d tasa=%lu -> %lu, suelo %lu\n",
                   dial, wfm, tasa, (unsigned long)c, suelo);
        }
        fallos_clamp++;
    }

    /* 4. coherencia tasa/directo */
    if (d != 0U && f == 0U) {
        if (fallos_tasa < 5) {
            printf("    directo sin fijar la tasa: dial=%lu tasa=%lu\n",
                   dial, tasa);
        }
        fallos_tasa++;
    }
    if (f != 0U && (wfm != 0 || dial > VLF_MAX_HZ)) {
        if (fallos_tasa < 5) {
            printf("    fija la tasa donde no toca: dial=%lu wfm=%d\n",
                   dial, wfm);
        }
        fallos_tasa++;
    }
}

static void barre(unsigned long desde, unsigned long hasta, unsigned long paso)
{
    unsigned long dial;
    int t, w;

    for (dial = desde; dial <= hasta; dial += paso) {
        for (w = 0; w < 2; w++) {
            for (t = 0; t < 3; t++) { mira(dial, w, TASAS[t]); }
        }
    }
}

int main(void)
{
    int fallos;
    int mal_suelo = 0;

    printf("\nLA REGLA DEL MUESTREO DIRECTO DE VLF\n");
    printf("------------------------------------\n");
    printf("  margen directo   %lu .. %lu Hz\n",
           (unsigned long)VLF_MIN_HZ, (unsigned long)VLF_MAX_HZ);
    printf("  tasa del directo %lu Hz\n", (unsigned long)VLF_TASA_HZ);
    printf("  suelo de siempre %lu Hz\n", (unsigned long)VLF_SUELO_HZ);

    /*
     * 5. DE DONDE SACA main.c SU SUELO.
     *
     * El caso bueno es que no lo saque de ningun sitio: que ponga
     * `#define TUNE_MIN_HZ VLF_MIN_HZ` y se apoye en este fichero. Si
     * alguien vuelve a escribir un numero ahi, el sed del makefile lo
     * encuentra, llega aqui, y entonces SI hay dos copias que pueden
     * separarse: se compara contra VLF_MIN_HZ y se canta si no cuadra.
     */
#if TUNE_MIN_ES_NOMBRE
    printf("\n  5. main.c se apoya en VLF_MIN_HZ, sin copiar el numero   ok\n");
#else
    if (TUNE_MIN_DE_MAIN == 0UL) {
        printf("\n  5. TUNE_MIN_HZ de main.c      NO SE HA PODIDO LEER   MAL\n");
        mal_suelo = 1;
    } else if ((unsigned long)VLF_MIN_HZ != (unsigned long)TUNE_MIN_DE_MAIN) {
        printf("\n  5. VLF_MIN_HZ=%lu y main.c dice TUNE_MIN_HZ=%lu   MAL\n",
               (unsigned long)VLF_MIN_HZ, (unsigned long)TUNE_MIN_DE_MAIN);
        mal_suelo = 1;
    }
#endif

    printf("\n  barriendo de 10 Hz a %lu Hz de %lu en %lu, y de 0 a %lu de uno"
           " en uno...\n", DIAL_MAX, PASO, PASO, FINO_MAX);

    barre(0UL, FINO_MAX, 1UL);
    barre(10UL, DIAL_MAX, PASO);

    printf("  %lu casos mirados (dial x tasa x WFM)\n\n", casos);

    printf("  1. el rectangulo del directo            %s",
           fallos_directo == 0 ? "todas   ok\n" : "");
    if (fallos_directo) { printf("%ld FALLOS   MAL\n", fallos_directo); }

    printf("  2. por encima de %5lu Hz no cambia nada %s",
           (unsigned long)VLF_MAX_HZ,
           fallos_arriba == 0 ? "todas   ok\n" : "");
    if (fallos_arriba) { printf("%ld FALLOS   MAL\n", fallos_arriba); }

    printf("  3. el dial no se sale por abajo         %s",
           fallos_clamp == 0 ? "todas   ok\n" : "");
    if (fallos_clamp) { printf("%ld FALLOS   MAL\n", fallos_clamp); }

    printf("  4. tasa fijada donde hay directo        %s",
           fallos_tasa == 0 ? "todas   ok\n" : "");
    if (fallos_tasa) { printf("%ld FALLOS   MAL\n", fallos_tasa); }

    printf("  5. el suelo cuadra con main.c           %s",
           mal_suelo == 0 ? "ok\n" : "");

    printf("\n  Los bordes, uno a uno:\n");
    {
        static const unsigned long B[] = { 9999UL, 10000UL, 10001UL,
                                           29999UL, 30000UL, 30001UL,
                                           42999UL, 43000UL, 43001UL };
        unsigned i;

        printf("      dial     directo(96k)  fija_tasa  clamp(96k)  clamp(192k/WFM)\n");
        for (i = 0; i < sizeof(B) / sizeof(B[0]); i++) {
            printf("    %7lu   %4u          %4u       %8lu    %8lu\n", B[i],
                   (unsigned)vlf_directo((uint32_t)B[i], 0U, VLF_TASA_HZ),
                   (unsigned)vlf_fija_tasa((uint32_t)B[i], 0U),
                   (unsigned long)vlf_clamp((uint32_t)B[i], 0U, VLF_TASA_HZ),
                   (unsigned long)vlf_clamp((uint32_t)B[i], 1U, 192000UL));
        }
    }

    printf("\n  Y lo que esto NO dice: si por la antena entra algo en 20 kHz.\n");
    printf("  Eso solo lo contesta la radio con una antena puesta.\n");

    fallos = (fallos_directo != 0) + (fallos_arriba != 0)
           + (fallos_clamp != 0) + (fallos_tasa != 0) + mal_suelo;
    printf("\n%s (%d fallos)\n", fallos ? "HAY FALLOS" : "TODO CORRECTO", fallos);
    return fallos ? 1 : 0;
}
