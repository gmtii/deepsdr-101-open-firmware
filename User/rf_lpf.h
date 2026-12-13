#ifndef RF_LPF_H
#define RF_LPF_H

#include <stdint.h>

/*
 * RF front-end low-pass filter bank selector.
 *
 * The board has a 4-position input low-pass filter bank switched by
 * three GPIO lines: PA1, PA2, PA5. Truth table (bit order as listed,
 * PA1 PA2 PA5), per the board's documented behaviour:
 *
 *   range 1:   0 - 36 MHz   -> 0 1 0
 *   range 2:  37 - 60 MHz   -> 1 1 0
 *   range 3:  61 - 120 MHz  -> 0 0 0
 *   range 4: 121 - 180 MHz  -> 1 0 0
 *
 * Note that PA5 is 0 in all four positions: PA1/PA2 alone cover the
 * four combinations. PA5 is still driven (low) here in case it
 * selects some additional front-end function (bypass, attenuator,
 * an extra range...) not exercised by these four positions - if that
 * turns out to be the case, extend this module rather than leaving
 * the pin floating.
 *
 * rf_lpf_select() is called automatically from the MS5351 driver on
 * every tune, so the filter always tracks the LO frequency; there is
 * normally no need to call it by hand.
 */

/* Call once at startup, before the first tune: configures PA1, PA2
 * and PA5 as push-pull outputs and applies the range-1 (lowest)
 * filter as a safe default. */
void rf_lpf_init(void);
/* R8: three ordered switch thresholds in MHz; physical cutoffs unchanged. */
#define RF_LPF_DEFAULT (37UL | (61UL << 8) | (121UL << 16))
#define RF_LPF_EDGE(v, i) ((uint8_t)((v) >> (8U * (i))))
uint32_t rf_lpf_config(void);
uint8_t rf_lpf_active(void);
void rf_lpf_config_set(uint32_t value);
void rf_lpf_edit(uint8_t index, int32_t mhz);

/* Selects the filter range appropriate for `freq_hz`. Frequencies
 * above 180MHz clamp to range 4 (with a UART warning); the MS5351
 * quadrature tune tops out around 225MHz anyway. Returns the selected
 * range, 1..4. */
uint8_t rf_lpf_select(uint32_t freq_hz);

/*
 * EL TECHO DEL FILTRO QUE ESTA PUESTO AHORA MISMO, EN HERCIOS - 24/10/2026.
 *
 * Lo pide el avisador de armonicos: un armonico por encima de este numero
 * NO llega al mezclador, asi que nombrar la banda donde cae es un falso
 * positivo. Ver tope_rf_hz en armonico.h.
 *
 * Es el CORTE del filtro y no el borde del tramo de seleccion, que no son
 * lo mismo: el tramo 1 se elige hasta 36,999 MHz y el filtro corta en 36.
 * Ver el comentario de la tabla en rf_lpf.c. 26/10/2026.
 *
 * Devuelve 0 si todavia no se ha aplicado ningun filtro, Y TAMBIEN en la
 * zona del tercer armonico (ver rf_lpf_zona_arm() mas abajo): ahi el corte
 * del rango 4 no es el techo de lo que entra -la radio recibe de verdad
 * por encima de el- y dar ese numero taparia hasta el armonico con el que
 * se esta escuchando. Cero es, en los dos casos, "no hay techo que dar".
 */
uint32_t rf_lpf_tope_hz(void);

/*
 * LA CUARTA LINEA, PA5. Ver SET_X_LPF_PA5 en settings.h.
 *
 * Con esto puesto, PA5 sale alta en las cuatro posiciones del banco; con
 * esto quitado -lo de siempre- manda la tabla, que la deja baja en todas.
 * No esta documentado que hace: es para medirlo.
 */
void    rf_lpf_pa5_fuerza(uint8_t on);
uint8_t rf_lpf_pa5(void);

/*
 * FIJAR EL RANGO A MANO. 0 = automatico (lo de siempre), 1..4 = ese.
 *
 * Los cuatro tramos de la tabla estan documentados HASTA 180 MHz. Lo que
 * cada posicion hace POR ENCIMA no lo dice la documentacion de la placa,
 * y desde que el dial llega a 480 MHz por el tercer armonico esa es
 * justo la pregunta. Esto existe para contestarla midiendo.
 *
 * Fijate en que el rango 3 es "PA1=0 PA2=0", o sea las dos lineas bajas:
 * si alguna de las cuatro es el camino directo, la primera sospechosa es
 * esa. Pero es una sospecha, no un dato.
 */
void    rf_lpf_rango_fija(uint8_t r);
uint8_t rf_lpf_rango(void);

/*
 * LA ZONA DE ARRIBA, LA DEL TERCER ARMONICO - 06/12/2026.
 *
 * A rf_lpf_select() se le pasa siempre la frecuencia del OSCILADOR, y por
 * encima de 180 MHz el oscilador es UN TERCIO de lo que se esta oyendo
 * (ver "RECIBIR *POR* EL ARMONICO" en armonico.h). Dividido por tres, el
 * numero cae en el tramo de otra banda y la tabla elige un filtro que
 * corta justo lo que quieres oir.
 *
 * Con esto puesto se deja de elegir por frecuencia y se pone el rango 4,
 * que es el mas abierto de los cuatro, y rf_lpf_tope_hz() pasa a decir
 * "no se sabe" en vez de un techo de 180 MHz que ahi arriba es falso.
 *
 * Lo llama quien mueve el dial, que es el unico que sabe en que zona esta
 * la sintonia; desde el oscilador solo no se puede saber. El rango fijado
 * a mano sigue teniendo prioridad sobre esto.
 *
 * Se aplica en el acto, sin esperar a la proxima sintonia.
 */
void    rf_lpf_zona_arm(uint8_t on);

#endif /* RF_LPF_H */
