#ifndef BANDERA_H
#define BANDERA_H

#include <stdint.h>
#include "gfx2.h"

/*
 * LAS BANDERAS DE LOS PAISES, LEIDAS DE BD.BIN - 05/12/2026.
 *
 * DE DONDE SALE ESTO. Un usuario del proyecto enseno su propia version
 * del firmware con banderas en la columna de pais de la lista de FT8 y en
 * el panel del mapa. La informacion ya estaba ahi -el pais se calcula
 * desde el 25/09/2026, ver dxcc.c-: lo unico que faltaba era pintarla.
 *
 * POR QUE NO VAN EN LA FLASH. Lo escaso en esta radio son los quince kilo
 * que quedan de flash interna; la zona alta tiene trescientos veintitres
 * libres. Meter veintinueve kilos de dibujos en el sitio apretado
 * teniendo el otro medio vacio no se sostiene.
 *
 * Asi que van como una seccion mas de BD.BIN, que es la misma puerta por
 * la que ya entra la fuente del arranque -ZA_TIPO_SPLASH-. No hay
 * mecanismo nuevo: el directorio de la zona alta ya reservaba cuatro
 * huecos y usabamos tres, asi que esto no cuesta ni un byte de SRAM de
 * mas en zona_alta.c.
 *
 * Y TRAE ALGO QUE NO ES UN DETALLE: las banderas pasan a ser DATOS, no
 * firmware. El dia que un pais cambie la suya se regenera el BD.BIN y el
 * usuario copia un fichero al pincho. Ni version nueva, ni CRC nuevo, ni
 * volver a grabar la radio.
 *
 * LO QUE ESTE FICHERO NO HACE, dicho pronto: no decide donde se pintan.
 * Eso es de quien dibuja la lista o el panel. Aqui solo esta "pinta la
 * bandera del pais N en estas coordenadas".
 */

#define BANDERA_ANCHO    24U   /* la de la columna de pais de la lista */
#define BANDERA_ALTO     16U
#define BANDERA_ANCHO_G  48U   /* la del panel del mapa */
#define BANDERA_ALTO_G   32U

#define BANDERA_CHICA     0U
#define BANDERA_GRANDE    1U

/*
 * Arranca. `lee` es quien sabe leer la flash de datos -en la radio
 * spi_flash_read, en el banco un fichero-, igual que en splash_fuente.c.
 *
 * `suma` es la de la tabla de prefijos de ESTA imagen, que la da
 * dxcc_suma_tabla(). Si no coincide con la que trae el fichero, no se
 * pinta ninguna bandera: ver el comentario de bandera_hay().
 *
 * Devuelve 1 si hay banderas utilizables.
 */
uint8_t bandera_abre(void (*lee)(uint32_t addr, uint8_t *buf, uint32_t len),
                     uint32_t suma);

/*
 * SI HAY BANDERAS, Y POR QUE PUEDE NO HABERLAS.
 *
 * El indice de pais es una POSICION en la tabla de dxcc.c. Si alguien
 * mete un pais por el medio y no regenera el BD.BIN, todas las banderas a
 * partir de ahi se corren una, y lo que sale no es un hueco: es la
 * bandera EQUIVOCADA en una lista que por lo demas acierta. Eso es peor
 * que no tener banderas, por lo mismo que una trama de ruido con su hora
 * delante es peor que una pantalla vacia.
 *
 * Por eso el fichero trae una suma de la tabla de prefijos y aqui se
 * compara con la de esta imagen. Si no cuadran, esto devuelve 0 y nadie
 * pinta nada. Quien dibuja tiene que preguntar antes y dejar la columna
 * como estaba, que es lo que hacia hasta hoy.
 */
uint8_t bandera_hay(void);

/*
 * Pinta la bandera del pais `pais` -el indice de dxcc_indice()- con su
 * esquina de arriba a la izquierda en (x, y). `tam` es BANDERA_CHICA o
 * BANDERA_GRANDE. Devuelve 0 si no se pinto.
 *
 * DOS DIBUJOS, NO UNO AMPLIADO, y el motivo es concreto. Ampliar por un
 * entero conserva las FRANJAS -el color es constante a lo largo del eje
 * que se estira, asi que no hay nada que interpolar- pero no inventa
 * detalle: un escudo ampliado sigue siendo la misma mancha, solo que mas
 * gorda. A 48x32 el escudo tiene silueta, las estrellas son de cinco
 * puntas de verdad y el canton britanico lleva sus diagonales rojas.
 *
 * Cuesta UNA lectura -192 bytes la chica, 768 la grande- y del orden de
 * cincuenta llamadas a gfx2_fill() en los dos casos: se pinta por tramos
 * de color igual, que en una bandera son tres o cuatro por fila, no pixel
 * a pixel.
 */
uint8_t bandera_pinta(gfx2_surf_t *s, int16_t x, int16_t y, uint8_t pais,
                      uint8_t tam);

#endif /* BANDERA_H */
