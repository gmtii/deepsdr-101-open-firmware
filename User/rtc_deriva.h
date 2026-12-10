/*
 * ======================================================================
 * LA DERIVA DEL CRISTAL DEL RELOJ, MEDIDA Y CORREGIDA SOLA - 18/11/2026
 * ======================================================================
 *
 * Pedido por el usuario que propuso RWM: "dos correcciones separadas un
 * dia dan una correccion que a partir de ahi arregla el error del reloj
 * automaticamente".
 *
 * Y hacia falta, porque la cabecera de rtc_hw.h ya lo decia sin que nadie
 * lo atendiera: el cristal de 32.768 Hz de esta placa se va "unas decenas
 * de ppm, segundos AL DIA". Treinta ppm son 2,6 segundos cada dia. Para
 * enseñar la hora da igual; para FT8 y WSPR, cuyas ranuras son de quince
 * segundos clavadas a UTC, no da igual en absoluto.
 *
 * LA IDEA, QUE ES VIEJA Y SENCILLA
 * --------------------------------
 * Cada vez que el reloj se pone en hora con una fuente buena -RWM, DCF77,
 * ALS162, el RDS o el teclado en punto- se sabe DOS cosas: la hora buena
 * y lo que el reloj marcaba un instante antes. La diferencia es todo lo
 * que el cristal se ha desviado desde la ULTIMA vez que se puso en hora.
 * Dividido por el tiempo transcurrido, eso es la deriva en ppm.
 *
 * Y una vez medida no hay que corregir nada a mano nunca mas: el RTC del
 * GD32 sabe corregirse solo -quita o añade pulsos en una ventana de 32
 * segundos, 0,95 ppm por paso- asi que la deriva se le mete al periferico
 * y el reloj deja de irse. Ver rtc_hw_deriva_pon().
 *
 * POR QUE ESTE FICHERO NO TOCA UN SOLO REGISTRO
 * ---------------------------------------------
 * Por lo mismo que rtc_cal.c: lo que vive dentro de rtc_hw.c no lo puede
 * mirar ningun banco, porque el simulador no tiene periferico al otro
 * lado. Aqui dentro son enteros, y los mide sim/rtcderiva.c compilando
 * ESTE fichero, no una copia.
 * ======================================================================
 */
#ifndef RTC_DERIVA_H
#define RTC_DERIVA_H

#include <stdint.h>

/*
 * CUANTO TIENE QUE PASAR ENTRE DOS PUESTAS EN HORA PARA QUE LA MEDIDA
 * VALGA. Doce horas, y el numero sale de la cuenta, no del gusto:
 *
 * el RTC se lee en SEGUNDOS ENTEROS -su calendario no da mas- asi que
 * cada medida trae hasta medio segundo de recorte. Medir una deriva de P
 * ppm con un error de E segundos pide E/P segundos de intervalo: con
 * medio segundo y queriendo distinguir 2 ppm hacen falta 250.000 s, o sea
 * tres dias. Con una semana se distinguen 0,8 ppm, que ya es el paso del
 * propio periferico.
 *
 * Y NO ES UN INTERVALO SUELTO: es el tiempo SUMADO entre todas las
 * puestas en hora -ver s_sum_s-, asi que se llega aunque se corrija el
 * reloj cada dia. Por eso la pantalla dice cuanto lleva sumado en vez de
 * pedir que no se toque.
 */
#define RTC_DERIVA_MIN_S     259200UL   /* tres dias */

/*
 * Y EL TOPE DE LO CREIBLE. Un cristal de reloj malo se va cien ppm; uno
 * que se fuera mil estaria roto y se notaria en todo lo demas. Una medida
 * por encima de esto no es el cristal: es que alguien puso mal la hora, o
 * que la fuente mintio. Se descarta Y SE VUELVE A ANCLAR, que es lo
 * importante: lo que no se puede es acumular una barbaridad.
 */
#define RTC_DERIVA_TOPE_X100  20000L   /* 200,00 ppm */

/* Lo que el periferico puede corregir, ver rtc_deriva_registro(). */
#define RTC_DERIVA_REG_X100   48000L   /* 480,00 ppm */

/* Por que una medida no se pudo usar. Sale en la pantalla. */
typedef enum {
    RTC_DERIVA_OK = 0,     /* medida buena, la deriva se ha actualizado */
    RTC_DERIVA_PRIMERA,    /* era el primer anclaje: no hay con que comparar */
    RTC_DERIVA_PRONTO,     /* ha pasado poco tiempo: ver RTC_DERIVA_MIN_S */
    RTC_DERIVA_RARA        /* sale demasiado: ver RTC_DERIVA_TOPE_X100 */
} rtc_deriva_r_t;

/* Lo olvida todo: ni deriva medida ni anclaje. */
void rtc_deriva_borra(void);

/* Pone la deriva que venia guardada de otro encendido, en centesimas de
 * ppm. Fuera de rango se recorta, que es lo que hace el periferico. */
void rtc_deriva_pon_x100(int32_t ppm_x100);

/* La deriva acumulada, en centesimas de ppm. Positiva = el reloj ADELANTA
 * y hay que frenarlo. */
int32_t rtc_deriva_x100(void);

/* Segundos al dia que eso son, x100, para enseñarlo sin coma flotante. */
int32_t rtc_deriva_sdia_x100(void);

/* Cuando fue el ultimo anclaje, y si lo hubo. */
uint8_t  rtc_deriva_hay_ancla(void);
uint32_t rtc_deriva_ancla_epoca(void);

/* Cuanto tiempo util lleva sumado para la proxima medida. Es lo que la
 * pantalla enseña para que se vea que esto avanza solo. */
uint32_t rtc_deriva_sumado_s(void);

/*
 * UN ANCLAJE. `epoca_s` es la hora BUENA en segundos desde 1970 y
 * `error_ms` lo que el reloj marcaba de mas (positivo = adelantaba).
 *
 * Devuelve que ha pasado con la medida. Pase lo que pase, el anclaje
 * queda puesto: la proxima medida se cuenta desde aqui.
 */
rtc_deriva_r_t rtc_deriva_ancla(uint32_t epoca_s, int32_t error_ms);

/*
 * La deriva traducida a lo que pide el registro de calibracion fina del
 * RTC: cuantos pulsos se quitan en la ventana (`cmsk`, 0..511) y si ademas
 * se añaden 512 (`mas`). Devuelve 0 si no cabe, y entonces no se toca
 * nada: un registro a medio poner descalibra mas que no calibrar.
 */
uint8_t rtc_deriva_registro(int32_t ppm_x100, uint16_t *cmsk, uint8_t *mas);

#endif /* RTC_DERIVA_H */
