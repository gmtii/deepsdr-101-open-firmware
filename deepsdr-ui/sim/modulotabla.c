/*
 * ======================================================================
 * LA TABLA QUE EL ANFITRION DEJA EN UNA DIRECCION FIJA.
 * ======================================================================
 *
 *   ./out/modulotabla <raiz del firmware>
 *
 * Compila ../User/modulo.c de verdad, con sus fuentes de verdad, y mira la
 * tabla que de ahi sale. El por que de la tabla esta en User/modulo.h; en
 * corto, es lo que sustituye a atar cada modulo al CRC exacto de una
 * compilacion del firmware.
 *
 * QUE MIRA, Y POR QUE JUSTO ESO - 09/12/2026.
 *
 * La tabla es la pieza mas facil de romper sin enterarse de todo esto,
 * porque nada del firmware la lee: el unico que la lee es un programa que
 * se compila aparte, en otro dia y por otra persona. O sea que un fallo
 * aqui no se manifiesta compilando, ni arrancando, ni usando la radio.
 * Se manifiesta el dia que alguien carga un modulo.
 *
 * Y hay tres formas de romperla, las tres silenciosas:
 *
 *   1. que la tabla deje de estar donde se dijo que estaria. Por eso se
 *      leen los DOS enlazadores y se comprueba que los dos la clavan en
 *      _app_base + 0x210, y que MODULO_TABLA_DIR dice ese mismo numero.
 *   2. que diga una version de firmware que no es la que corre. Por eso el
 *      numero se vuelve a sacar de config.h aqui, de otra manera, en vez de
 *      creerse el que trae la tabla.
 *   3. que la version de contrato que la tabla ANUNCIA y la que la puerta
 *      de los modulos EXIGE dejen de ser la misma. Son dos sitios distintos
 *      -un dato y un if- y nada obliga a que cuadren: si la tabla dijera 2
 *      y modulo_vale() siguiera aceptando los que piden 1, un modulo que
 *      necesita de verdad la tabla nueva entraria con la vieja.
 *
 * LO QUE ESTE BANCO NO PUEDE VER: si los punteros de las fuentes apuntan a
 * donde hay una fuente. Aqui son direcciones del PC. Que en la radio caigan
 * donde toca lo sostiene el enlazador, y lo unico que se puede medir aqui
 * es que son siete, distintos, y cada uno el que dice su indice.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <stdint.h>

#include "modulo.h"
#include "font_ui_11.h"
#include "font_ui_14.h"
#include "font_ui_14b.h"
#include "font_ui_18b.h"
#include "font_num_20.h"
#include "font_num_44.h"

static int fallos = 0;

static void ok(const char *que, long visto, long espera)
{
    int bien = (visto == espera);
    if (!bien) { fallos++; }
    printf("  %-56s %6ld  %s\n", que, visto, bien ? "bien" : "MAL");
    if (!bien) { printf("  %-56s %6ld  <- se esperaba\n", "", espera); }
}

/* El fichero entero en memoria, o NULL. */
static char *lee(const char *raiz, const char *nombre)
{
    char ruta[512];
    char *txt;
    long n;
    FILE *f;
    snprintf(ruta, sizeof ruta, "%s/%s", raiz, nombre);
    f = fopen(ruta, "rb");
    if (!f) { printf("  no puedo abrir %s\n", ruta); fallos++; return NULL; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    txt = malloc((size_t)n + 1U);
    if (!txt || fread(txt, 1U, (size_t)n, f) != (size_t)n) {
        fclose(f); free(txt); fallos++; return NULL;
    }
    txt[n] = '\0';
    fclose(f);
    return txt;
}

/* ------------------------------------------------------------------ */
/* Un modulo minimo valido, para preguntarle a la puerta de verdad.     */

static uint8_t img[MODULO_CAB + MODULO_CAB_BYTES + 64U];
static const uint32_t img_n = sizeof img;

static void pon(uint32_t off, uint32_t v)
{
    img[off] = (uint8_t)(v & 0xFFU);
    img[off + 1U] = (uint8_t)((v >> 8) & 0xFFU);
    img[off + 2U] = (uint8_t)((v >> 16) & 0xFFU);
    img[off + 3U] = (uint8_t)((v >> 24) & 0xFFU);
}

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

/* Un modulo que pide exactamente estas dos versiones. 1 si la puerta lo
 * deja entrar. */
static int entra(uint32_t fw_min, uint32_t contrato)
{
    memset(img, 0, sizeof img);
    pon(0U, (uint32_t)MODULO_SP);
    pon(4U, (uint32_t)MODULO_BASE + MODULO_CAB + MODULO_CAB_BYTES + 1U);
    pon(MODULO_CAB_MAGIA, (uint32_t)MODULO_MAGIA);
    pon(MODULO_CAB_TOTAL, img_n);
    pon(MODULO_CAB_FWMIN, fw_min);
    pon(MODULO_CAB_CONTRATO, contrato);
    pon(MODULO_CAB_CRC, 0U);
    pon(MODULO_CAB_CRC, crc_propio(img, img_n));
    return modulo_vale(img, img_n) ? 1 : 0;
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    const char *raiz = (argc > 1) ? argv[1] : "..";
    unsigned i, j;
    char *ld;

    printf("\nLa cabecera de la tabla\n");
    ok("la magia es la que dice modulo.h",
       (long)(modulo_tabla.magia == MODULO_TABLA_MAGIA), 1);
    ok("la magia leida de un volcado seria TABL",
       (long)(modulo_tabla.magia == 0x4C424154UL), 1);
    ok("anuncia la version de contrato que dice modulo.h",
       (long)modulo_tabla.contrato, (long)MODULO_CONTRATO);
    ok("y la cuenta de entradas cuadra con la lista",
       (long)modulo_tabla.n, (long)MODULO_TABLA_N);

    printf("\nLa version del firmware, sacada otra vez de config.h\n");
    {
        /*
         * De otra manera que modulo.h, a proposito: alli se suman los
         * caracteres uno a uno, aqui se pegan las dos cadenas y se convierte
         * el numero entero. Si las dos dan lo mismo, no es porque compartan
         * el fallo.
         */
        char pegado[8];
        long suyo;
        snprintf(pegado, sizeof pegado, "%s%s",
                 CONFIG_FW_MAYOR, CONFIG_FW_MENOR);
        suyo = strtol(pegado, NULL, 10);
        printf("  (config.h dice %s.%s)\n", CONFIG_FW_MAYOR, CONFIG_FW_MENOR);
        ok("MODULO_FW_NUM es la version pegada y convertida",
           (long)MODULO_FW_NUM, suyo);
        ok("y la tabla publica ese mismo numero",
           (long)modulo_tabla.firmware, suyo);
        ok("es un numero de tres cifras, comparable con un >=",
           (long)(MODULO_FW_NUM >= 100U && MODULO_FW_NUM <= 999U), 1);
    }

    printf("\nLas siete entradas\n");
    {
        unsigned nulos = 0U, repes = 0U;
        for (i = 0U; i < MODULO_TABLA_N; i++) {
            if (modulo_tabla.dato[i] == NULL) { nulos++; }
            for (j = i + 1U; j < MODULO_TABLA_N; j++) {
                if (modulo_tabla.dato[i] == modulo_tabla.dato[j]) { repes++; }
            }
        }
        ok("ninguna esta vacia", (long)nulos, 0);
        ok("ninguna esta dos veces", (long)repes, 0);
    }
    ok("la 0 es font_ui_11",
       (long)(modulo_tabla.dato[MODULO_T_FONT_UI_11] == &font_ui_11), 1);
    ok("la 1 es font_ui_14",
       (long)(modulo_tabla.dato[MODULO_T_FONT_UI_14] == &font_ui_14), 1);
    ok("la 2 es font_ui_14b",
       (long)(modulo_tabla.dato[MODULO_T_FONT_UI_14B] == &font_ui_14b), 1);
    ok("la 3 es font_ui_18b",
       (long)(modulo_tabla.dato[MODULO_T_FONT_UI_18B] == &font_ui_18b), 1);
    ok("la 4 es font_num_20",
       (long)(modulo_tabla.dato[MODULO_T_FONT_NUM_20] == &font_num_20), 1);
    ok("la 5 es font_num_44",
       (long)(modulo_tabla.dato[MODULO_T_FONT_NUM_44] == &font_num_44), 1);

    /*
     * Y NO HAY UNA 6 - 10/12/2026.
     *
     * Estuvo, y era font_rain_16. Fuera: esa fuente no vive en esta flash
     * -esta en BD.BIN, en la zona alta- y nombrarla aqui la resucitaba
     * entera, 5.592 bytes. Ver modulo.h y tools/tabla_mod_check.py.
     *
     * Lo que queda vigilado es que la tabla mida lo que dice, y eso ya lo
     * hace la cuenta de arriba contra MODULO_TABLA_N.
     */

    printf("\nEl reparto en bytes, que es como lo lee un modulo\n");
    /*
     * Un modulo no incluye esta cabecera: llega a la tabla por direccion y
     * lee por desplazamiento. Si el compilador metiera relleno, leeria los
     * campos corridos.
     */
    ok("magia en el 0",    (long)offsetof(modulo_tabla_t, magia),    0);
    ok("contrato en el 4", (long)offsetof(modulo_tabla_t, contrato), 4);
    ok("firmware en el 8", (long)offsetof(modulo_tabla_t, firmware), 8);
    ok("cuantas, en el 12", (long)offsetof(modulo_tabla_t, n),       12);
    ok("las entradas empiezan en el 16",
       (long)offsetof(modulo_tabla_t, dato), 16);
    ok("y van seguidas, sin relleno entre ellas",
       (long)((const char *)&modulo_tabla.dato[1]
            - (const char *)&modulo_tabla.dato[0]),
       (long)sizeof(void *));
    ok("en la radio, donde un puntero son 4 bytes, mide 40",
       (long)(16U + MODULO_TABLA_N * 4U), 40);

    printf("\nLa tabla y la puerta tienen que decir lo mismo\n");
    /*
     * Esto es el nudo del asunto: la tabla ANUNCIA unas versiones y
     * modulo_vale() EXIGE otras. Son dos sitios y nada los ata, asi que se
     * preguntan los dos lados del limite.
     */
    ok("un modulo que pide la contrato que la tabla anuncia, entra",
       entra(modulo_tabla.firmware, modulo_tabla.contrato), 1);
    ok("uno que pide una contrato mas, fuera",
       entra(modulo_tabla.firmware, modulo_tabla.contrato + 1U), 0);
    ok("uno que pide la version de firmware que la tabla anuncia, entra",
       entra(modulo_tabla.firmware, modulo_tabla.contrato), 1);
    ok("uno que pide una version de firmware mas, fuera",
       entra(modulo_tabla.firmware + 1U, modulo_tabla.contrato), 0);
    ok("uno que pide las dos de hace mucho, entra",
       entra(1U, 1U), 1);

    printf("\nDonde la clavan los dos enlazadores\n");
    ok("MODULO_TABLA_DIR es 0x08008210",
       (long)(MODULO_TABLA_DIR == 0x08008210UL), 1);
    {
        static const char *const ldscripts[2] = {
            "GD32F450VE_FLASH.ld", "GD32F470VG_FLASH.ld"
        };
        for (i = 0U; i < 2U; i++) {
            char que[128];
            ld = lee(raiz, ldscripts[i]);
            if (!ld) { continue; }
            snprintf(que, sizeof que, "%s: _app_base = 0x08008000",
                     ldscripts[i]);
            ok(que, (long)(strstr(ld, "_app_base = 0x08008000") != NULL), 1);
            snprintf(que, sizeof que, "%s: la clava en _app_base + 0x210",
                     ldscripts[i]);
            ok(que, (long)(strstr(ld, ".tabla_mod _app_base + 0x210") != NULL), 1);
            snprintf(que, sizeof que, "%s: con KEEP, o --gc-sections la tira",
                     ldscripts[i]);
            ok(que, (long)(strstr(ld, "KEEP(*(.tabla_mod))") != NULL), 1);
            snprintf(que, sizeof que, "%s: y un ASSERT por si falta el KEEP",
                     ldscripts[i]);
            ok(que, (long)(strstr(ld, "ASSERT(SIZEOF(.tabla_mod) >= 16") != NULL), 1);
            snprintf(que, sizeof que, "%s: reserva la marca en 0x2002FFE0",
                     ldscripts[i]);
            ok(que, (long)(strstr(ld, ".modulo_marca 0x2002FFE0") != NULL), 1);
            free(ld);
        }
    }

    printf("\n%s: %d fallos\n\n", fallos ? "MAL" : "bien", fallos);
    return fallos ? 1 : 0;
}
