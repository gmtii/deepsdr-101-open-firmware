#ifndef MODULO_H
#define MODULO_H

#include <stdint.h>
#include "config.h"        /* CONFIG_FW_MAYOR / CONFIG_FW_MENOR */

/*
 * ======================================================================
 * MODULOS EN RAM: UN PROGRAMA DISTINTO EN LA MISMA RADIO - 09/12/2026.
 * ======================================================================
 *
 * QUE ES Y QUE NO ES. Esto NO es un complemento que se enchufa en
 * caliente y convive con el firmware. Es lo contrario, y a proposito:
 *
 *   1. alguien pide un modulo por su nombre -modulo_pide()-, que deja una
 *      marca en una direccion fija de la RAM y REINICIA;
 *   2. en el arranque siguiente, ANTES de que arranquen el audio, el USB
 *      y los DMA, modulo_arranca() ve la marca, lee el .BIN de la carpeta
 *      "Mod" del disco SPI, lo comprueba entero, lo copia a 0x20000000,
 *      mueve el SCB->VTOR y salta con una pila nueva;
 *   3. a partir de ese salto el modulo es dueño de TODA la radio. El
 *      firmware principal ya no esta, y no vuelve hasta el siguiente
 *      reinicio.
 *
 * Y es asi porque la alternativa -convivir- obliga a congelar una ABI
 * entera entre las dos piezas. Aqui no hay ABI: el modulo no llama a una
 * sola funcion del firmware.
 *
 * POR QUE NO PUEDE HACER UN BUCLE DE ARRANQUE, que es lo unico que de
 * verdad puede dejar la radio inservible: la marca SE CONSUME -se pone a
 * cero- ANTES de leer un solo byte del disco. Un modulo corrupto, o uno
 * que se estrelle nada mas saltar, se lleva por delante ESE arranque y
 * nada mas: el siguiente ya no encuentra marca y la radio sube normal.
 * Ademas se exige que la causa del reinicio sea SOFTWARE (ver
 * reset_causa.h), asi que un encendido normal no entra aqui jamas.
 *
 * ----------------------------------------------------------------------
 * LO QUE AQUI SE HACE DISTINTO: EL MODULO NO SE ATA A UNA COMPILACION
 * ----------------------------------------------------------------------
 *
 * La forma evidente de que un modulo y su anfitrion encajen es atar el
 * modulo al CRC EXACTO de la imagen del firmware. Funciona y es segura,
 * pero tiene un precio que se paga TODOS LOS DIAS: cualquier recompilado
 * del firmware -un rotulo, un byte- invalida todos los modulos que haya
 * por ahi, y hay que rehacerlos.
 *
 * Y resulta que ese precio no hace falta pagarlo, porque lo unico que el
 * modulo coge del anfitrion son las TIPOGRAFIAS, por direccion absoluta.
 * El CRC estaba ahi para una cosa concreta: al recompilar, las fuentes se
 * mueven de sitio.
 *
 * O sea que el problema no era "esta es otra compilacion", sino "no se
 * donde han quedado las fuentes". Y eso se contesta con una TABLA en una
 * direccion fija, que es lo que hay mas abajo. Con la tabla, el modulo
 * deja de preguntar "¿eres exactamente la imagen con la que me
 * compilaron?" y pasa a preguntar "¿eres una version igual o posterior a
 * la que necesito?", que es la pregunta que de verdad importa.
 *
 * LO QUE NO SE QUITA: el CRC32 del modulo CONSIGO MISMO. Ese no es
 * emparejamiento, es integridad, y sin el un fichero copiado a medias se
 * ejecuta. Se queda.
 */

/*
 * ----------------------------------------------------------------------
 * LA TABLA DEL ANFITRION
 * ----------------------------------------------------------------------
 *
 * DONDE ESTA Y POR QUE AHI. En _app_base + 0x210, o sea 0x08008210, y la
 * clava el enlazador con una seccion propia en los dos .ld.
 *
 * El razonamiento es el mismo que puso la cabecera de imagen en +0x200:
 * en toda la imagen solo hay DOS cosas en direcciones absolutas, el
 * vector de interrupciones (que ocupa 428 bytes y tiene un ASSERT que lo
 * ata por debajo de 0x200) y la cabecera de 16 bytes en +0x200. O sea que
 * +0x210 es el primer hueco fijo que queda, y queda pegado a lo unico que
 * ya estaba pinchado con un alfiler.
 *
 * Que este DENTRO de la imagen y no en un sector aparte tambien importa:
 * la cabecera de imagen lleva longitud y CRC32 de todo, asi que la tabla
 * la avala el mismo CRC que avala el firmware. Una tabla en un sector
 * suelto seria un dato mas que nadie comprueba.
 *
 * QUE LLEVA DELANTE, Y PARA QUE SIRVE CADA COSA:
 *
 *   +0x00  magia      0x4C424154  ("TABL" leido en un volcado)
 *   +0x04  contrato   la version de ESTA TABLA. Ver la regla de abajo.
 *   +0x08  firmware   la version del firmware que corre, como numero
 *                     comparable: la V6.91 es el 691
 *   +0x0C  n          cuantas entradas vienen detras
 *   +0x10  entradas, n punteros
 *
 * LA REGLA DEL CONTRATO, que es la que hace que esto valga la pena:
 *
 *   A LA TABLA SOLO SE LE AÑADE POR EL FINAL. Nunca se reordena, nunca
 *   se quita una entrada, y nunca se cambia lo que significa una que ya
 *   esta.
 *
 * Mientras se cumpla, un modulo viejo sigue valiendo sin tocar nada: pide
 * las entradas que conoce, que siguen donde estaban, y el campo `n` le
 * dice cuantas hay por si quiere mirar si existen las nuevas. Por eso
 * AÑADIR NO SUBE `contrato`.
 *
 * `contrato` solo sube si algun dia hay que romper esa regla. Subirlo
 * invalida de golpe todos los modulos que pidan menos, que es
 * exactamente lo que tiene que pasar cuando el significado de una entrada
 * cambia debajo de sus pies.
 */
#define MODULO_TABLA_MAGIA   0x4C424154UL   /* "TABL" en un volcado */
#define MODULO_TABLA_DIR     0x08008210UL   /* lo clava el enlazador */

/* Version del CONTRATO. Ver la regla de arriba antes de tocar esto. */
#define MODULO_CONTRATO      1U

/*
 * LA VERSION DEL FIRMWARE COMO NUMERO, SIN ESCRIBIRLA A MANO.
 *
 * config.h la lleva en dos cadenas -"6" y "91"- porque lo que hace con
 * ella es pintarla. Aqui hace falta para COMPARARLA, asi que hay que
 * sacar el numero de los caracteres.
 *
 * Y se saca aqui, de las mismas dos cadenas, en vez de poner un 691 al
 * lado: un numero escrito a mano se queda viejo el dia que alguien sube
 * la version y no se acuerda de este fichero, y entonces los modulos
 * empiezan a rechazarse (o a aceptarse) por una version que no es la que
 * corre.
 *
 * config.h ya exige con un _Static_assert que CONFIG_FW_MENOR lleve dos
 * cifras, asi que las posiciones de abajo son firmes.
 *
 * POR QUE NO HAY UN _Static_assert AQUI COMPROBANDO QUE SALE 691: porque
 * indexar una cadena literal NO es una expresion constante de las que
 * valen en un _Static_assert, aunque el compilador la resuelva de sobra
 * en el inicializador de una variable estatica (que es donde se usa).
 * Quien comprueba que el numero sale bien es el banco de la tabla.
 */
#define MODULO_FW_NUM \
    ((uint32_t)((uint32_t)(CONFIG_FW_MAYOR[0] - '0') * 100U + \
                (uint32_t)(CONFIG_FW_MENOR[0] - '0') *  10U + \
                (uint32_t)(CONFIG_FW_MENOR[1] - '0')))

/*
 * LAS ENTRADAS. Las cuatro primeras son las tipografias de interfaz, que
 * son las unicas que un modulo ha necesitado hasta hoy; detras van las dos
 * de numeros, que este arbol ya tiene enlazadas de todas formas.
 *
 * ESTE ORDEN NO SE TOCA. Añadir al final, y nada mas.
 *
 *
 * LA DE LA LLUVIA NO ESTA, Y NO ES UN OLVIDO - 10/12/2026.
 *
 * Estuvo, y costo 5.592 bytes. Puse font_rain_16 aqui escribiendo que
 * "añadirlas cuesta doce bytes", y eso era FALSO: doce bytes son los tres
 * punteros, pero un puntero a un dato que no usa nadie mas lo resucita
 * entero. La lluvia se saco de esta flash el 17/10 precisamente por
 * grande -vive en BD.BIN, en la zona alta, y splash_fuente.c la lee de
 * ahi-, asi que nombrarla aqui la traia de vuelta: la MISMA fuente, dos
 * veces, una de ellas sin que la leyera nadie.
 *
 * Medido, no supuesto: quitar esta entrada devolvio 5.592 bytes.
 *
 * O sea que esta tabla tiene una regla que no es obvia: SOLO se exporta
 * lo que el firmware ya usa por su cuenta. Exportar algo que no usa nadie
 * no cuesta un puntero, cuesta el dato entero.
 *
 * Un modulo que quiera la lluvia la carga de BD.BIN como hace la radio.
 * Ver splash_fuente_carga().
 */
#define MODULO_T_FONT_UI_11    0U
#define MODULO_T_FONT_UI_14    1U
#define MODULO_T_FONT_UI_14B   2U
#define MODULO_T_FONT_UI_18B   3U
#define MODULO_T_FONT_NUM_20   4U
#define MODULO_T_FONT_NUM_44   5U
#define MODULO_TABLA_N         6U

typedef struct {
    uint32_t    magia;
    uint32_t    contrato;
    uint32_t    firmware;
    uint32_t    n;
    const void *dato[MODULO_TABLA_N];
} modulo_tabla_t;

extern const modulo_tabla_t modulo_tabla;

/*
 * ----------------------------------------------------------------------
 * LA CABECERA DEL MODULO
 * ----------------------------------------------------------------------
 *
 * En el mismo sitio que la de la imagen del firmware -desplazamiento
 * 0x200 dentro del fichero, justo detras de la tabla de vectores del
 * modulo- y por el mismo motivo: un sitio fijo al que llegar sin saber
 * cuanto mide el vector.
 *
 *   +0x00  magia      MODULO_MAGIA. No es la de la imagen del firmware:
 *                     un UPDATE.BIN copiado por error a la carpeta Mod
 *                     tiene que rebotar aqui y no parecerse a un modulo.
 *   +0x04  total      bytes del fichero entero
 *   +0x08  crc32      de esos bytes, con ESTE campo contado como cero
 *   +0x0C  fw_min     version minima de firmware que el modulo necesita
 *                     (677, 691...). Es un SUELO, no una igualdad.
 *   +0x10  contrato   version de la tabla que el modulo necesita
 *
 * SE ACEPTA SI, Y SOLO SI, las cinco cosas:
 *   - la magia cuadra;
 *   - `total` dice lo que el fichero mide de verdad;
 *   - el CRC32 cuadra (esto es lo que caza un fichero a medias);
 *   - MODULO_FW_NUM >= fw_min;
 *   - MODULO_CONTRATO >= contrato.
 */
#define MODULO_MAGIA         0x314C444DUL   /* "MDL1" en un volcado */
#define MODULO_CAB           0x200U         /* donde empieza la cabecera */
#define MODULO_CAB_BYTES     20U

#define MODULO_CAB_MAGIA     (MODULO_CAB + 0x00U)
#define MODULO_CAB_TOTAL     (MODULO_CAB + 0x04U)
#define MODULO_CAB_CRC       (MODULO_CAB + 0x08U)
#define MODULO_CAB_FWMIN     (MODULO_CAB + 0x0CU)
#define MODULO_CAB_CONTRATO  (MODULO_CAB + 0x10U)

/*
 * DONDE SE MONTA EL MODULO Y CUANTO PUEDE MEDIR.
 *
 * Base 0x20000000: el principio de la SRAM, que es donde tiene que caer
 * su tabla de vectores para poder apuntar ahi el VTOR.
 *
 * EL TOPE SON 64 kB, Y EL NUMERO NO ES REDONDO POR CASUALIDAD. El fichero
 * hay que tenerlo ENTERO y comprobado en algun sitio ANTES de empezar a
 * escribir en 0x20000000, porque ahi es donde viven los datos del
 * firmware que todavia esta corriendo. El unico sitio de esta radio donde
 * caben 64 kB de una pieza es g_ft8_shared_ram (ver ft8_shared_ram.h:
 * 66.256 bytes, el reparto que comparten la cascada, FT8 y HFDL), que en
 * este punto del arranque no la ha estrenado nadie todavia.
 *
 * O sea: el tope no es una opinion sobre cuanto deberia medir un modulo,
 * es el tamaño del unico cubo prestado que hay. Y por eso modulo.c lleva
 * un _Static_assert que lo comprueba: si alguien encoge esa union, el
 * compilador lo dice aqui y no la radio alli.
 *
 * El modulo, UNA VEZ ARRANCADO, no esta limitado a estos 64 kB: es dueño
 * de toda la RAM y puede poner su .bss donde quiera. El tope es del
 * FICHERO, no del programa.
 *
 * LO QUE EL MODULO NO PUEDE TOCAR: los 32 bytes de 0x2002FFE0 a
 * 0x2002FFFF, que son la marca. Es el ultimo trozo de los 192 kB que
 * tienen TODAS las variantes de esta radio, y tiene que seguir en pie
 * mientras el modulo corre para poder pedir otra cosa al reiniciar.
 */
#define MODULO_BASE          0x20000000UL
#define MODULO_TOPE          (64U * 1024U)

/*
 * La pila inicial que se exige en la primera palabra del fichero.
 *
 * Es la misma que exige el cargador de arranque a la imagen del
 * firmware, y por el mismo motivo: es la comprobacion mas barata que
 * existe de "aqui dentro hay algo con pinta de programa". Una zona de
 * flash recien borrada (0xFFFFFFFF) no la pasa, y un fichero de datos
 * cualquiera tampoco.
 */
#define MODULO_SP            0x10010000UL

/*
 * Cuantas entradas tiene la tabla de vectores que se revisa: 16 del
 * nucleo mas 91 del chip. Son las mismas 107 del vector de este firmware
 * -428 bytes, ver el ASSERT del enlazador-, o sea todas las ranuras que
 * de verdad se pueden ocupar.
 */
#define MODULO_VECTORES      107U

/*
 * ----------------------------------------------------------------------
 * LA API
 * ----------------------------------------------------------------------
 */

/*
 * COMPRUEBA UN MODULO YA LEIDO EN MEMORIA. 1 si vale, 0 si no.
 *
 * `cab` apunta al principio del FICHERO (o sea a su tabla de vectores, no
 * a la cabecera) y `total` son los bytes que se han leido de verdad.
 *
 * No toca hardware a proposito: es la unica pieza de todo esto que se
 * puede medir sin la radio delante, y por eso se mide entera en el PC.
 */
uint8_t modulo_vale(const uint8_t *cab, uint32_t total);

/*
 * PIDE UN MODULO Y REINICIA. No vuelve.
 *
 * `nombre` son los once bytes crudos del 8.3 tal como los devuelve
 * spi_flash_mod_lista() en spi_mod_t.nombre. Se guarda el NOMBRE y no el
 * cluster porque entre esta llamada y el arranque siguiente hay un
 * reinicio entero, y un cluster apuntado antes del reinicio es un numero
 * sobre un disco que el usuario ha podido cambiar por el camino.
 */
void modulo_pide(const char *nombre);

/*
 * EL ARRANQUE. Lo llama main() una vez, pronto, y casi siempre vuelve en
 * seguida sin hacer nada (no hay marca que valga).
 *
 * DONDE VA LA LLAMADA, que es lo unico delicado de enchufar esto:
 *
 *   - DESPUES de reset_causa_mira(), porque se exige que el reinicio sea
 *     por software y esa es la unica que lo sabe;
 *   - DESPUES de spi_flash_init(), que es de donde sale el fichero;
 *   - DESPUES de systick_delay_init(), porque el aviso de la pantalla se
 *     mide con g_msticks;
 *   - y ANTES de que arranquen el audio, el USB, los DMA y la cascada.
 *     Esto NO es por elegancia: a partir del salto el modulo pisa toda la
 *     RAM, y un DMA en marcha apuntando a donde ya no hay lo que habia
 *     escribe por su cuenta mientras el modulo corre.
 *
 * El sitio que cumple las cuatro es justo detras de spi_flash_init().
 */
void modulo_arranca(void);

#endif /* MODULO_H */
