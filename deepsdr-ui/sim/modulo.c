/*
 * ======================================================================
 * LA PUERTA DE LOS MODULOS EN RAM, MEDIDA EN EL PC.
 * ======================================================================
 *
 * Compila ../User/modulo.c DE VERDAD, no una copia, con -DMODULO_EN_PC,
 * que es lo que deja fuera la mitad que toca registros. Lo que queda es
 * exactamente la funcion que decide si un fichero se ejecuta o no.
 *
 * POR QUE ESTE BANCO ES EL QUE IMPORTA - 09/12/2026.
 *
 * modulo_vale() es la unica puerta que hay entre un .BIN que cualquiera
 * puede copiar a una tarjeta y un salto a 0x20000000 del que no se vuelve.
 * Si deja pasar basura, no hay segunda red: el firmware ya no esta en pie
 * para quejarse, y lo que se ve es una radio en negro.
 *
 * Y es ademas la unica pieza de todo el asunto que se puede medir sin la
 * radio delante, porque no toca un solo registro a proposito. Lo que viene
 * despues -apagar las interrupciones, copiar sobre las variables del
 * firmware que todavia corre, mover el VTOR y saltar- no se puede fingir
 * aqui, y este banco no finge que lo mide.
 *
 * EL CRC NO SE COMPRUEBA CONTRA SI MISMO. El fichero de prueba se sella
 * con una implementacion de CRC-32/MPEG-2 escrita aqui, bit a bit, de la
 * definicion del polinomio, sin mirar a cargador_crc32(). Si las dos
 * estuvieran mal igual, el primer aserto de abajo lo dice.
 *
 * LA PRUEBA QUE DE VERDAD BUSCA FALLOS no es ninguna de las de nombre
 * propio: es el barrido. Se cambia UN bit de CADA byte del fichero, uno
 * por uno, y se exige que los mil y pico ficheros resultantes se rechacen
 * todos. Una lista de casos escritos a mano solo encuentra lo que a uno
 * se le ocurrio; el barrido encuentra el byte en el que nadie penso.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

#include "modulo.h"
#include "cargador.h"

static int fallos = 0;

static void ok(const char *que, long visto, long espera)
{
    int bien = (visto == espera);
    if (!bien) { fallos++; }
    printf("  %-56s %6ld  %s\n", que, visto, bien ? "bien" : "MAL");
    if (!bien) { printf("  %-56s %6ld  <- se esperaba\n", "", espera); }
}

/*
 * CRC-32/MPEG-2 escrito de la definicion: polinomio 0x04C11DB7, empieza en
 * 0xFFFFFFFF, sin reflejo de entrada ni de salida y sin xor final. Es el de
 * la cabecera de imagen, y aqui esta a proposito SIN compartir una linea
 * con la del firmware.
 */
static uint32_t crc_propio(const uint8_t *d, uint32_t n)
{
    uint32_t crc = 0xFFFFFFFFUL;
    uint32_t i;
    int b;
    for (i = 0U; i < n; i++) {
        crc ^= (uint32_t)d[i] << 24;
        for (b = 0; b < 8; b++) {
            crc = (crc & 0x80000000UL) ? ((crc << 1) ^ 0x04C11DB7UL)
                                       : (crc << 1);
        }
    }
    return crc;
}

/* ---------------------------------------------------------------- */

#define CUERPO   0x400U          /* un modulo de juguete, 1 kB justo */

static uint8_t img[MODULO_TOPE + 64U];
static uint32_t img_n;

static void pon(uint32_t off, uint32_t v)
{
    img[off + 0U] = (uint8_t)(v         & 0xFFU);
    img[off + 1U] = (uint8_t)((v >>  8) & 0xFFU);
    img[off + 2U] = (uint8_t)((v >> 16) & 0xFFU);
    img[off + 3U] = (uint8_t)((v >> 24) & 0xFFU);
}

static uint32_t coge(uint32_t off)
{
    return (uint32_t)img[off] | ((uint32_t)img[off + 1U] << 8)
         | ((uint32_t)img[off + 2U] << 16) | ((uint32_t)img[off + 3U] << 24);
}

/* Vuelve a sellar: escribe el CRC con su propio campo contado como cero. */
static void sella(void)
{
    uint32_t guardado;
    pon(MODULO_CAB_CRC, 0U);
    guardado = crc_propio(img, img_n);
    pon(MODULO_CAB_CRC, guardado);
}

/*
 * Un modulo valido recien hecho: tabla de vectores con la pila que toca, un
 * vector de reset que apunta dentro, unos cuantos vectores mas poblados, la
 * cabecera entera y relleno detras.
 */
static void nuevo(uint32_t tam)
{
    uint32_t i;
    memset(img, 0, sizeof img);
    img_n = tam;

    pon(0U, (uint32_t)MODULO_SP);
    pon(4U, (uint32_t)MODULO_BASE + MODULO_CAB + MODULO_CAB_BYTES + 1U);
    /* Unos pocos vectores poblados, repartidos, para que el barrido de la
     * tabla tenga de verdad algo que mirar. */
    pon(4U * 15U, (uint32_t)MODULO_BASE + tam - 2U + 1U);
    pon(4U * 60U, (uint32_t)MODULO_BASE + MODULO_CAB + MODULO_CAB_BYTES + 1U);
    pon(4U * (MODULO_VECTORES - 1U),
        (uint32_t)MODULO_BASE + MODULO_CAB + MODULO_CAB_BYTES + 0x21U);

    pon(MODULO_CAB_MAGIA, (uint32_t)MODULO_MAGIA);
    pon(MODULO_CAB_TOTAL, tam);
    pon(MODULO_CAB_FWMIN, MODULO_FW_NUM);
    pon(MODULO_CAB_CONTRATO, (uint32_t)MODULO_CONTRATO);

    /* Algo que no sea todo ceros detras de la cabecera. */
    for (i = MODULO_CAB + MODULO_CAB_BYTES; i < tam; i++) {
        img[i] = (uint8_t)(i * 7U + 11U);
    }
    sella();
}

static int vale(void) { return modulo_vale(img, img_n) ? 1 : 0; }

int main(void)
{
    uint32_t i;

    printf("\nEl CRC de la cabecera, contra una implementacion de fuera\n");
    {
        static const uint8_t v[9] = { '1','2','3','4','5','6','7','8','9' };
        /* El valor de referencia del CRC-32/MPEG-2 para la cadena de los
         * nueve digitos, que es el vector que publica la propia definicion
         * del algoritmo. */
        ok("mi CRC de los nueve digitos es 0x0376E6E7",
           (long)(crc_propio(v, 9U) == 0x0376E6E7UL), 1);
        ok("y el del firmware da lo mismo que el mio",
           (long)(cargador_crc32(0xFFFFFFFFUL, v, 9U) == crc_propio(v, 9U)), 1);
    }

    printf("\nUn modulo bien hecho entra\n");
    nuevo(CUERPO);
    ok("el de juguete, 1024 bytes, vale", vale(), 1);
    sella();
    ok("y lo sigue valiendo si se vuelve a sellar igual", vale(), 1);

    printf("\nLo que tiene que rebotar en la cabecera\n");
    nuevo(CUERPO);
    ok("sin puntero no hay fichero", modulo_vale(NULL, CUERPO), 0);

    nuevo(CUERPO);
    pon(MODULO_CAB_MAGIA, 0x52445344UL);   /* la de la imagen del firmware */
    sella();
    ok("una imagen de firmware copiada a la carpeta Mod no es un modulo",
       vale(), 0);

    nuevo(CUERPO);
    pon(MODULO_CAB_MAGIA, (uint32_t)MODULO_MAGIA + 1U);
    sella();
    ok("magia cambiada en un bit", vale(), 0);

    nuevo(CUERPO);
    pon(MODULO_CAB_TOTAL, CUERPO - 4U);
    sella();
    ok("el fichero dice medir menos de lo que mide", vale(), 0);
    nuevo(CUERPO);
    pon(MODULO_CAB_TOTAL, CUERPO + 4U);
    sella();
    ok("y lo mismo si dice medir mas", vale(), 0);

    printf("\nEl CRC, que es lo que caza un fichero copiado a medias\n");
    nuevo(CUERPO);
    pon(MODULO_CAB_CRC, coge(MODULO_CAB_CRC) ^ 1U);
    ok("un bit cambiado en el propio CRC", vale(), 0);

    nuevo(CUERPO);
    img[CUERPO - 1U] ^= 0x80U;
    ok("un bit cambiado en el ULTIMO byte del fichero", vale(), 0);

    nuevo(CUERPO);
    img[MODULO_CAB + MODULO_CAB_BYTES] ^= 0x01U;
    ok("un bit cambiado en el primer byte del cuerpo", vale(), 0);

    /*
     * EL BARRIDO. Un bit de cada byte, uno por uno, los 1024. Ninguno de
     * los ficheros resultantes puede pasar: o se cae por la tabla de
     * vectores, o por la cabecera, o por el CRC, pero se cae.
     */
    {
        uint32_t colados = 0U;
        for (i = 0U; i < CUERPO; i++) {
            nuevo(CUERPO);
            img[i] ^= 0x01U;
            if (vale()) { colados++; }
        }
        ok("barrido: un bit por byte, los 1024, ninguno se cuela",
           (long)colados, 0);
    }

    printf("\nLas dos versiones, que es lo que sustituye al CRC del anfitrion\n");
    nuevo(CUERPO);
    pon(MODULO_CAB_FWMIN, MODULO_FW_NUM);
    sella();
    ok("pide justo la version que corre", vale(), 1);

    nuevo(CUERPO);
    pon(MODULO_CAB_FWMIN, MODULO_FW_NUM - 1U);
    sella();
    ok("pide una anterior: tambien entra", vale(), 1);

    nuevo(CUERPO);
    pon(MODULO_CAB_FWMIN, 677U);
    sella();
    ok("pide la 677, que es muy anterior: entra", vale(), 1);

    nuevo(CUERPO);
    pon(MODULO_CAB_FWMIN, MODULO_FW_NUM + 1U);
    sella();
    ok("pide una por encima de la que corre: fuera", vale(), 0);

    nuevo(CUERPO);
    pon(MODULO_CAB_CONTRATO, (uint32_t)MODULO_CONTRATO);
    sella();
    ok("pide la version de contrato que se ofrece", vale(), 1);

    nuevo(CUERPO);
    pon(MODULO_CAB_CONTRATO, (uint32_t)MODULO_CONTRATO + 1U);
    sella();
    ok("pide una tabla mas nueva de la que hay: fuera", vale(), 0);

    printf("\nTamanos imposibles\n");
    nuevo(CUERPO);
    img_n = 0U;
    ok("un fichero de cero bytes", vale(), 0);

    nuevo(CUERPO);
    img_n = MODULO_CAB + MODULO_CAB_BYTES - 1U;
    pon(MODULO_CAB_TOTAL, img_n);
    ok("uno que no llega ni a tener cabecera", vale(), 0);

    nuevo(CUERPO);
    img_n = CUERPO - 16U;      /* se corta DESPUES de sellar: truncado */
    ok("uno cortado por el camino, con su cabecera intacta", vale(), 0);

    nuevo(MODULO_TOPE);
    ok("uno que ocupa el tope justo, 65536, entra", vale(), 1);

    nuevo(MODULO_TOPE);
    img_n = MODULO_TOPE + 4U;
    pon(MODULO_CAB_TOTAL, img_n);
    sella();
    ok("uno de cuatro bytes por encima del tope", vale(), 0);

    printf("\nLa tabla de vectores, que es lo que se ejecuta\n");
    nuevo(CUERPO);
    pon(0U, (uint32_t)MODULO_SP - 4U);
    sella();
    ok("la pila inicial no es la que toca", vale(), 0);

    nuevo(CUERPO);
    pon(0U, 0xFFFFFFFFUL);
    pon(4U, 0xFFFFFFFFUL);
    sella();
    ok("un trozo de flash sin grabar (todo a unos)", vale(), 0);

    nuevo(CUERPO);
    pon(4U, 0U);
    sella();
    ok("sin vector de reset", vale(), 0);

    nuevo(CUERPO);
    pon(4U * 30U, (uint32_t)MODULO_BASE + CUERPO + 2U + 1U);
    sella();
    ok("un vector que apunta por encima del final del modulo", vale(), 0);

    nuevo(CUERPO);
    pon(4U * 30U, 0x08009000UL | 1U);
    sella();
    ok("un vector que apunta a la flash del firmware", vale(), 0);

    nuevo(CUERPO);
    pon(4U * 30U, (uint32_t)MODULO_BASE + 0x40U + 1U);
    sella();
    ok("un vector que apunta a la propia tabla de vectores", vale(), 0);

    nuevo(CUERPO);
    pon(4U * 30U, (uint32_t)MODULO_BASE + MODULO_CAB + MODULO_CAB_BYTES);
    sella();
    ok("un vector par: sin el bit de Thumb no es codigo", vale(), 0);

    nuevo(CUERPO);
    pon(4U * 30U, 0U);
    sella();
    ok("una ranura de vector a cero si vale", vale(), 1);

    {
        uint32_t malos = 0U;
        for (i = 1U; i < MODULO_VECTORES; i++) {
            nuevo(CUERPO);
            pon(4U * i, 0x20100000UL | 1U);   /* fuera de la SRAM del modulo */
            sella();
            if (vale()) { malos++; }
        }
        ok("barrido: las 106 ranuras se miran, ninguna se salta",
           (long)malos, 0);
    }

    printf("\n%s: %d fallos\n\n", fallos ? "MAL" : "bien", fallos);
    return fallos ? 1 : 0;
}
