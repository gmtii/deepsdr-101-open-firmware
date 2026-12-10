/*
 * MODULOS EN RAM. El por que, el formato y la regla del contrato estan en
 * modulo.h; aqui esta el como.
 *
 * ESTE FICHERO TIENE DOS MITADES Y LA RAYA ESTA MARCADA:
 *
 *   - la de arriba -la tabla y modulo_vale()- no toca un solo registro, y
 *     por eso se compila tal cual en el PC y se mide entera en dos bancos
 *     (sim/modulo.c y sim/modulotabla.c). Es la mitad que DECIDE.
 *   - la de abajo -modulo_pide() y modulo_arranca()- mueve bytes, apaga
 *     interrupciones y salta. Eso no se puede medir sin la radio delante
 *     ni fingiendo que se mide, asi que va detras de MODULO_EN_PC y los
 *     bancos no la compilan.
 *
 * Es el mismo reparto que ya tiene el cargador de arranque, y por el
 * mismo motivo: lo que no se puede probar no debe decidir nada.
 */
#include "modulo.h"
#include "cargador.h"        /* cargador_crc32: el CRC de la cabecera */

#include "font_ui_11.h"
#include "font_ui_14.h"
#include "font_ui_14b.h"
#include "font_ui_18b.h"
#include "font_num_20.h"
#include "font_num_44.h"

/* ====================================================================
 * LA TABLA
 * ==================================================================== */

/*
 * El enlazador la clava en 0x08008210 con la seccion .tabla_mod, que lleva
 * KEEP() en los dos .ld: sin KEEP, --gc-sections la tira sin decir nada
 * -nadie de este firmware la lee- y el modulo se encuentra ahi lo que
 * hubiera caido en su sitio.
 *
 * EL ORDEN DE LAS ENTRADAS NO SE TOCA. Solo se añade por el final. La
 * regla entera, y por que añadir NO sube MODULO_CONTRATO, en modulo.h.
 */
const modulo_tabla_t modulo_tabla __attribute__((section(".tabla_mod"), used)) = {
    MODULO_TABLA_MAGIA,
    MODULO_CONTRATO,
    MODULO_FW_NUM,
    MODULO_TABLA_N,
    {
        &font_ui_11,        /* MODULO_T_FONT_UI_11   */
        &font_ui_14,        /* MODULO_T_FONT_UI_14   */
        &font_ui_14b,       /* MODULO_T_FONT_UI_14B  */
        &font_ui_18b,       /* MODULO_T_FONT_UI_18B  */
        &font_num_20,       /* MODULO_T_FONT_NUM_20  */
        &font_num_44        /* MODULO_T_FONT_NUM_44  */
    }
};

/*
 * Que la cuenta y la lista no se separen. Es el fallo barato de esta
 * tabla: añadir un puntero y no tocar MODULO_TABLA_N, y entonces el
 * modulo lee una entrada menos (o una de mas) sin que nada chille.
 */
_Static_assert(sizeof modulo_tabla.dato / sizeof modulo_tabla.dato[0]
               == MODULO_TABLA_N,
               "La tabla y MODULO_TABLA_N dicen numeros distintos");
_Static_assert(sizeof(modulo_tabla_t)
               == 16U + MODULO_TABLA_N * sizeof(void *),
               "La tabla ha cogido relleno: el modulo la lee por desplazamiento");

/* ====================================================================
 * LA COMPROBACION
 * ==================================================================== */

/* Una palabra de 32 bits leida del fichero, que es de byte bajo primero.
 * Byte a byte y no con un cast: el fichero puede caer sin alinear. */
static uint32_t palabra(const uint8_t *p)
{
    return (uint32_t)p[0]        | ((uint32_t)p[1] <<  8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint8_t modulo_vale(const uint8_t *cab, uint32_t total)
{
    uint32_t crc;
    unsigned i;
    static const uint8_t cero[4] = { 0U, 0U, 0U, 0U };

    /*
     * EL TAMAÑO, LO PRIMERO. Un fichero vacio, uno que no llega ni a tener
     * cabecera y uno que no cabe en el cubo prestado se van por aqui, y asi
     * ninguna de las lecturas de mas abajo se sale del buffer.
     */
    if (cab == 0 || total < MODULO_CAB + MODULO_CAB_BYTES
                 || total > MODULO_TOPE) {
        return 0U;
    }

    /* La magia, que es lo que separa un modulo de un UPDATE.BIN mal
     * copiado, y la longitud que el fichero dice tener contra la que
     * tiene: un fichero recortado por el camino se cae aqui. */
    if (palabra(cab + MODULO_CAB_MAGIA) != MODULO_MAGIA
     || palabra(cab + MODULO_CAB_TOTAL) != total) {
        return 0U;
    }

    /*
     * LAS DOS VERSIONES. Son desigualdades, no igualdades, y esa es toda
     * la diferencia con atar el modulo a una compilacion:
     *
     *   - el modulo pide un SUELO de firmware ("de la 6.77 en adelante") y
     *     lo cumple cualquier version igual o posterior;
     *   - y pide una version de contrato, que cumple cualquier tabla igual
     *     o posterior, porque a la tabla solo se le añade por el final.
     */
    if (palabra(cab + MODULO_CAB_FWMIN) > MODULO_FW_NUM
     || palabra(cab + MODULO_CAB_CONTRATO) > MODULO_CONTRATO) {
        return 0U;
    }

    /*
     * LA TABLA DE VECTORES, QUE ES LO QUE SE EJECUTA DE VERDAD.
     *
     * El CRC de abajo dice que el fichero esta entero; esto dice que lo que
     * hay dentro tiene forma de programa para ESTA radio. Son dos cosas
     * distintas: un fichero intacto de otra cosa pasa el CRC.
     *
     *   - la pila inicial tiene que ser la que toca (ver MODULO_SP);
     *   - el vector de reset no puede estar a cero;
     *   - y ningun vector puede apuntar fuera del modulo. Un vector que
     *     apunte a donde ya no esta el firmware es un salto a cualquier
     *     sitio a la primera interrupcion, y eso pasa DESPUES de que el
     *     firmware se haya ido: no hay a donde volver.
     *
     * Se exige ademas el bit 0 puesto, que en Thumb es "esto es codigo".
     * Un vector par cuelga la radio en el acto.
     */
    if (palabra(cab) != MODULO_SP || palabra(cab + 4U) == 0U) {
        return 0U;
    }
    for (i = 1U; i < MODULO_VECTORES; i++) {
        uint32_t p = palabra(cab + 4U * i);
        if (p == 0U) { continue; }          /* ranura sin usar, vale */
        if ((p & 1U) == 0U) { return 0U; }
        p &= ~1U;
        if (p < MODULO_BASE + MODULO_CAB + MODULO_CAB_BYTES
         || p >= MODULO_BASE + total) {
            return 0U;
        }
    }

    /*
     * EL CRC32 DEL FICHERO CONSIGO MISMO, que es lo unico de aqui que no
     * se quita aunque el modulo ya no se ate a una compilacion: sin el, un
     * fichero copiado a medias -que es lo que deja un cable USB que se
     * suelta- se ejecuta.
     *
     * El campo del propio CRC se cuenta COMO CERO, porque cuando se calcula
     * todavia no esta escrito. Es el mismo convenio que la cabecera de la
     * imagen del firmware, y se usa el mismo cargador_crc32() para no tener
     * dos implementaciones del mismo numero en el mismo arbol.
     */
    crc = cargador_crc32(0xFFFFFFFFUL, cab, MODULO_CAB_CRC);
    crc = cargador_crc32(crc, cero, 4U);
    crc = cargador_crc32(crc, cab + MODULO_CAB_CRC + 4U,
                         total - MODULO_CAB_CRC - 4U);

    return (uint8_t)(crc == palabra(cab + MODULO_CAB_CRC));
}

/* ====================================================================
 * DE AQUI PARA ABAJO, LA RADIO
 * ==================================================================== */
#ifndef MODULO_EN_PC

#include "gd32f4xx.h"
#include "spi_flash.h"
#include "ft8_shared_ram.h"
#include "reset_causa.h"
#include "gfx.h"
#include <string.h>

/* El contador de milisegundos de main.c. No tiene cabecera propia. */
extern volatile uint32_t g_msticks;

/*
 * QUE EL CUBO PRESTADO SIGA DANDO LA TALLA.
 *
 * El fichero entero tiene que caber en g_ft8_shared_ram, porque es el
 * unico trozo de 64 kB seguidos que hay libre en este punto del arranque.
 * Si alguien encoge esa union -quitandole un inquilino, estrechando la
 * cascada- esto deja de compilar, que es donde hay que enterarse.
 */
_Static_assert(sizeof(ft8_shared_ram_t) >= MODULO_TOPE,
               "g_ft8_shared_ram ya no da para montar un modulo");

/*
 * LA MARCA QUE CRUZA EL REINICIO.
 *
 * Son 32 bytes que el enlazador clava en 0x2002FFE0 en los dos .ld: el
 * final de los 192 kB que tienen TODAS las variantes de esta radio.
 *
 * POR QUE AHI Y NO EN .noinit, QUE YA SOBREVIVE AL REINICIO: porque
 * .noinit cae pegado detras del .bss, o sea DENTRO de la RAM que el
 * modulo hereda, y el modulo escribe donde le parece. Una marca que el
 * modulo puede pisar es una marca que el arranque siguiente lee sin saber
 * quien la escribio. Al final del todo esta fuera del alcance de un
 * modulo que respete su propio mapa, y es la misma direccion en las dos
 * variantes de chip, asi que un modulo sirve para las dos.
 *
 * No la pone a cero el arranque: la seccion es NOLOAD y esta fuera de
 * .bss y de .data, que son las dos que startup toca.
 */
typedef struct {
    uint32_t pide;
    uint32_t inverso;      /* ~pide: dos palabras que tienen que cuadrar */
    char     nombre[12];   /* el 8.3 crudo de spi_mod_t, y un cero */
    uint8_t  relleno[12];
} modulo_marca_t;

_Static_assert(sizeof(modulo_marca_t) == 32U,
               "La marca tiene que medir los 32 bytes que reserva el enlazador");

static volatile modulo_marca_t s_marca
    __attribute__((section(".modulo_marca"), used));

#define MODULO_PIDE   0x4D4F4431UL    /* "MOD1" */
#define MODULO_FALLO  0x4D4F44EEUL

static void marca_pon(uint32_t v, const char *nombre)
{
    unsigned i;
    s_marca.pide = v;
    s_marca.inverso = ~v;
    for (i = 0U; i < sizeof s_marca.nombre; i++) {
        s_marca.nombre[i] = (nombre != 0 && nombre[i] != '\0') ? nombre[i] : '\0';
    }
    __DSB();
}

/* Un cartel y un segundo y medio, que es lo que hace falta para que se lea
 * sin que el arranque parezca colgado. */
static void aviso(const char *txt)
{
    uint32_t desde = g_msticks;
    gfx_text(20U, 40U, txt, GFX_COLOR_YELLOW, GFX_COLOR_BLACK, 2U);
    while ((uint32_t)(g_msticks - desde) < 1500U) { __NOP(); }
}

void modulo_pide(const char *nombre)
{
    marca_pon(MODULO_PIDE, nombre);
    NVIC_SystemReset();
    for (;;) { }            /* no vuelve */
}

/*
 * EL SALTO. Ni una instruccion de C despues de cargar la pila nueva: a
 * partir de ese msr, la pila vieja ya no existe y cualquier cosa que el
 * compilador quisiera guardar iria a parar a un sitio que ya no es suyo.
 */
__attribute__((naked, noreturn, noinline))
static void salta(uint32_t base __attribute__((unused)))
{
    __asm volatile(
        "ldr  r1, [r0]      \n"   /* la pila inicial del modulo */
        "ldr  r2, [r0, #4]  \n"   /* su vector de reset         */
        "movs r3, #0        \n"
        "msr  control, r3   \n"   /* pila principal, modo privilegiado */
        "isb                \n"
        "msr  msp, r1       \n"
        "bx   r2            \n");
}

void modulo_arranca(void)
{
    spi_mod_t lista[SPI_MOD_TOPE];
    char nombre[12];
    uint32_t pide, inverso, tam = 0U, leido;
    uint16_t cluster = 0U;
    uint8_t *buf;
    uint8_t n, hay = 0U, visto = 0U;
    unsigned i;

    pide = s_marca.pide;
    inverso = s_marca.inverso;
    for (i = 0U; i < sizeof nombre; i++) { nombre[i] = s_marca.nombre[i]; }
    nombre[sizeof nombre - 1U] = '\0';

    /*
     * LA MARCA SE CONSUME AQUI, ANTES DE LEER NADA. Es la linea que hace
     * que esto no pueda dejar la radio inservible: pase lo que pase a
     * partir de ahora -un modulo que no valida, uno que se estrella nada
     * mas saltar, el disco que no responde- el arranque SIGUIENTE no
     * encuentra marca y la radio sube como radio.
     */
    marca_pon(0U, "");

    /*
     * Las dos palabras tienen que cuadrar, y ademas el reinicio tiene que
     * haber sido por software. Lo segundo es lo que deja fuera un
     * encendido normal: la marca es RAM, y la RAM al enchufar la radio
     * contiene lo que contenga.
     */
    if (pide != (uint32_t)~inverso || reset_causa() != RC_SOFTWARE) {
        return;
    }

    if (pide == MODULO_FALLO) {
        aviso("Modulo no valido - sigo como radio");
        return;
    }
    if (pide != MODULO_PIDE) { return; }

    /* Buscar el fichero POR SU NOMBRE. El cluster se coge ahora, de esta
     * pasada, y no el que hubiera antes del reinicio. */
    n = spi_flash_mod_lista(lista, (uint8_t)SPI_MOD_TOPE, &hay);
    for (i = 0U; i < (unsigned)n; i++) {
        if (strncmp(lista[i].nombre, nombre, 11) == 0) {
            tam = lista[i].tam;
            cluster = lista[i].cluster;
            visto = 1U;
            break;
        }
    }
    if (visto == 0U) {
        aviso("Modulo: no esta en la carpeta Mod");
        return;
    }
    if (tam > (uint32_t)MODULO_TOPE || tam < MODULO_CAB + MODULO_CAB_BYTES) {
        aviso("Modulo: no cabe");
        return;
    }

    /*
     * A PARTIR DE AQUI SE PRESTA LA RAM DE LA CASCADA Y SE APAGAN LAS
     * INTERRUPCIONES. En este punto del arranque el audio, el USB y los
     * DMA no han empezado y la union todavia no la ha estrenado nadie,
     * pero el aviso ya no se puede dar: sin SysTick no hay reloj con el
     * que contar el segundo y medio.
     *
     * Por eso un fallo DE AQUI PARA ABAJO deja la marca de fallo y
     * reinicia: el aviso lo da el arranque siguiente, que vuelve a tener
     * radio entera para darlo. No es un rodeo, es la unica forma de
     * enseñar un cartel cuando ya se ha desmontado medio sistema.
     */
    __disable_irq();
    buf = (uint8_t *)&g_ft8_shared_ram;
    leido = spi_flash_mod_lee(cluster, tam, buf, (uint32_t)MODULO_TOPE);
    if (leido != tam || !modulo_vale(buf, tam)) {
        marca_pon(MODULO_FALLO, "");
        NVIC_SystemReset();
        for (;;) { }
    }

    gfx_text(20U, 40U, "Cargando modulo...", GFX_COLOR_WHITE,
             GFX_COLOR_BLACK, 2U);

    /* Que no quede ninguna interrupcion armada ni pendiente: la tabla de
     * vectores esta a punto de cambiar de sitio debajo del nucleo. */
    SysTick->CTRL = 0U;
    SysTick->LOAD = 0U;
    SysTick->VAL  = 0U;
    for (i = 0U; i < 8U; i++) {
        NVIC->ICER[i] = 0xFFFFFFFFUL;
        NVIC->ICPR[i] = 0xFFFFFFFFUL;
    }
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk;
    __DSB();
    __ISB();

    /*
     * Y AHORA SE PISA EL FIRMWARE. Esta copia se lleva por delante las
     * variables globales de todo lo que hay cargado, y da igual: el codigo
     * que la hace corre desde la flash y su pila esta en el TCM, que es
     * otra memoria. Lo que no puede quedar vivo despues de esta linea es
     * nada que lea una global, y por eso detras solo hay el salto.
     *
     * memmove y no memcpy porque origen y destino estan los dos en la
     * SRAM y el destino queda por debajo: se solapan.
     */
    memmove((void *)MODULO_BASE, buf, tam);

    SCB->VTOR = MODULO_BASE;
    __DSB();
    __ISB();

    salta(MODULO_BASE);
}

#endif /* MODULO_EN_PC */
