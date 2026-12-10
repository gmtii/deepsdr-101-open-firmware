/*
 * LAS FUENTES DE UN MODULO, LEIDAS DE LA TABLA DEL ANFITRION.
 * =========================================================================
 *
 * Este fichero NO se compila dentro del firmware. Se compila dentro de un
 * MODULO, y existe para que un modulo deje de estar atado a una
 * compilacion concreta del firmware.
 *
 *
 * EL PROBLEMA QUE RESUELVE - 10/12/2026, pedido por el dueño.
 *
 * El modulo del que viene esto -un monitor de ELF/VLF- usa las
 * tipografias del anfitrion para no llevarlas dentro: cincuenta kB de
 * flash que ya estan en la radio. Para eso, su empaquetado las enlazaba
 * POR DIRECCION: sacaba del .elf del firmware donde cae font_ui_14b y se
 * la metia al modulo con --defsym.
 *
 * Eso funciona exactamente una vez. En cuanto el firmware se recompila y
 * una fuente se mueve un byte, el modulo sigue apuntando a donde estaba y
 * lee basura. Por eso su cabecera lleva el CRC del firmware anfitrion: no
 * es desconfianza, es que el modulo NO PUEDE correr sobre otra
 * compilacion.
 *
 * Esta radio tiene otra forma de hacerlo, y es para lo que existe
 * modulo_tabla: una tabla en una DIRECCION FIJA -0x08008210, clavada por
 * el enlazador- que contiene punteros a las fuentes. La direccion de la
 * tabla no cambia nunca; lo que hay dentro se actualiza solo en cada
 * compilacion. Un modulo que lea de ahi aguanta cualquier version.
 *
 *
 * COMO SE ENGANCHA SIN TOCAR SU CODIGO.
 *
 * Su codigo usa las fuentes como objetos: `&font_ui_14b`, 157 veces entre
 * las cuatro. Asi que aqui se DEFINEN esos cuatro objetos -en la RAM del
 * modulo, no en flash- y se rellenan copiando lo que haya en la tabla
 * antes de que corra su main().
 *
 * "Antes de main()" sale gratis: su arranque llama a __libc_init_array(),
 * asi que un constructor entra solo. Cero lineas tocadas en su fuente.
 *
 * Lo que se copia es la ESTRUCTURA, no los glifos: dentro quedan punteros
 * al bitmap y a la tabla de glifos, que viven en la flash del anfitrion y
 * ahi se quedan. El modulo no gasta ni un byte de los cincuenta kB.
 *
 *
 * EL FORMATO DEL GLIFO TIENE QUE SER EL MISMO, Y NO LO ERA.
 *
 * Su arbol compila con -DDEEPSDR_COMPACT_GLYPHS, que empaqueta
 * gfx2_glyph_t a SIETE bytes con el desplazamiento en 16 bits. El nuestro
 * usa el formato largo: DOCE bytes y el desplazamiento en 32. Son sus
 * fuentes contra las nuestras, y el modulo va a leer las NUESTRAS.
 *
 * Con esa bandera puesta, el modulo arranca, pinta, y todo el texto sale
 * de glifos cogidos de sitios que no son. No se cae: sale ilegible. Por
 * eso el guion que lo compila quita esa bandera, y por eso esto lo
 * comprueba aqui abajo en vez de fiarse.
 *
 *
 * SI LA TABLA NO ESTA O NO VALE, no se pinta texto en vez de leer de una
 * direccion cualquiera. Las cuatro fuentes se quedan apuntando a un
 * bitmap vacio y sin ningun rango, que es lo que gfx2 entiende como "no
 * tengo ese caracter": no dibuja nada y no sale de su sitio. Un modulo
 * mudo se ve; uno que lee fuera, no.
 */
/*
 * Y ESTE FICHERO NO ES DEL FIRMWARE, aunque viva en User/.
 *
 * El Makefile de la radio coge todos los .c de User con un comodin, asi
 * que sin esta guarda entraria en el firmware y chocaria con
 * fonts_data.c, que define esas mismas cuatro fuentes de verdad. Fuera
 * del modulo esto no compila ni un byte.
 *
 * La bandera la pone tools/compila_elfmon.sh. Se llama asi -y no como la
 * que usa el arbol de donde viene el modulo- porque es NUESTRA condicion:
 * "me estan compilando dentro de un invitado de esta radio".
 */
#ifdef MODULO_INVITADO

#include <stdint.h>
#include <string.h>
#include "gfx2_font.h"

/*
 * La tabla del anfitrion. No se incluye modulo.h: este fichero se compila
 * DENTRO del arbol del modulo, que es otro arbol, y arrastrar alli una
 * cabecera nuestra seria meter dos arboles en uno. Son cuatro numeros y
 * aqui estan con su nombre.
 *
 * Si algun dia cambian en modulo.h, lo que salta es la comprobacion de la
 * magia de abajo: el modulo se queda mudo en vez de leer basura.
 */
#define TABLA_DIR        0x08008210UL
#define TABLA_MAGIA      0x4C424154UL   /* "TABL" */
#define TABLA_CONTRATO   1U

#define T_FONT_UI_11     0U
#define T_FONT_UI_14     1U
#define T_FONT_UI_14B    2U
#define T_FONT_UI_18B    3U

typedef struct {
    uint32_t    magia;
    uint32_t    contrato;
    uint32_t    firmware;
    uint32_t    n;
    const void *dato[1];     /* los que haya; `n` dice cuantos */
} tabla_t;

/*
 * LOS CUATRO OBJETOS. Sin const a proposito -se escriben al arrancar- y
 * por eso van a la RAM del modulo. Son 16 bytes cada uno.
 *
 * Los nombres son los que usa su codigo. Sus cabeceras los declaran
 * `extern const`; aqui se definen sin const y el enlazador los junta
 * igual, que es lo que hace falta: el que lee ve una fuente de siempre.
 */
gfx2_font_t font_ui_11;
gfx2_font_t font_ui_14;
gfx2_font_t font_ui_14b;
gfx2_font_t font_ui_18b;

/* La fuente muda: ni un rango, asi que gfx2 no encuentra ningun caracter
 * y no dibuja. El bitmap no se llega a mirar, pero se le da uno de
 * verdad para que ningun puntero quede a cero. */
static const uint8_t k_vacio[1] = { 0U };

static void muda(gfx2_font_t *f)
{
    f->bitmap   = k_vacio;
    f->glyphs   = 0;
    f->ranges   = 0;
    f->n_ranges = 0U;
    f->ascent   = 12U;
    f->descent  = 3U;
    f->line_h   = 16U;
}

/*
 * EL FORMATO DEL GLIFO, COMPROBADO EN COMPILACION.
 *
 * Doce bytes y el desplazamiento en 32 bits es el formato de las fuentes
 * de ESTE firmware, que son las que el modulo va a leer. Compilar el
 * modulo con -DDEEPSDR_COMPACT_GLYPHS lo deja en siete y todo el texto
 * sale ilegible sin que nada se caiga. Esto lo para antes.
 */
_Static_assert(sizeof(gfx2_glyph_t) == 12,
               "el modulo tiene que leer glifos de 12 bytes: quita "
               "-DDEEPSDR_COMPACT_GLYPHS de su compilacion");
_Static_assert(sizeof(((gfx2_glyph_t *)0)->off) == 4,
               "el desplazamiento del glifo tiene que ser de 32 bits");

__attribute__((constructor))
static void modulo_fuentes_carga(void)
{
    const tabla_t *t = (const tabla_t *)TABLA_DIR;

    muda(&font_ui_11);
    muda(&font_ui_14);
    muda(&font_ui_14b);
    muda(&font_ui_18b);

    if (t->magia != TABLA_MAGIA) { return; }
    if (t->contrato < TABLA_CONTRATO) { return; }
    if (t->n <= (uint32_t)T_FONT_UI_18B) { return; }

    if (t->dato[T_FONT_UI_11])  { font_ui_11  = *(const gfx2_font_t *)t->dato[T_FONT_UI_11]; }
    if (t->dato[T_FONT_UI_14])  { font_ui_14  = *(const gfx2_font_t *)t->dato[T_FONT_UI_14]; }
    if (t->dato[T_FONT_UI_14B]) { font_ui_14b = *(const gfx2_font_t *)t->dato[T_FONT_UI_14B]; }
    if (t->dato[T_FONT_UI_18B]) { font_ui_18b = *(const gfx2_font_t *)t->dato[T_FONT_UI_18B]; }
}

#endif /* MODULO_INVITADO */
