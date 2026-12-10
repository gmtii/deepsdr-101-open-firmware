#ifndef LO_GEN_GD32_H
#define LO_GEN_GD32_H

#include <stdint.h>

/*
 * LA ARITMETICA, APARTE DEL HARDWARE - 09/10/2026.
 *
 * Todo lo que decide donde cae el oscilador y si la cuadratura es exacta son
 * estas dos cuentas, y estaban enterradas dentro de lo_gen_gd32_set_freq(),
 * que no se puede compilar fuera de la radio: arrastra gd32f4xx.h y los
 * registros del temporizador. Asi que no habia forma de medirlas.
 *
 * Puestas aqui como `static inline`, el .c las usa y sim/logen.c las compila
 * tal cual, sin tocar el hardware ni duplicar una linea. Es el mismo reparto
 * que sim/cw_sintetiza.h, y por la misma razon: el fichero que dice que
 * compila cada banco es uno de los que el puente del disco no deja escribir.
 *
 * TIMER2CLK: SYSCLK=199,68 MHz, APB1_PSC=4 -> PCLK1=49,92 -> TIMER2CLK=2x
 * PCLK1 = 99,84 MHz. En modo conmutacion el periodo de SALIDA son DOS
 * periodos del contador, de ahi el 2.
 */
#define LO_GEN_TIMER_CLK_HZ 99840000UL
#define LO_GEN_CUENTAS_MAX  65536UL   /* ARR es de 16 bits: ARR+1 <= 65536 */

/* Lo que sale de verdad con un periodo de `cuentas` cuentas de contador. */
static inline uint32_t lo_gen_gd32_hz_de(uint32_t cuentas)
{
    return (cuentas != 0UL) ? (LO_GEN_TIMER_CLK_HZ / (2UL * cuentas)) : 0UL;
}

/*
 * El periodo del contador (= ARR+1) para una frecuencia pedida. SIEMPRE PAR:
 * la cuadratura se hace poniendo el segundo canal a `cuentas/2` del primero,
 * que es un cuarto del periodo de salida, y esa division es entera. Con el
 * periodo par sale un cuarto EXACTO; con impar se queda media cuenta corto y
 * los 90 grados salen con 90/cuentas grados de error -46,6 dB de rechazo de
 * imagen en el peor caso del rango-. Forzarlo a par dobla el escalon de
 * frecuencia, y eso ya no importa: desde V4.10 el desplazamiento digital se
 * calcula contra la frecuencia REAL, asi que el NCO se come el redondeo.
 */
static inline uint32_t lo_gen_gd32_cuentas(uint32_t freq_hz)
{
    uint32_t n;

    if (freq_hz == 0UL) { return 0UL; }
    n = (LO_GEN_TIMER_CLK_HZ + freq_hz) / (2UL * freq_hz);
    if (n < 2UL) { n = 2UL; }
    if ((n & 1UL) != 0UL) {
        /* al par mas cercano en FRECUENCIA, no al de abajo siempre */
        uint32_t menos = (n > 2UL) ? (n - 1UL) : (n + 1UL);
        uint32_t mas   = n + 1UL;
        uint32_t fa = lo_gen_gd32_hz_de(menos);
        uint32_t fb = lo_gen_gd32_hz_de(mas);
        uint32_t da = (fa > freq_hz) ? (fa - freq_hz) : (freq_hz - fa);
        uint32_t db = (fb > freq_hz) ? (fb - freq_hz) : (freq_hz - fb);

        n = (da <= db) ? menos : mas;
    }
    return n;
}

/*
 * GD32-GENERATED QUADRATURE LO, added 01/09/2026 - per the project
 * owner: the MS5351 (Si5351 clone) doesn't hold reliable I/Q
 * quadrature on real hardware below 5MHz (both its own techniques -
 * see ms5351.h's comment on the >=4.8MHz phase-offset-register scheme
 * and the <4.8MHz fractional low-band trick - are either out of range
 * or explicitly flagged as "NOT bench-confirmed... PLL FEEDBACK
 * MULTIPLIER WARNING" for anything much below ~1MHz).
 *
 * 23/09/2026: esa segunda mitad ya no es cierta. El truco de banda
 * baja del MS5351 SI aguanta la cuadratura a 955 kHz en esta placa,
 * medido con una emisora de onda media y su imagen ausente del
 * panadaptador - ver el parrafo "CONFIRMADO EN LA PLACA" de ms5351.h.
 * O sea que la franja entre LO_GEN_CROSSOVER_HZ y 4,8 MHz, que este
 * comentario daba por dudosa, funciona. Esto NO cambia nada de lo que
 * hace este modulo (sigue cubriendo solo por debajo de 300 kHz, por la
 * razon de resolucion que se explica justo debajo, que es
 * independiente); cambia por que se creia que hacia falta. This board's
 * own designer anticipated exactly that limitation: PA6/PA7 route to
 * the SAME physical nets as the MS5351's CLK0/CLK1 outputs (through
 * 100-ohm series resistors - see main.c's boot-time Hi-Z comment),
 * meaning the GD32 itself can drive the QSD's LO directly whenever the
 * MS5351's own outputs are put into Hi-Z.
 *
 * WHY ONLY A NARROW LOW SLICE, NOT THE WHOLE <5MHz RANGE: a plain
 * hardware-timer square wave has a frequency-dependent tuning
 * resolution of roughly 4*f^2/TIMERCLK per usable step of the timer's
 * period register - the toggle halves it and forcing the period EVEN
 * (see lo_gen_gd32_cuentas) doubles it twice over. At TIMERCLK=99.84MHz
 * that is already ~3.6kHz right at LO_GEN_CROSSOVER_HZ (300kHz) and gets
 * rapidly worse above that (~10kHz at 500kHz, hundreds of kHz by 5MHz).
 * (This paragraph said f^2/TIMERCLK, ~900Hz and ~5kHz - a factor of four
 * out; corrected 27/10/2026.) - nowhere near usable for
 * tuning. A true DDS (fine-grained phase accumulator via a fast
 * interrupt) would need an interrupt rate many times the output
 * frequency - completely infeasible up toward 5MHz on this MCU, and a
 * fractional/dithered divider risks audible spurs right in the bands
 * that matter most. So this module is deliberately narrow-scoped: it
 * only replaces the MS5351 for the bottom slice (below
 * LO_GEN_CROSSOVER_HZ) where a plain timer's resolution is still
 * usable (a few hundred Hz) AND where the MS5351's own low-band trick
 * is simultaneously at its LEAST confident (see the warning cited
 * above) - the two constraints happen to point at the same slice.
 * Everything from LO_GEN_CROSSOVER_HZ up to 5MHz (and above) is
 * UNCHANGED, still handled by ms5351_set_lo_freq() exactly as before -
 * this module does not attempt to fix the MS5351's reliability in that
 * middle zone.
 *
 * PIN MAPPING (01/09/2026, corrected - see this file's own history):
 * PA6=TIMER2_CH0, PA7=TIMER2_CH1, both AF2 - confirmed directly
 * against this board's real GD32F450 pin-function datasheet table
 * (the project owner supplied the actual row for PA6/PA7, not the
 * generic STM32F4-family guess this module started from - TIMER3 was
 * the WRONG timer entirely on this specific chip). These two pins'
 * ONLY other timer-output alternates are TIMER0_BRKIN (an input, not
 * usable) / TIMER12_CH0 for PA6, and TIMER0_CH0_ON (a complementary
 * output tied to TIMER0's OWN channel 0, not an independent
 * frequency) / TIMER13_CH0 for PA7 - i.e. TIMER2_CH0/CH1 is the ONLY
 * combination on these exact two pins where both channels share one
 * counter, which this technique depends on. TIMER2 was, until this
 * same date, fully committed to generating MCLK (gd32_i2s_mclk_
 * timer_start(), also TIMER2_CH0, output on PC6 instead) - freed up by
 * disabling that call in main.c as a real-hardware experiment, once
 * aic3204.c's own capture-based finding (the codec's PLL derives
 * CODEC_CLKIN from BCLK, not MCLK) suggested it was never actually
 * needed - see main.c's boot sequence comment for the full story and
 * how to revert if disabling MCLK turns out to matter after all.
 *
 * TECHNIQUE: both TIMER2 channels in TIMER_OC_MODE_TOGGLE with STATIC
 * (non-updating) compare values, offset from each other by exactly
 * half the counter's own period. A channel in toggle mode flips its
 * output once per counter period (whenever the counter reaches that
 * channel's fixed CCR value) - with CCR held constant, consecutive
 * toggles are always exactly (ARR+1) counts apart, so the result is a
 * PERFECT square wave at half the counter's rollover rate, regardless
 * of where in [0,ARR] that channel's CCR sits. Offsetting channel 2's
 * CCR from channel 1's by (ARR+1)/2 - half a COUNTER period, which is
 * a quarter of the resulting (2x longer) OUTPUT period - gives a
 * genuine, perfectly phase-locked 90-degree quadrature relationship
 * between the two outputs, entirely in hardware, with ZERO CPU/
 * interrupt/DMA involvement after setup (no drift is even possible -
 * both channels toggle off the exact same free-running counter).
 *
 * *** PHASE-SENSE - see lo_gen_gd32_set_freq()'s own comment in the .c
 * file for the full back-and-forth *** - which physical pin (PA6 or
 * PA7) needs to be the LEADING channel to match the QSD's expected
 * I/Q sense went through two real-hardware-driven fixes the same day:
 * first swapped away from PA6/CLK0-leads (based on re-decoding the
 * Si5351/MS5351 PHOFF register semantics, confirmed via SSB sideband
 * sense above/below 5MHz), then swapped BACK to PA6/CLK0-leading
 * after a direct external-generator phase measurement of this
 * module's own output (below the 300kHz crossover) showed the first
 * swap had it backwards specifically here. Currently: PA6 (CLK0's
 * net) leads, PA7 (CLK1's net) lags - CH1 gets CCR=0, CH2 gets
 * CCR=half in lo_gen_gd32_set_freq(). NOT yet re-confirmed whether
 * SSB sideband sense below 300kHz still agrees with this after the
 * second swap - see that function's comment for what to check if it
 * doesn't.
 */

/* Anything below this tunes via this module; anything at or above it
 * keeps using ms5351_set_lo_freq() exactly as before - a single,
 * easily-adjusted crossover point. 300kHz chosen as the point where a
 * plain timer's resolution (~3.6kHz/step here - see above; this said
 * ~900Hz, which is the number this choice was argued on) is still
 * workable for LW/lower MW once the NCO absorbs the rounding (since
 * V4.10 the digital offset is computed against the REAL frequency, so
 * the dial does not inherit the step) - but on its own 3.6kHz is over a
 * third of a 9kHz AM channel, not a tenth. Not intended for SSB work. Revisit after bench-testing both the
 * generator's actual resolution/cleanliness and how far up the
 * MS5351's own low-band trick can be trusted on this board. */
#define LO_GEN_CROSSOVER_HZ 300000UL

/*
 * One-time GPIO/timer clock enable - safe to call once at boot,
 * before the first tune. Does NOT touch PA6/PA7's mode (main.c's own
 * boot sequence already puts them in explicit Hi-Z input - see its
 * comment) and does NOT start the timer - lo_gen_gd32_set_freq() does
 * both, only the first time it's actually needed.
 */
void lo_gen_gd32_init(void);

/*
 * Configures PA6/PA7 as TIMER2 AF2 quadrature outputs (if not already)
 * and (re)programs the timer for freq_hz - see this header's own
 * comment for the technique. Uses the timer's shadow/preload
 * mechanism where practical to avoid a glitch on a live frequency
 * change. Returns 1 on success, 0 if freq_hz is out of this module's
 * representable range (shouldn't happen in practice within its
 * intended <300kHz scope - TUNE_MIN_HZ minus DEMOD_IF_OFFSET_HZ, the
 * lowest real LO frequency this project ever asks for, is nowhere
 * near this module's actual floor).
 */
uint8_t lo_gen_gd32_set_freq(uint32_t freq_hz);

/*
 * Stops the timer and returns PA6/PA7 to the exact same Hi-Z input
 * state main.c's boot sequence originally left them in - call this
 * when retuning back up to/past LO_GEN_CROSSOVER_HZ, before
 * ms5351_set_lo_freq() takes back over. Note: as of 01/09/2026,
 * ms5351_set_lo_freq() DOES now always re-assert the MS5351's own
 * output-enable mask on its next call after a disable (a real gap
 * fixed alongside implementing ms5351_lo_disable() itself - see both
 * their comments in ms5351.c) - so no separate MS5351-side re-enable
 * call is needed there either; this function only needs to undo what
 * THIS module did (stop the timer, release PA6/PA7 back to Hi-Z).
 */
/*
 * QUE SALE DE VERDAD, Y QUE SE PIDIO. El periodo del temporizador es un
 * numero entero de cuentas, asi que lo que sale es TIMERCLK/(2*(ARR+1)) y
 * lo pedido se redondea a ese escalon -117 Hz a 54 kHz; el periodo va
 * forzado a par y eso dobla el escalon, aqui ponia la mitad. 27/10/2026-.
 * Los dos numeros
 * salen en la fila "Cuadratura I/Q" de Informacion cuando manda este
 * generador, o sea por debajo de 300 kHz: antes ahi solo ponia "GD32,
 * PA6/PA7" y la radio no decia donde tiene el oscilador. Devuelven 0 con el
 * generador parado.
 */
uint32_t lo_gen_gd32_real_hz(void);

/*
 * EL SENTIDO DE LA CUADRATURA, A MANO.
 *
 * Ver el comentario gordo del .c: el arranque de la cuadratura ya no es
 * aleatorio, pero DETERMINISTA NO QUIERE DECIR CORRECTO - desde el
 * firmware se puede quitar el azar y no se puede medir en que sentido
 * queda sin un generador delante. Esto lo invierte: cambia cual de los dos
 * canales lleva el comparador en cero, o sea I/Q por Q/I.
 *
 * Si por debajo de 300 kHz la radio recibe en la imagen -se oye lo que hay
 * a dos veces el desplazamiento por debajo de donde dice el dial- se toca
 * esto una vez y se queda. SE GUARDA en los ajustes, porque es una
 * propiedad de la placa y no una prueba.
 */
uint8_t lo_gen_gd32_invertido(void);
void    lo_gen_gd32_invierte(uint8_t si);
uint32_t lo_gen_gd32_pedido_hz(void);

void lo_gen_gd32_stop(void);

/*
 * ======================================================================
 * EL OSCILADOR PARADO A PROPOSITO: MUESTREO DIRECTO - 07/12/2026.
 * ======================================================================
 *
 * Todo lo de arriba existe para generar una cuadratura por debajo de 300
 * kHz. Esto hace lo contrario: PARA el temporizador y deja PA6 y PA7
 * QUIETAS, cada una en el nivel que digan los dos bits de `estado` -bit 0
 * manda PA6, bit 1 manda PA7-. Sin conmutacion no hay mezcla, y la antena
 * llega al convertidor en banda base. La sintonia pasa a hacerse entera en
 * el procesador. La regla de cuando toca esta en User/vlf.h.
 *
 * *** ANTES DE LLAMAR A ESTO HAY QUE HABER APAGADO EL MS5351. ***
 *
 * No es una recomendacion. PA6/PA7 van a las mismas mallas fisicas que
 * CLK0/CLK1 del MS5351, a traves de dos resistencias de 100 ohmios -es lo
 * que hace posible todo este modulo, y esta contado en la cabecera de
 * arriba-. Poner aqui una salida fija con el MS5351 todavia excitando esas
 * lineas deja dos excitadores sobre el mismo nodo: el nivel que le llega al
 * mezclador no es ninguno de los dos y desde el firmware no hay forma de
 * notarlo. La secuencia correcta es la que ya usa apply_lo_tune() en main.c
 * al cruzar a este generador:
 *
 *     if (!ms5351_lo_disable()) { no seguir; }
 *     lo_gen_gd32_directo(estado);
 *
 * Y si ms5351_lo_disable() devuelve cero -el I2C no ha contestado- NO se
 * sigue, por lo mismo que alli: mas vale quedarse como se estaba que
 * pinchar una salida encima de otra.
 *
 * PARA VOLVER: lo_gen_gd32_set_freq() ya deshace esto solo -desde el
 * 07/12/2026 rehace la configuracion entera de las patillas cuando no venia
 * de estar corriendo-, y lo_gen_gd32_stop() las devuelve a la alta
 * impedancia de siempre para que mande el MS5351.
 *
 * *** LAS CUATRO COMBINACIONES ESTAN ABIERTAS PORQUE NO SE SABE CUAL ES
 * LA BUENA. *** Cual de los cuatro niveles deja pasar la antena depende del
 * cableado de los interruptores del mezclador y de en que sentido conducen
 * sin reloj; eso no se lee en ningun sitio, se prueba con una antena. Si
 * ninguna de las cuatro da señal, lo que esto habra demostrado es que el
 * camino analogico de esta placa no deja pasar VLF con los interruptores
 * quietos, que es una respuesta valida y tambien hay que poder obtenerla.
 *
 * Con el generador en directo, lo_gen_gd32_real_hz() y
 * lo_gen_gd32_pedido_hz() devuelven cero, igual que con el generador
 * parado: no hay ninguna frecuencia que enseñar.
 */
void lo_gen_gd32_directo(uint8_t estado);

/* 1 si el generador esta en el modo de arriba. Para la fila de Informacion
 * y para que main.c no tenga que llevar su propia copia del estado. */
uint8_t lo_gen_gd32_directo_puesto(void);

#endif
