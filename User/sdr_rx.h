#ifndef SDR_RX_H
#define SDR_RX_H

#include <stdint.h>

/*
 * Captures RX samples from the AIC3204 ADC via the MAIN SPI1/I2S1
 * block (PB15=SD), using circular DMA.
 *
 * BLOCK ROLES SWAPPED (28/07/2026): this used to read from the
 * I2S1_ADD extension (PB14) - disassembly of the original firmware's
 * own I2S setup, combined with the GD32F4xx User Manual's DMA request
 * mapping table showing both directions exist as distinct
 * subperipheral options on the same DMA channels, showed the ORIGINAL
 * design uses the MAIN block for RX and the extension for TX - the
 * opposite of what this driver assumed for a long time. See the
 * comments in gd32_i2s.c's gd32_i2s_init_slave_192k() for the full
 * reasoning.
 *
 * DMA mapping: SPI1_RX -> DMA0, Channel 3, PERIEN[2:0]=000
 * (DMA_SUBPERI0). Confirmed against the GD32F4xx User Manual's DMA
 * request mapping table (Table 10-2, "Peripheral requests to DMA0").
 *
 * PING-PONG MODEL: a single circular buffer of 2*(active block size)
 * (stereo, 16-bit). When the DMA finishes the first half (HTF flag),
 * that half is complete and stable while the DMA writes into the
 * second half; when it completes the full circular round (FTF flag),
 * the second half is the one that's ready. sdr_rx_poll_block_iq()
 * tracks this and returns 0 if no new block is ready yet (non-blocking,
 * meant to be called from the main loop like the rest of this project).
 */

#define SDR_RX_BLOCK_SAMPLES     256U   /* AM/SSB/NFM's block size @ 96kHz -
                                          * was 128 @ 48kHz until AM/SSB/NFM moved
                                          * up to 96kHz for better RF coverage
                                          * (48kHz's Nyquist-adjacent span felt too
                                          * narrow) while keeping WFM's 192kHz path
                                          * untouched. Same 2.667ms/block either way
                                          * (256/96000 = 128/48000 exactly), so
                                          * everything timed off the BLOCK RATE
                                          * (squelch EMA, AGC-per-block reasoning,
                                          * display cadence) needed no changes -
                                          * only things timed off the raw SAMPLE
                                          * rate (DCB_R, AGC_RELEASE_*, CHF/ALPF/
                                          * NFM_CHF corner frequencies, the SSB
                                          * decimate/interpolate factor, DEMOD_IF_
                                          * OFFSET_HZ) needed recomputing - see
                                          * demod_am.c/demod_am.h for those. */
#define SDR_RX_BLOCK_SAMPLES_WFM 512U   /* WFM's block size @ 192kHz - reactivated
                                          * 05/08/2026 (was the ONLY rate this project
                                          * had before 04/08/2026's 48kHz move; see
                                          * demod_am.h's WFM note for why WFM alone
                                          * still needs the wider Nyquist window). */
#define SDR_RX_BLOCK_SAMPLES_MAX SDR_RX_BLOCK_SAMPLES_WFM /* 512 - the size any
                                          * SHARED buffer (this file's own raw
                                          * capture buffer, gd32_i2s.c's TX stream
                                          * buffer, the FFT/panadapter arrays in
                                          * fft.c/main.c) must be statically
                                          * allocated at, since whichever mode is
                                          * active determines how much of it is
                                          * actually used - see
                                          * sdr_rx_get_block_samples(). */

/* Starts the capture DMA at SDR_RX_BLOCK_SAMPLES (48kHz) - the boot
 * default, since AM is the default mode. Must be called AFTER
 * gd32_i2s_init_slave_192k() (needs SPI1/I2S1_ADD already initialized
 * and enabled). Runs the one-time RXORERR-clearing bring-up sequence
 * - NOT repeated by sdr_rx_reconfigure() below, which is a much
 * lighter "just change the block size" operation for an already-
 * running capture. */
void sdr_rx_init(void);

/*
 * Cleanly stops the capture DMA channel (disables, waits for CHEN to
 * actually drop) - call this BEFORE tearing down the I2S peripherals
 * for a rate change (see main.c's apply_demod_mode()). Safe to call
 * even if already stopped.
 */
void sdr_rx_stop(void);

/*
 * *** 05/08/2026, added for the "full reinit instead of live resync"
 * rewrite - see sdr_rx.c's own comment *** - the real bring-up logic:
 * sets the active block size (`block_samples` MUST be exactly
 * SDR_RX_BLOCK_SAMPLES or SDR_RX_BLOCK_SAMPLES_WFM), clears any stray
 * RXORERR, and arms DMA0/CH3. Call ONLY after gd32_i2s_init_slave(rate)
 * has already done a full teardown/rebuild of SPI1 for that same rate
 * - supersedes the old sdr_rx_reconfigure()+sdr_rx_start() pair, which
 * used to separately resync SPI1; that's now gd32_i2s_init_slave(rate)'s
 * job, done once, the same way for cold boot (sdr_rx_init(), which
 * just calls this with SDR_RX_BLOCK_SAMPLES) and every live switch.
 */
void sdr_rx_bringup(uint32_t block_samples);

/* Current active block size (SDR_RX_BLOCK_SAMPLES or
 * SDR_RX_BLOCK_SAMPLES_WFM) - what sdr_rx_poll_block_iq() and the
 * block hook actually deliver right now. Safe to poll anytime. */
uint32_t sdr_rx_get_block_samples(void);

/*
 * If a new complete block is available since the last call, copies
 * sdr_rx_get_block_samples() samples from the left ADC channel into
 * `i_out` and from the right ADC channel into `q_out`, already
 * de-interleaved, and returns 1. As of the byte-for-byte real capture
 * ported into aic3204_phase2_init(), left = I (IN2_L/IN2_R
 * differential) and right = Q (IN3_R/IN3_L differential) - see that
 * function's comments. If no new block is ready yet, returns 0 and
 * leaves both buffers untouched. Non-blocking. CALLER'S BUFFERS must
 * be at least SDR_RX_BLOCK_SAMPLES_MAX long - safe at either rate,
 * since sdr_rx_get_block_samples() tells you how much of that was
 * actually written this call.
 */
/*
 * EL ESPECTRO FINO: 512 MUESTRAS SEGUIDAS SIN TOCAR EL AUDIO.
 *
 * sdr_rx_poll_block_iq() entrega UN bloque, que con el bloque pequeno son
 * 256 muestras y 375 Hz por bin a 96 kHz. Esto entrega 512 SEGUIDAS -dos
 * medias consecutivas, copiadas por la interrupcion segun llegan- y con
 * ellas la transformada baja a 187,5 Hz por bin.
 *
 * El bloque de audio NO cambia: sigue siendo de 256 y los decodificadores
 * no se enteran de nada. Lo unico que cambia es lo que se dibuja.
 *
 * sdr_rx_par() lo enciende y lo apaga. Apagado no cuesta nada: la
 * interrupcion ni copia. Solo funciona con el bloque de 256 -en FM ancha
 * el bloque ya es de 512- y devuelve 0 mientras no haya un par entero.
 *
 * i_out y q_out tienen que tener sitio para 512 muestras, que es
 * SDR_RX_BLOCK_SAMPLES_MAX.
 */
void     sdr_rx_par(uint8_t on);
uint8_t  sdr_rx_par_puesto(void);
uint32_t sdr_rx_poll_par_iq(int16_t *i_out, int16_t *q_out);

/*
 * ======================================================================
 * LA MISMA VENTANA, CON MUESTRA REAL - 07/12/2026.
 * ======================================================================
 *
 * Para el muestreo directo de VLF: con el oscilador parado y las dos
 * patillas quietas -ver lo_gen_gd32_directo() y User/vlf.h- no hay mezcla,
 * asi que de los dos canales del convertidor SOLO UNO trae señal. El otro
 * no lleva la componente en cuadratura de nada: lleva lo que haya en el
 * brazo del mezclador que quedo cortado.
 *
 * `canal` = 0 apagado -I/Q normal, que es como arranca-, 1 el canal
 * izquierdo, 2 el derecho.
 *
 * ----------------------------------------------------------------------
 * QUE SE ESCRIBE EN LA VENTANA, Y POR QUE NO ES EL CANAL DUPLICADO
 * ----------------------------------------------------------------------
 *
 * Se escribe el canal elegido en I y CERO en Q. Las otras dos opciones se
 * miraron:
 *
 *   - DUPLICARLO en los dos -I = Q = x- no duplica informacion: x+jx es el
 *     mismo x girado 45 grados y multiplicado por raiz de dos. La
 *     transformada sale identica en forma, 3 dB mas alta, y el ruido sube
 *     exactamente lo mismo que la señal porque es el MISMO ruido copiado.
 *     O sea: ni un dB de relacion señal-ruido, y un espectro que miente
 *     3 dB hacia arriba respecto al resto de los modos.
 *   - DEJAR LOS DOS CANALES como vienen es peor: el canal que no lleva
 *     señal lleva su propio ruido, sin correlacion con el otro, y una I/Q
 *     con la Q independiente de la I produce un espectro con la mitad
 *     espejo LLENA DE RUIDO QUE NO ES ESPEJO DE NADA. Justo el adorno que
 *     el recorte de vlf.h existe para quitar.
 *
 * Con Q = 0 lo que entra en la transformada es una señal real honrada: el
 * espectro sale simetrico por construccion y la mitad que se pinta es la
 * que lleva la informacion, con su nivel de verdad.
 *
 * NO TOCA NI EL AUDIO NI EL TAMAÑO DEL BLOQUE. Esto actua SOLO al copiar a
 * la ventana de 512, que es memoria aparte. El buffer del DMA se queda como
 * esta, el gancho del demodulador recibe exactamente las mismas muestras
 * que recibia, y el bloque sigue siendo de 256.
 *
 * CAMBIAR DE CANAL TIRA LA VENTANA QUE HUBIERA, a proposito: una ventana
 * con la primera mitad de un canal y la segunda del otro no es una señal,
 * es un escalon en medio, y en una transformada eso sale como un suelo de
 * ruido falso de punta a punta.
 */
void    sdr_rx_par_real(uint8_t canal);
uint8_t sdr_rx_par_real_puesto(void);

/*
 * EL CORRECTOR DE ESPEJO, CON INTERRUPTOR - 07/12/2026.
 *
 * Arranca ENCENDIDO y asi se queda en todo lo de siempre: esto no cambia
 * nada del comportamiento actual mientras nadie lo llame.
 *
 * Existe por el muestreo directo. iqbal mide el desequilibrio de amplitud y
 * fase entre I y Q para matar la imagen; con las patillas quietas no hay
 * par en cuadratura que equilibrar -ver sdr_rx_par_real() justo arriba- y
 * lo que el lazo mediria son dos canales que ya no llevan la misma señal.
 * Con eso no corrige: fabrica. Y ademas se ENVENENA, porque el lazo tiene
 * memoria -su constante de tiempo son 10,9 s a 96 kHz- y los coeficientes
 * que aprenda ahi se arrastran al volver a un modo normal.
 *
 * Quien lo apague al entrar en directo tiene que volver a encenderlo al
 * salir. Este modulo no lo hace solo: no sabe en que modo esta la radio y
 * no es su trabajo saberlo.
 */
void    sdr_rx_iqbal(uint8_t on);
uint8_t sdr_rx_iqbal_puesto(void);

/*
 * ======================================================================
 * LA MAQUINA DE LA VENTANA, FUERA DE LA INTERRUPCION PARA PODER MEDIRLA.
 * ======================================================================
 *
 * Esta regla estaba escrita dentro de DMA0_Channel3_IRQHandler(), que no se
 * puede compilar fuera de la radio: arrastra gd32f4xx.h entero. O sea que
 * la unica parte de la ventana de 512 que puede equivocarse -cuando se
 * acepta una mitad y cuando se tira el par- no tenia forma de medirse.
 *
 * Puesta aqui como `static inline`, la interrupcion la usa tal cual y
 * deepsdr-ui/sim/vlf_ventana.c la compila sin tocar hardware. Es el mismo
 * reparto que lo_gen_gd32.h hace con la aritmetica del temporizador, y por
 * la misma razon.
 *
 * LO QUE LA REGLA TIENE QUE GARANTIZAR, que es lo que el banco mide:
 *   - solo se publica un par formado por la PRIMERA mitad seguida de la
 *     SEGUNDA, que es el unico que va seguido en el tiempo;
 *   - una mitad perdida, un bloque marcado como roto o un cambio de tamaño
 *     de bloque dejan la ventana a cero y se vuelve a empezar;
 *   - y una ventana ya completa NO se pisa: mientras vale LLENA la
 *     interrupcion no escribe en ella, y el unico que la suelta es el que
 *     la lee.
 */
#define SDR_PAR_VACIA    0U   /* nada montado */
#define SDR_PAR_MEDIA    1U   /* la primera mitad puesta */
#define SDR_PAR_LLENA    2U   /* ventana completa y RESERVADA para el lector */

/* Las banderas de `que`: como llega esta mitad. */
#define SDR_PAR_PEDIDA   0x01U /* la ventana esta encendida (sdr_rx_par(1)) */
#define SDR_PAR_MITAD    0x02U /* hay de verdad una mitad recien terminada */
#define SDR_PAR_PEQUENO  0x04U /* el bloque activo es el de 256 muestras */
#define SDR_PAR_ROTA     0x08U /* el chequeo marco ESTE bloque como corrupto */
#define SDR_PAR_SEGUNDA  0x10U /* la mitad terminada es la SEGUNDA, no la primera */

/*
 * Devuelve el estado siguiente y deja en `*copia` que hay que copiar:
 * 0 nada, 1 la primera mitad, 2 la segunda.
 *
 * QUIEN LLAME COPIA PRIMERO Y GUARDA EL ESTADO DESPUES. El orden no es un
 * detalle: el lector publica en cuanto ve SDR_PAR_LLENA, asi que subir el
 * estado antes de terminar de copiar le entregaria media ventana.
 */
static inline uint8_t sdr_rx_par_paso(uint8_t estado, uint8_t que,
                                      uint8_t *copia)
{
    const uint8_t hacen_falta = (uint8_t)(SDR_PAR_PEDIDA | SDR_PAR_MITAD
                                          | SDR_PAR_PEQUENO);

    *copia = 0U;
    if ((que & hacen_falta) != hacen_falta) { return SDR_PAR_VACIA; }
    if (estado == SDR_PAR_LLENA)            { return SDR_PAR_LLENA; }
    if ((que & SDR_PAR_ROTA) != 0U)         { return SDR_PAR_VACIA; }
    if ((que & SDR_PAR_SEGUNDA) == 0U) {
        *copia = 1U;
        return SDR_PAR_MEDIA;
    }
    if (estado == SDR_PAR_MEDIA) {
        *copia = 2U;
        return SDR_PAR_LLENA;
    }
    return SDR_PAR_VACIA;
}

/*
 * `max_n` ES NUEVO - 24/10/2026, revision de los 192 kHz.
 *
 * Esto desentrelaza el bloque entero EN EL BUCLE PRINCIPAL, y a 192 kHz el
 * bloque son 512 muestras. Pero quien lo pide para el panadaptador solo
 * lee FFT_SIZE de ellas -256-, asi que la mitad del trabajo y de los dos
 * kilobytes de trasiego se tiraban: 384.000 iteraciones por segundo para
 * usar la mitad.
 *
 * Con `max_n` cada uno pide lo que va a leer. El que comprueba si la
 * captura viene limpia sigue pidiendolo todo, que ahi mas muestras es
 * mejor dictamen. Devuelve 0 si no hay bloque nuevo; si lo hay, copia
 * hasta `max_n` muestras y deja el resto del array sin tocar.
 */
uint32_t sdr_rx_poll_block_iq(int16_t *i_out, int16_t *q_out, uint32_t max_n);

/*
 * Registers a hook called from the RX DMA interrupt for EVERY
 * completed block, with a pointer to the raw interleaved half (L/R =
 * I/Q, sdr_rx_get_block_samples() frames). This is the real-time audio
 * path: unlike the polled display path, it never misses a block no
 * matter how long the main loop blocks. The hook runs in ISR context
 * - keep it bounded (the AM demodulator takes ~100us). Pass 0 to
 * unregister.
 */
void sdr_rx_set_block_hook(void (*hook)(const int16_t *raw_interleaved));

/*
 * EL QUE ESTE PUESTO AHORA - 24/10/2026.
 *
 * Para poder SOLTARLO un momento y volver a poner el mismo sin tener que
 * saber cual era. Lo pide main.c al reconfigurar los decodificadores
 * cuando cambia la tasa: esa reconfiguracion escribe estructuras que la
 * interrupcion lee, y hacerlo con el gancho puesto es la clase de carrera
 * que este fichero ya documenta una capa mas adentro.
 */
void (*sdr_rx_get_block_hook(void))(const int16_t *);

/* FERR diagnostics (see sdr_rx.c's own comments for each) - added
 * 05/08/2026 during the WFM FERR investigation, previously missing
 * from this header (called from main.c with no prototype visible -
 * fixed alongside the R27/R30 clock-start reordering). */
uint32_t sdr_rx_get_ferr_count(void);
void sdr_rx_reset_ferr_count(void);

/* Cuantas VECES el periferico de entrada se ha quedado sin sitio para la
 * palabra que llegaba (RXORERR), o sea cuantas veces se ha perdido al menos
 * una muestra. Se cuentan FLANCOS de la bandera, no bloques con la bandera
 * puesta: la bandera es pegajosa y esta por confirmar si la lectura que el
 * DMA hace de SPI_DATA la borra; contando flancos el numero vale en los dos
 * casos. Una cuenta puede ser por tanto una palabra o mil. No es lo mismo
 * que FERR: ver el comentario de la interrupcion en sdr_rx.c, que ademas
 * dice como confirmarlo con la placa delante. Acumulativo desde el
 * arranque; lo borra sdr_rx_cuentas_cero(). */
uint32_t sdr_rx_get_over_count(void);

/* Los CUATRO contadores de diagnostico de este modulo a cero de una vez:
 * FERR, desbordes del SPI (RXORERR, la celda "rf"), bloques descartados por
 * corruptos y bloques que llegaron tarde. Lo llama el toque sobre el
 * renglon de audio de la ventana de Informacion, junto con
 * gd32_i2s_cuentas_cero(). Ver alli.
 *
 * Decia "los tres" y se dejaba fuera justamente el de la celda "rf", que es
 * el que mas se mira; corregido el 26/10/2026, duodecima vuelta. */
void sdr_rx_cuentas_cero(void);
uint8_t sdr_rx_last_block_corrupted(void);

/*
 * LOS DOS NUMEROS DE LA REGLA, AQUI Y NO EN UN .c.
 *
 * El umbral de salto es el mismo que RX_LOCK_JUMP_THRESHOLD de main.c
 * -medio fondo de escala de un int16, "basura de verdad" y no "un poco
 * raro"-, y la fraccion de muestras malas es mas floja (1 de cada 20) que
 * la del enganche, porque esto corre en TODOS los bloques y aquello solo
 * una vez al sintonizar.
 *
 * Estan en la cabecera porque son parte del contrato: el banco mide la
 * regla CON ellos, no con una copia suya.
 */
#define SDR_RX_BLOCK_JUMP_THRESHOLD    16000
#define SDR_RX_BLOCK_BAD_FRACTION_NUM  1U
#define SDR_RX_BLOCK_BAD_FRACTION_DEN  20U

/*
 * La REGLA que decide eso, pura y medible: entra un bloque de I/Q
 * entrelazada (n_muestras tramas I,Q) y sale 1 si parece basura. La
 * interrupcion del DMA no hace mas que llamarla.
 *
 * Esta aqui fuera para que el simulador pueda darle bloques fabricados y
 * ver que contesta: es una decision que ya se equivoco una vez -en WFM- y
 * que cuando se equivoca no da un error, repite audio. Ver su comentario
 * en sdr_rx.c y el banco sim/corrupto.c.
 */
uint8_t sdr_rx_bloque_corrupto(const int16_t *iq, uint32_t n_muestras);
uint8_t sdr_rx_get_ferr_snapshot(int16_t *i_out, int16_t *q_out, uint32_t n);

/*
 * El chequeo de bloque corrupto, encendido o apagado.
 *
 * HOY ESTA APAGADO EN LOS CUATRO MODOS, y conviene decirlo aqui porque
 * sdr_rx_get_descartes() es por tanto cero estructural: el detector no esta
 * corriendo. s_chequeo_corrupcion arranca a cero y el unico sitio del arbol
 * que llama a esta funcion le pasa cero (main.c, apply_demod_mode()). El
 * porque esta en sdr_rx.c, delante de sdr_rx_bloque_corrupto(): el detector
 * tira los bloques de ruido solo, que es lo que suena en una frecuencia
 * vacia, asi que no esta listo.
 *
 * Aqui ponia que se apagaba en WFM y seguia "encendido en AM/SSB, donde la
 * senal si va mezclada a banda base", y las dos mitades eran falsas: ni
 * esta encendido en ningun modo, ni la I/Q de AM va mezclada cuando pasa
 * por aqui -nco_mezcla() corre DESPUES, ya en demod_am.c-. Corregido el
 * 26/10/2026, duodecima vuelta de la revision a fondo.
 */
void sdr_rx_set_chequeo_corrupcion(uint8_t on);

/* Cuantas veces la ISR del audio llego tan tarde que HTF y FTF estaban las
 * dos puestas y se perdio media captura. Antes esto no dejaba rastro. */
uint32_t sdr_rx_get_tarde(void);

/* Cuantos bloques se han dado por corruptos y se han descartado. Cada uno
 * repite 2,67 ms de audio ya sonado. */
uint32_t sdr_rx_get_descartes(void);

#endif /* SDR_RX_H */
