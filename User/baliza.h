#ifndef BALIZA_H
#define BALIZA_H

#include <stdint.h>
#include "idioma.h"

/*
 * ======================================================================
 * LAS BALIZAS DEL NCDXF/IARU
 * ======================================================================
 *
 * Dieciocho estaciones repartidas por el mundo que transmiten POR TURNOS
 * en cinco frecuencias de HF. Cada una emite diez segundos en cada
 * frecuencia: su indicativo en CW y detras cuatro rayas, de 100 W, 10 W,
 * 1 W y 0,1 W. Cuando acaba, esa misma baliza se va a la frecuencia de
 * abajo y la siguiente entra donde ella estaba.
 *
 * PARA QUE SIRVE SABER QUIEN EMITE AHORA. En las cinco frecuencias hay
 * SIEMPRE una baliza, y en cada instante son cinco balizas DISTINTAS: o
 * sea, cinco puntos del mundo a la vez. Oir o no oir a cada una, y con
 * que rayas -la de 0,1 W son 30 dB menos que la de 100 W-, es una medida
 * de la propagacion que no depende de que haya alguien llamando CQ. Pero
 * solo vale si se sabe A QUIEN se esta oyendo, y eso no lo dice la radio:
 * lo dice el reloj. De ahi este fichero.
 *
 * EL CICLO SON TRES MINUTOS EXACTOS Y VA PEGADO AL UTC: empieza en los
 * minutos 0, 3, 6... de cada hora. 180 segundos entre 18 balizas son los
 * diez segundos de cada una, y cierra justo. No hay hueco ni solape que
 * repartir, y por eso la cuenta es una division y no una tabla.
 *
 * LA CUENTA ENTERA:
 *
 *     ranura = (segundos dentro del ciclo) / 10        -> 0..17
 *
 *     en 14,100 MHz emite la baliza de indice  ranura
 *     en 18,110 MHz                           (ranura - 1) mod 18
 *     en 21,150 MHz                           (ranura - 2) mod 18
 *     en 24,930 MHz                           (ranura - 3) mod 18
 *     en 28,200 MHz                           (ranura - 4) mod 18
 *
 * El "menos uno" por cada frecuencia es el turno: la que esta ahora en
 * 18 MHz es la que hace diez segundos estaba en 14 MHz. Como el desfase
 * -0 a 4- es siempre menor que 18, las cinco respuestas de un mismo
 * instante son cinco indices distintos. Eso lo comprueba el banco en los
 * 180 segundos del ciclo, no de palabra.
 *
 * EL TIEMPO ES `utc_seg`, SEGUNDOS DEL DIA EN UTC, 0..86399. Da igual que
 * se cuente desde la medianoche de hoy o desde otra: 86.400 es multiplo
 * de 180, asi que el ciclo cae en el mismo sitio todos los dias y la
 * cuenta no se entera del cambio de dia. Un valor fuera de rango -un
 * reloj sin poner en hora, una resta que se fue de madre- no rompe nada:
 * el resto de la division lo mete dentro, y lo que sale siempre indexa la
 * tabla. Aqui no hay divisiones por cero porque los dos divisores son
 * constantes del fichero.
 *
 * LO QUE ESTO NO HACE: no toca la radio. No sintoniza, no mide, no
 * decodifica el CW. Dice QUIEN emite y CUANTO le queda; sintonizar y
 * pintar es de quien llama.
 *
 * DE DONDE SALEN LOS LOCALIZADORES. Son los de la lista publicada, en
 * Maidenhead de seis caracteres. NO se guardan en grados: se guarda la
 * cadena y quien la necesite la pasa por mapa_loc_a_cent(), que es el
 * unico analizador de Maidenhead del firmware (ver mapa.h). La distancia
 * y el azimut desde el QTH propio se calculan como en mapa_eti.c, con la
 * misma formula; este fichero no repite esa matematica.
 */

/* Cuantas son. No es un tope que se pueda subir: el ciclo de 180 segundos
 * entre ranuras de 10 da exactamente 18, y la cuenta de arriba se apoya en
 * que los dos numeros encajen. */
#define BALIZA_N        18U

/* Cuantas frecuencias lleva el turno. */
#define BALIZA_FRECS     5U

/* Segundos de una ranura y del ciclo entero. */
#define BALIZA_RANURA_S 10U
#define BALIZA_CICLO_S  180U

/* Lo que mide el buffer de un indicativo y el de un localizador, con su
 * cero final. El indicativo mas largo de las dieciocho es VK6RBP, seis. */
#define BALIZA_CALL      8U
#define BALIZA_LOC       8U

/*
 * LA RANURA DEL CICLO, 0..17. Es la posicion dentro de los tres minutos,
 * y a la vez el indice de la baliza que esta en 14 MHz.
 */
uint8_t baliza_ranura(uint32_t utc_seg);

/*
 * QUIEN EMITE EN `frec_idx` EN ESE INSTANTE. Devuelve el indice de la
 * baliza, 0..17, con el que se leen baliza_call(), baliza_pais() y
 * baliza_loc().
 *
 * `frec_idx` es 0..4 en el orden de baliza_frec_hz(), o sea de 14 MHz a
 * 28 MHz. Un valor mayor se trata como el 0: devolver un indice invalido
 * obligaria a comprobarlo en cada sitio que pinte, y devolver una baliza
 * que no es se ve en la pantalla en cuanto se mira el reloj.
 */
uint8_t baliza_en(uint8_t frec_idx, uint32_t utc_seg);

/*
 * SEGUNDOS QUE LE QUEDAN A LA RANURA EN CURSO, de 10 a 1. Para la cuenta
 * atras o la barra que se vacia.
 *
 * Nunca vale 0: en el segundo en que empieza la ranura quedan los diez
 * enteros, y en el ultimo queda uno. Un cero querria decir "ya no emite
 * nadie", y eso no pasa nunca - cuando acaba una, entra la siguiente en
 * el mismo segundo.
 */

uint8_t baliza_resto_seg(uint32_t utc_seg);

/* La frecuencia de `frec_idx` en Hz, o 0 si se pasa del tope. */
uint32_t baliza_frec_hz(uint8_t frec_idx);

/*
 * LOS CAMPOS DE LA FILA `i`, o 0 si `i` se sale de la tabla. Las cadenas
 * viven en flash y no hay que liberarlas.
 *
 * El pais sale ya en el idioma puesto; el indicativo y el localizador no
 * se traducen, que son dato y no interfaz.
 */
const char *baliza_call(uint8_t i);
const char *baliza_pais(uint8_t i);
const char *baliza_loc(uint8_t i);

#endif /* BALIZA_H */
