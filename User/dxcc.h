#ifndef DXCC_H
#define DXCC_H

#include <stdint.h>

/*
 * DE QUE PAIS ES UN INDICATIVO - 25/09/2026.
 *
 * LO QUE ESTO NO ES, dicho antes que nada: no es la lista DXCC. La de verdad
 * (cty.dat) son unas 340 entidades con cientos de rangos de prefijos y
 * excepciones por indicativo, y ocupa del orden de medio megabyte. En esta
 * radio quedan NUEVE kilobytes de flash. No cabe, y fingir que cabe seria
 * peor que no tenerla.
 *
 * Lo que es: los prefijos que de verdad se oyen desde Espana en HF, con el
 * nombre corto del pais. Acierta en la inmensa mayoria de lo que aparece en
 * una banda de FT8 y falla -diciendo que no sabe- en lo raro. Un hueco es
 * una respuesta honrada; un pais equivocado, no.
 *
 * COMO BUSCA: por prefijo mas largo primero. "EA8" tiene que ganarle a "EA",
 * o todas las Canarias saldrian como Espana peninsular.
 *
 * LO QUE NO MIRA:
 *  - Los sufijos de portable. "EA4ABC/P" sigue siendo Espana, y eso sale
 *    bien porque solo se mira el principio; pero "DL/EA4ABC" -prefijo de
 *    pais delante- saldria como Alemania, que es lo que el operador esta
 *    diciendo, asi que tambien vale.
 *  - Las excepciones por indicativo concreto, que en la lista de verdad son
 *    cientos.
 */

/* El pais de `indicativo`, o 0 si el prefijo no esta en la tabla. La cadena
 * devuelta vive en flash y no hay que liberarla. */
const char *dxcc_pais(const char *indicativo);

/* Lo que devuelve dxcc_indice() cuando el prefijo no esta. */
#define DXCC_SIN_PAIS 0xFFU

/*
 * El INDICE de pais de `indicativo`, o DXCC_SIN_PAIS. Es la misma
 * busqueda que dxcc_pais() -de hecho esa cuelga de esta- y existe porque
 * las banderas se guardan por indice; ver bandera.h.
 */
uint8_t dxcc_indice(const char *indicativo);

/*
 * Una suma de la tabla de prefijos, para atar el BD.BIN a ESTA imagen.
 * Ver el comentario de la funcion en dxcc.c.
 */
uint32_t dxcc_suma_tabla(void);

/*
 * El INDICE del pais que se llama `nombre` EN EL IDIOMA PUESTO, o
 * DXCC_SIN_PAIS. Es para quien guarda el renglon ya escrito y luego
 * necesita la bandera; ver el comentario de dxcc.c.
 */
uint8_t dxcc_de_nombre(const char *nombre);

/* Cuantos prefijos conoce. Lo usa la ventana de informacion y el banco. */
unsigned dxcc_cuantos(void);

/*
 * El prefijo de la fila `i`, o 0 si se pasa. Existe SOLO para los bancos:
 * con esto sim/dxcc_test.c puede recorrer la tabla entera y medir TODOS los
 * nombres en los dos idiomas, en vez de llevar una lista de los mas largos
 * escrita a mano - que es la clase de lista que se queda vieja el dia que se
 * anade un pais y nadie se entera.
 */
const char *dxcc_prefijo(unsigned i);

#endif /* DXCC_H */
