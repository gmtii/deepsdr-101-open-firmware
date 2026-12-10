/*
 * LA MAQUINA DE LA VENTANA DE 512, EN MODO REAL Y EN MODO NORMAL.
 *
 * La ventana de 512 muestras seguidas se monta en la interrupcion del DMA
 * pegando DOS medias capturas consecutivas. Lo que puede salir mal no es la
 * copia -son dos bucles- sino la decision de CUANDO se acepta una mitad y
 * cuando se tira el par. Y esa decision vivia dentro del manejador de la
 * interrupcion, o sea fuera del alcance de cualquier banco.
 *
 * Desde el 07/12/2026 vive en sdr_rx.h como sdr_rx_par_paso(), que no toca
 * un solo registro y se compila aqui tal cual. Lo que hay debajo es lo que
 * la interrupcion hace de verdad, no una copia parecida.
 *
 * LO QUE SE MIDE
 * --------------
 *   1. TODAS las transiciones posibles, a lo bruto: los tres estados por
 *      las 32 combinaciones de banderas. Se comprueban los invariantes que
 *      la ventana tiene que cumplir SIEMPRE -no se copia sin permiso, no se
 *      salta de vacia a llena, una ventana publicada no se pisa-;
 *   2. UN MODELO DE LA VENTANA DE VERDAD, con contenido. Se le pasa una
 *      corriente de medias capturas -buenas, perdidas, marcadas como rotas,
 *      con cambio de tamaño de bloque- y cada vez que la maquina dice que
 *      la ventana esta llena se MIRA LO QUE HAY DENTRO: tiene que ser la
 *      primera mitad del instante t pegada a la segunda del instante t+1,
 *      las dos del mismo tamaño de bloque y ninguna marcada. Esto es lo que
 *      de verdad hay que garantizar: que NUNCA se entrega una ventana a
 *      medias ni una con un salto en el medio;
 *   3. los cuatro casos escritos a mano que mas importan: par bueno, par
 *      roto por la mitad, cambio de tamaño de bloque a mitad de par, y
 *      ventana llena que el lector todavia no se ha llevado;
 *   4. y que el modo de MUESTRA REAL no cambia ni una de esas decisiones:
 *      el canal real solo decide QUE se escribe en la ventana, no CUANDO.
 *      Aqui se comprueba que la maquina no sabe nada del canal, que es la
 *      unica forma de que el modo real no pueda romper el camino normal.
 *
 * LO QUE ESTE BANCO NO DICE: que el canal que se elige traiga señal. Eso
 * depende de como conduzca el mezclador con las patillas quietas, y solo
 * se puede saber con una antena puesta.
 */
#include "sdr_rx.h"
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* 1. todas las transiciones                                          */
/* ------------------------------------------------------------------ */

static long f_inv;

static void transiciones(void)
{
    uint8_t estado, que;

    for (estado = 0U; estado <= 2U; estado++) {
        for (que = 0U; que < 32U; que++) {
            uint8_t copia = 0xFFU;
            uint8_t nuevo = sdr_rx_par_paso(estado, que, &copia);
            uint8_t listo = (uint8_t)((que & (SDR_PAR_PEDIDA | SDR_PAR_MITAD
                                              | SDR_PAR_PEQUENO))
                                      == (SDR_PAR_PEDIDA | SDR_PAR_MITAD
                                          | SDR_PAR_PEQUENO));

            /* el estado que sale es uno de los tres */
            if (nuevo > SDR_PAR_LLENA) { f_inv++; }
            /* copia solo 0, 1 o 2 */
            if (copia > 2U) { f_inv++; }
            /* sin las tres banderas no se copia nada y la ventana se tira */
            if (!listo && (copia != 0U || nuevo != SDR_PAR_VACIA)) { f_inv++; }
            /* no se salta de vacia a llena */
            if (estado == SDR_PAR_VACIA && nuevo == SDR_PAR_LLENA) { f_inv++; }
            /* una ventana publicada no se pisa */
            if (estado == SDR_PAR_LLENA && listo
                && (copia != 0U || nuevo != SDR_PAR_LLENA)) { f_inv++; }
            /* se copia la segunda mitad solo para completar */
            if (copia == 2U && (nuevo != SDR_PAR_LLENA
                                || estado != SDR_PAR_MEDIA)) { f_inv++; }
            /* se copia la primera mitad solo para empezar */
            if (copia == 1U && nuevo != SDR_PAR_MEDIA) { f_inv++; }
            /* un bloque marcado como roto no entra nunca */
            if (listo && (que & SDR_PAR_ROTA) && estado != SDR_PAR_LLENA
                && (copia != 0U || nuevo != SDR_PAR_VACIA)) { f_inv++; }
        }
    }
}

/* ------------------------------------------------------------------ */
/* 2. el modelo con contenido                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    long tiempo;     /* que media captura es, en orden de llegada */
    int  segunda;    /* 0 primera mitad, 1 segunda */
    int  pequeno;    /* tamaño de bloque con el que se capturo */
} trozo_t;

static long f_cont, f_medias, entregadas;

static void corriente(unsigned semilla, int pasos)
{
    uint8_t estado = SDR_PAR_VACIA;
    trozo_t ventana[2];
    int lleno[2] = { 0, 0 };
    unsigned r = semilla * 1103515245U + 12345U;
    long t;
    long llegada = -1;   /* que media captura es, en orden de llegada */
    int esperando = 0;   /* 0 toca primera mitad, 1 toca segunda */
    int pequeno = 1;

    memset(ventana, 0, sizeof(ventana));

    for (t = 0; t < pasos; t++) {
        uint8_t que = 0U;
        uint8_t copia = 0U;
        int rota, hay, pedida;

        r = r * 1103515245U + 12345U;

        /* a veces se pierde una media captura: el bucle llego tarde */
        hay = ((r >> 17) & 7U) != 0U;
        rota = ((r >> 20) & 15U) == 0U;
        pedida = ((r >> 23) & 31U) != 0U;
        if (((r >> 27) & 63U) == 0U) { pequeno = !pequeno; }

        if (pedida)  { que |= SDR_PAR_PEDIDA; }
        if (hay)     { que |= SDR_PAR_MITAD; }
        if (pequeno) { que |= SDR_PAR_PEQUENO; }
        if (rota)    { que |= SDR_PAR_ROTA; }
        if (hay && esperando) { que |= SDR_PAR_SEGUNDA; }
        /*
         * Las medias capturas LLEGAN ALTERNADAS pase lo que pase, y no es
         * una simplificacion del modelo: cada entrada de la interrupcion
         * entrega una u otra, y con las dos banderas puestas entrega la
         * SEGUNDA, asi que la siguiente entrada vuelve a ser la primera.
         * Por eso el reloj del modelo es el numero de llegada y no el paso
         * del bucle: lo que hay que medir es si las dos mitades de una
         * ventana son CONSECUTIVAS, no cuanto tardaron en llegar.
         */
        if (hay) { llegada++; }

        estado = sdr_rx_par_paso(estado, que, &copia);

        if (copia != 0U) {
            int k = (copia == 2U) ? 1 : 0;
            ventana[k].tiempo  = llegada;
            ventana[k].segunda = (que & SDR_PAR_SEGUNDA) ? 1 : 0;
            ventana[k].pequeno = pequeno;
            lleno[k] = 1;
        }
        if (estado == SDR_PAR_VACIA) { lleno[0] = lleno[1] = 0; }

        /* el DMA alterna las mitades pase lo que pase */
        if (hay) { esperando = !esperando; }

        if (estado == SDR_PAR_LLENA) {
            entregadas++;
            /* las dos mitades escritas... */
            if (!lleno[0] || !lleno[1]) { f_medias++; }
            /* ...seguidas en el tiempo, en orden, y del mismo tamaño */
            else if (ventana[0].tiempo + 1 != ventana[1].tiempo
                     || ventana[0].segunda != 0 || ventana[1].segunda != 1
                     || ventana[0].pequeno != ventana[1].pequeno
                     || ventana[0].pequeno != 1) {
                if (f_cont < 5) {
                    printf("    rota: t0=%ld(seg=%d,peq=%d) t1=%ld(seg=%d,peq=%d)\n",
                           ventana[0].tiempo, ventana[0].segunda, ventana[0].pequeno,
                           ventana[1].tiempo, ventana[1].segunda, ventana[1].pequeno);
                }
                f_cont++;
            }
            /* el lector se la lleva de vez en cuando */
            if (((r >> 13) & 3U) != 0U) {
                estado = SDR_PAR_VACIA;
                lleno[0] = lleno[1] = 0;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* 3. los cuatro casos a mano                                         */
/* ------------------------------------------------------------------ */

#define BASE (SDR_PAR_PEDIDA | SDR_PAR_MITAD | SDR_PAR_PEQUENO)

static long f_mano;

static void comprueba(const char *nombre, uint8_t estado, uint8_t que,
                      uint8_t esperado, uint8_t copia_esperada)
{
    uint8_t copia = 0xFFU;
    uint8_t nuevo = sdr_rx_par_paso(estado, que, &copia);

    printf("    %-42s estado %u -> %u, copia %u", nombre, estado, nuevo, copia);
    if (nuevo != esperado || copia != copia_esperada) {
        printf("   MAL (esperado %u / %u)\n", esperado, copia_esperada);
        f_mano++;
    } else {
        printf("   ok\n");
    }
}

/* ------------------------------------------------------------------ */

int main(void)
{
    int fallos;
    unsigned s;

    printf("\nLA MAQUINA DE LA VENTANA DE 512 MUESTRAS SEGUIDAS\n");
    printf("-------------------------------------------------\n\n");

    transiciones();
    printf("  1. los 3 estados por las 32 banderas    %s",
           f_inv == 0 ? "96 casos  ok\n" : "");
    if (f_inv) { printf("%ld INVARIANTES ROTOS   MAL\n", f_inv); }

    for (s = 1U; s <= 200U; s++) { corriente(s, 2000); }
    printf("  2. 200 corrientes de 2000 capturas      %s",
           (f_cont == 0 && f_medias == 0) ? "ok\n" : "");
    if (f_medias) { printf("%ld VENTANAS A MEDIAS   MAL\n", f_medias); }
    if (f_cont)   { printf("%ld VENTANAS CON SALTO   MAL\n", f_cont); }
    printf("     %ld ventanas entregadas, todas con dos mitades seguidas\n",
           entregadas);

    printf("\n  3. los casos que importan:\n");
    comprueba("par bueno: la primera mitad", SDR_PAR_VACIA, BASE,
              SDR_PAR_MEDIA, 1U);
    comprueba("par bueno: y la segunda detras", SDR_PAR_MEDIA,
              BASE | SDR_PAR_SEGUNDA, SDR_PAR_LLENA, 2U);
    comprueba("segunda mitad sin primera", SDR_PAR_VACIA,
              BASE | SDR_PAR_SEGUNDA, SDR_PAR_VACIA, 0U);
    comprueba("dos primeras seguidas: vuelve a empezar", SDR_PAR_MEDIA, BASE,
              SDR_PAR_MEDIA, 1U);
    comprueba("la segunda llega marcada como rota", SDR_PAR_MEDIA,
              BASE | SDR_PAR_SEGUNDA | SDR_PAR_ROTA, SDR_PAR_VACIA, 0U);
    comprueba("cambio de tamaño de bloque a mitad del par", SDR_PAR_MEDIA,
              (uint8_t)(BASE & ~SDR_PAR_PEQUENO), SDR_PAR_VACIA, 0U);
    comprueba("la ventana se apaga a mitad de par", SDR_PAR_MEDIA,
              (uint8_t)(BASE & ~SDR_PAR_PEDIDA), SDR_PAR_VACIA, 0U);
    comprueba("ventana llena: no se pisa", SDR_PAR_LLENA,
              BASE | SDR_PAR_SEGUNDA, SDR_PAR_LLENA, 0U);
    comprueba("ventana llena y llega una primera", SDR_PAR_LLENA, BASE,
              SDR_PAR_LLENA, 0U);
    comprueba("no hay media captura nueva", SDR_PAR_MEDIA,
              (uint8_t)(BASE & ~SDR_PAR_MITAD), SDR_PAR_VACIA, 0U);

    printf("\n  4. el canal real no entra en esta decision: sdr_rx_par_paso()\n");
    printf("     no lo recibe. El canal elige QUE se copia -el canal elegido\n");
    printf("     a la I y cero a la Q-, nunca CUANDO. Por eso el modo real no\n");
    printf("     puede romper el camino normal del espectro.\n");

    printf("\n  Y lo que esto NO dice: que el canal elegido traiga señal. Con\n");
    printf("  las patillas quietas eso depende del mezclador, y hace falta\n");
    printf("  una antena para saberlo.\n");

    fallos = (f_inv != 0) + (f_cont != 0) + (f_medias != 0) + (f_mano != 0);
    printf("\n%s (%d fallos)\n", fallos ? "HAY FALLOS" : "TODO CORRECTO", fallos);
    return fallos ? 1 : 0;
}
