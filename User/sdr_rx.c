#include "sdr_rx.h"
#include "iqbal.h"
#include "iqancho.h"
#include "irq_prio.h"
#include "gd32f4xx.h"
#include "debug_uart.h"

/*
 * Raw circular buffer (stereo, L/R interleaved) - statically sized at
 * SDR_RX_BLOCK_SAMPLES_MAX (512, WFM's rate) always, so it can hold
 * either mode's block without reallocating; only
 * s_raw_half_words/s_raw_total_words (derived from the CURRENT active
 * block size, s_block_samples) worth of it is actually meaningful at
 * any given moment - see sdr_rx_reconfigure(). Twice the delivered
 * block size: first half + second half, ping-pong via the DMA
 * channel's own HTF/FTF flags (same non-blocking poll pattern used in
 * gd32_i2s_dma_start_test_tone(), consistent with the rest of the
 * project).
 */
#define RAW_HALF_WORDS_MAX  (SDR_RX_BLOCK_SAMPLES_MAX * 2U) /* 16-bit words per half (L/R interleaved) */
#define RAW_TOTAL_WORDS_MAX (RAW_HALF_WORDS_MAX * 2U)

static int16_t s_raw_buf[RAW_TOTAL_WORDS_MAX];

/*
 * LA VENTANA DE 512 MUESTRAS SEGUIDAS, PARA EL ESPECTRO - 07/12/2026.
 *
 * QUE PROBLEMA RESUELVE. El espectro se dibuja con una transformada del
 * tamaño del bloque de audio, y en AM/SSB/FM estrecha ese bloque son 256
 * muestras a 96 kHz: 375 Hz por bin. Para ver dos portadoras juntas o el
 * hueco de un filtro eso es grueso. Con 512 son 187,5 Hz, la mitad.
 *
 * Y POR QUE NO SE PODIA ANTES. El bloque de audio no se puede agrandar:
 * lo fija el DMA y de el cuelgan la latencia del audio y todos los
 * decodificadores. Lo que hace falta son 512 muestras SEGUIDAS EN EL
 * TIEMPO, que son dos medias consecutivas del mismo buffer.
 *
 * Y leerlas de ahi directamente NO VALE. El DMA escribe alternando las dos
 * mitades, asi que cuando acaba la mitad 1 ya esta escribiendo encima de la
 * 0: el par que se leyera saldria roto por la mitad mas vieja. Por eso las
 * muestras se COPIAN a una ventana aparte segun van llegando, y la ventana
 * no se toca mientras el que la lee no se la lleve.
 *
 * Y LA VENTANA NO CUESTA RAM. s_raw_buf esta dimensionado para el bloque
 * grande de FM ancha -512 muestras- y con el bloque de 256 el DMA solo usa
 * la primera mitad de el: la cola sobra entera. Las dos condiciones van
 * juntas por construccion, porque esta ventana solo se usa con el bloque de
 * 256, que es justo cuando la cola esta libre. En FM ancha el bloque YA es
 * de 512 y no hace falta nada de esto.
 *
 * Los dos _Static_assert de abajo son los que sostienen las dos frases
 * anteriores: si alguien cambia los tamaños, no compila.
 */
#define PAR_MUESTRAS  (2U * (uint32_t)SDR_RX_BLOCK_SAMPLES)
#define PAR_PALABRAS  (PAR_MUESTRAS * 2U)
#define PAR_BASE      (RAW_TOTAL_WORDS_MAX - PAR_PALABRAS)

_Static_assert(SDR_RX_BLOCK_SAMPLES_MAX == 2U * SDR_RX_BLOCK_SAMPLES,
               "la ventana de 512 se apoya en que el bloque grande es el doble del pequeno");
_Static_assert(PAR_BASE >= 4U * SDR_RX_BLOCK_SAMPLES,
               "la ventana de 512 se solaparia con lo que el DMA esta escribiendo");

/* Lo enciende main.c cuando quiere el espectro fino; apagado, la
 * interrupcion no copia nada y esto no cuesta ni un ciclo. */
static volatile uint8_t s_par_quiero;

/* SDR_PAR_VACIA / SDR_PAR_MEDIA / SDR_PAR_LLENA. Mientras vale LLENA la
 * interrupcion no escribe en la ventana. La regla que lo mueve es
 * sdr_rx_par_paso(), en la cabecera, para que el simulador la mida. */
static volatile uint8_t s_par_estado;

/* 0 = I/Q normal, 1 = canal izquierdo del convertidor en I y cero en Q,
 * 2 = el derecho. Ver sdr_rx_par_real() en la cabecera. */
static volatile uint8_t s_par_real;

/* El corrector de espejo, encendido salvo que main.c lo apague. Ver
 * sdr_rx_iqbal() en la cabecera. */
static volatile uint8_t s_iqbal_on = 1U;

/*
 * Active block size + its derived word counts - set by sdr_rx_init()
 * (boots at SDR_RX_BLOCK_SAMPLES/48kHz) and sdr_rx_reconfigure()
 * (05/08/2026, added for WFM's 192kHz reactivation - see sdr_rx.h's
 * comment on SDR_RX_BLOCK_SAMPLES_MAX for why the buffer above stays
 * fixed-size while THESE track which part of it is live).
 */
static uint32_t s_block_samples  = SDR_RX_BLOCK_SAMPLES;

static uint32_t s_raw_half_words = SDR_RX_BLOCK_SAMPLES * 2U;
static uint32_t s_raw_total_words = SDR_RX_BLOCK_SAMPLES * 4U;

/* 0 = no half delivered yet; 1 = the first half was the last one
 * delivered (waiting on FTF for the second); 2 = the second half was
 * the last one delivered (waiting on HTF for the first). */
static uint8_t s_last_half_delivered;

/*
 * INTERRUPT-DRIVEN DELIVERY (30/07/2026): the HTF/FTF flags are now
 * consumed by the DMA0_Channel3 interrupt handler, not polled - the
 * main loop blocks for longer than one 2.67ms block while drawing a
 * spectrum frame, which is fine for the display (skipping blocks just
 * drops frames) but fatal for AUDIO. The ISR calls the registered
 * block hook (the AM demodulator) synchronously with a pointer to the
 * completed raw half, so the audio path is immune to whatever the
 * main loop is doing. It also leaves a "pending half" note that
 * sdr_rx_poll_block_iq() consumes for the display path (latest wins;
 * halves the display misses are simply skipped, as before).
 */
static void (*s_block_hook)(const int16_t *raw_interleaved) = 0;
static volatile uint8_t  s_pending_half = 0xFFU; /* 0xFF = none */
static volatile uint32_t s_hook_runs = 0U;       /* diagnostics */

/*
 * Shared DMA-arming step - used by BOTH sdr_rx_init() (which does the
 * one-time RXORERR bring-up around it) and sdr_rx_start() (which
 * doesn't, since that dance only makes sense once, at cold boot,
 * before SPI1's receive path has ever been serviced - see
 * sdr_rx_init()'s own comment). Uses the CURRENT s_raw_total_words -
 * caller is responsible for that already reflecting the size they
 * want (sdr_rx_reconfigure() updates it before calling this).
 */
static void sdr_rx_arm_dma(void)
{
    dma_single_data_parameter_struct dma_init_struct;

    rcu_periph_clock_enable(RCU_DMA0);

    /*
     * SPI1_RX -> DMA0, Channel 3, DMA_SUBPERI0 - confirmed against
     * the DMA request mapping table (same source that resolved the TX
     * channel). Direction is PERIPH_TO_MEMORY (reading from the
     * peripheral into RAM), the opposite of the test tone's TX path.
     */
    dma_deinit(DMA0, DMA_CH3);

    dma_single_data_para_struct_init(&dma_init_struct);
    dma_init_struct.periph_addr         = (uint32_t)&SPI_DATA(SPI1);
    dma_init_struct.periph_inc          = DMA_PERIPH_INCREASE_DISABLE;
    dma_init_struct.memory0_addr        = (uint32_t)s_raw_buf;
    dma_init_struct.memory_inc          = DMA_MEMORY_INCREASE_ENABLE;
    dma_init_struct.periph_memory_width = DMA_PERIPH_WIDTH_16BIT;
    dma_init_struct.circular_mode       = DMA_CIRCULAR_MODE_ENABLE;
    dma_init_struct.direction           = DMA_PERIPH_TO_MEMORY;
    dma_init_struct.number              = s_raw_total_words;
    /*
     * *** 05/08/2026, REVERTED back to ULTRA_HIGH *** - the HIGH
     * experiment (see git history/transcript for that comment) was
     * tried specifically to test whether DMA0 arbitration between this
     * channel and gd32_i2s.c's TX channel (CH4) explained WFM's
     * continuous FERR. Real hardware logs proved it doesn't: with RX
     * at HIGH and TX at ULTRA_HIGH, RX (SPI1) FERR and TX (I2S1_ADD)
     * FERR came back essentially IDENTICAL, in lockstep, every single
     * check window (e.g. 626/626, 691/691, 658/658) - not what an
     * arbitration imbalance would produce (that would move one channel
     * and not the other). RX and TX share the exact same physical
     * WS/BCLK lines - both peripherals apparently see the same
     * electrical/timing event at the same moment, at a steady rate,
     * sustained for the ENTIRE WFM session (not just a brief window
     * after the rate switch). That points at a marginal signal/timing
     * budget specific to running this I2S slave setup at 192kHz's
     * 6.144MHz BCLK (4x the 1.536MHz used at 48kHz, where RX FERR is
     * reliably 0), not at DMA0 channel contention - reverted back to
     * ULTRA_HIGH since there's no upside left to keeping RX at HIGH,
     * and it was the one place in this project with an actual real
     * hardware win (RXORERR) it might still be protecting against.
     */
    dma_init_struct.priority            = DMA_PRIORITY_ULTRA_HIGH;
    dma_single_data_mode_init(DMA0, DMA_CH3, &dma_init_struct);

    dma_channel_subperipheral_select(DMA0, DMA_CH3, DMA_SUBPERI0);

    dma_flag_clear(DMA0, DMA_CH3, DMA_FLAG_HTF);
    dma_flag_clear(DMA0, DMA_CH3, DMA_FLAG_FTF);

    /* Half/full-transfer interrupts drive block delivery (see the
     * ISR-model comment at the top of this file). La prioridad real esta
     * dos lineas mas abajo y es 1, no 6: aqui ponia el numero del reparto
     * viejo y se corrige el 26/10/2026. */
    dma_interrupt_enable(DMA0, DMA_CH3, DMA_CHXCTL_HTFIE | DMA_CHXCTL_FTFIE);
    /* Prioridad 1: por debajo del reloj y por encima del tactil. El numero
     * sale de irq_prio.h, que es donde esta escrito el plan entero y por que.
     * Antes ponia 6, que con el reparto que habia -dos bits, establecido en
     * silencio por la propia biblioteca- ni siquiera cabia: se desbordaba y
     * acababa siendo el mismo valor que el tactil. */
    nvic_irq_enable(DMA0_Channel3_IRQn, IRQ_PRIO_AUDIO, IRQ_SUB_NINGUNA);
    dma_channel_enable(DMA0, DMA_CH3);

    /* Enable the DMA receive request on SPI1 itself - without
     * this, the channel is armed but nothing ever triggers it (the
     * mirror image of the same mistake we had on the TX side). */
    spi_dma_enable(SPI1, SPI_DMA_RECEIVE);
}

/*
 * Clears a possible RXORERR (receive overrun) AND unconditionally
 * forces a hard resync by disabling/re-enabling SPI1's I2S block -
 * originally written for the boot-time gap between i2s_enable(SPI1)
 * and this function running (see the long comment this replaced in
 * sdr_rx_init() for that story) - factored out 05/08/2026 and ALSO
 * called from sdr_rx_start() now: a LIVE rate switch makes the
 * codec's BCLK/WCLK glitch through a power-down/reconfigure/power-up
 * cycle (see aic3204_set_rate_registers()'s comment in aic3204.c).
 *
 * *** 05/08/2026, made UNCONDITIONAL after further hardware testing
 * ***: this used to only do the harder disable/re-enable reset IF the
 * simple read-based clear left RXORERR still set. Real hardware logs
 * showed that's not sufficient - RXORERR (and I2S1_ADD's FERR, see
 * gd32_i2s.c's equivalent resync) could clear via the simple read,
 * report success, and then RE-APPEAR moments later once real data
 * started flowing normally, not just at the transition itself. The
 * likely reason: clearing an error FLAG doesn't reset the
 * peripheral's own internal bit/frame-position counter, which free-
 * runs from whenever I2SEN was last set - if the codec's BCLK/WS
 * genuinely glitched (extra or missing edges) during its own power-
 * down/reconfigure/power-up cycle, SPI1's internal counter can end up
 * counting from the WRONG phase relative to the new, now-stable
 * clock, and clearing the error flag alone does nothing to fix THAT
 * - it just silences the symptom until the misalignment causes
 * another error. Only a real disable/re-enable of I2SEN forces the
 * whole shifter/frame-counter back to a known state, realigned to
 * whatever the clock is doing NOW - so this always happens now,
 * without waiting to see if the cheaper option "worked" first (it can
 * look like it worked and still be wrong).
 *
 * *** Y SIGUE LEYENDO ANTES DE CREERTE ESTO ***, 26/10/2026. El bloque de
 * justo debajo cuenta que ese disable/re-enable se QUITO el mismo dia que
 * se escribio lo de aqui arriba, y por que. Esto se queda como historia
 * porque explica el sintoma; el codigo de hoy solo borra por lectura.
 *
 * Y de paso, lo que ninguno de los dos dice: esto solo corre en el
 * arranque y en un cambio de tasa. Un FERR que aparezca A MITAD DE SESION
 * no tiene ninguna via de recuperacion - la interrupcion lo cuenta y
 * sigue-. Es deliberado: el 70 % de bloques con FERR que se vio en
 * hardware vino acompañado de muestras que el diagnostico de correlacion
 * daba por buenas, asi que resincronizar el periferico en caliente por
 * cada uno seria cortar el audio constantemente por una bandera que casi
 * nunca significa lo que parece.
 */
/*
 * *** 05/08/2026, SIMPLIFIED for the "full reinit instead of live
 * resync" rewrite *** - this used to also do a disable/re-enable of
 * I2SEN (see git history/transcript for that version and its own long
 * reasoning). That's now redundant AND counterproductive: this
 * function is only ever called right after gd32_i2s_init_slave(rate)
 * has already done a FULL spi_i2s_deinit()/i2s_init() teardown-rebuild
 * of SPI1 (see gd32_i2s.c) - SPI1 is already freshly enabled at this
 * point, synced to a clock that's still silent (the codec hasn't been
 * told to start driving BCLK/WCLK yet - see main.c's apply_demod_
 * mode()). Adding ANOTHER disable/re-enable on top of that fresh
 * enable would just reintroduce exactly the kind of "live peripheral
 * toggle" this whole rewrite exists to get away from. All that's left
 * to do here is the RXORERR clear-by-read - a genuine CPU read of
 * SPI_DATA followed by a read of SPI_STAT, which is how this silicon
 * (like the STM32 family it closely mirrors) clears that flag - kept
 * as cheap insurance in case any stray bit arrived in the brief window
 * between i2s_enable(SPI1) and this function running.
 */
static void sdr_rx_resync_spi(void)
{
    volatile uint32_t discard;
    uint32_t stat_before, stat_after;
    (void)stat_before;

    stat_before = SPI_STAT(SPI1);
    discard = SPI_DATA(SPI1);
    (void)discard;
    stat_after = SPI_STAT(SPI1);

    debug_print_hex32("sdr_rx: SPI_STAT(SPI1) before RXORERR clear-by-read",
                       stat_before);
    debug_print_hex32("sdr_rx: SPI_STAT(SPI1) after RXORERR clear-by-read",
                       stat_after);
    if ((stat_after & SPI_STAT_RXORERR) == 0U) {
        debug_print("sdr_rx: SPI1 RXORERR clear\n");
    } else {
        debug_print("sdr_rx: *** RXORERR STILL set after clear-by-read ***\n");
    }
}

/*
 * *** 05/08/2026, added for the "full reinit instead of live resync"
 * rewrite *** - the real bring-up logic, parametrized by block size so
 * it can be shared between cold boot (sdr_rx_init(), which just calls
 * this with SDR_RX_BLOCK_SAMPLES) and every live rate switch (main.c's
 * apply_demod_mode(), which calls this directly with whichever block
 * size the new rate needs). Previously a live switch used a much
 * lighter sdr_rx_reconfigure()+sdr_rx_start() pair that only updated
 * the block-size variables and re-armed DMA, relying on
 * gd32_i2s_init_slave()'s (then only called at cold boot)
 * configuration to already be correct. Now that gd32_i2s_init_slave()
 * itself runs on every switch too, this function can just be the
 * SAME bring-up every time - no separate "lighter" path to maintain
 * or keep in sync.
 */
void sdr_rx_bringup(uint32_t block_samples)
{
    /*
     * Y SE RECORTA CONTRA EL BUFFER, QUE ES LO QUE SU GEMELA YA HACE
     * 26/10/2026, tercera vuelta de la revision a fondo.
     *
     * s_raw_buf mide RAW_TOTAL_WORDS_MAX y es fijo; esto fija el `number`
     * del DMA de recepcion a partir de lo que le pasen. Con un bloque mayor
     * que SDR_RX_BLOCK_SAMPLES_MAX el DMA se pone a escribir en la memoria
     * de al lado, que en el mapa de hoy es semibanda.o.
     *
     * El lado de transmision ya se cerro el 08/10/2026 y su comentario
     * cuenta el sintoma -"ruido con un patron repetido"- y por que un
     * recorte es mejor que confiar en quien llama. Este lado se quedo sin
     * cerrar. Hoy los dos unicos llamantes pasan 256 o 512, asi que no
     * tiene sintoma; se cierra por lo mismo que se cerro aquel.
     */
    if (block_samples > (uint32_t)SDR_RX_BLOCK_SAMPLES_MAX) {
        block_samples = (uint32_t)SDR_RX_BLOCK_SAMPLES_MAX;
    }

    s_last_half_delivered = 0U;
    s_block_samples   = block_samples;
    s_raw_half_words  = block_samples * 2U;
    s_raw_total_words = block_samples * 4U;

    /* Drop any pending half a previous session's ISR left behind - it
     * would otherwise reference stale buffer geometry (see
     * sdr_rx_stop()'s own comment). */
    s_pending_half = 0xFFU;

    sdr_rx_resync_spi();

    sdr_rx_arm_dma();

    debug_print("sdr_rx: DMA0 CH3 (SPI1_RX) armed in circular ping-pong mode, "
                "block = ");
    debug_print_dec("sdr_rx: block_samples", s_block_samples);

    /*
     * Bring-up diagnostic (moved here 05/08/2026 so it runs on EVERY
     * bring-up, cold boot or live switch, not just cold boot) - reads
     * the remaining transfer count twice with a delay in between, and
     * checks the HTF/FTF/error flags plus SPI_STAT itself (RBNE/
     * RXORERR/FERR). On a live switch this is exactly the confirmation
     * that matters: if this whole rewrite worked, FERR should read 0
     * here just like it always has at cold boot.
     */
    /*
     * ======================================================================
     * Y EL DIAGNOSTICO ENTERO, DETRAS DEL INTERRUPTOR - 24/10/2026.
     * ======================================================================
     *
     * Encontrado en la revision a fondo pedida por el usuario, y es de los
     * que no se ven leyendo: los debug_print de aqui dentro se evaporan solos
     * cuando DEBUG_UART_ENABLED vale 0 -que es lo de serie-, pero LA ESPERA
     * NO. El bucle es de dos millones de vueltas y su contador es volatile,
     * asi que el compilador no puede tocarlo: se compila entero en la version
     * de produccion y son SIETE instrucciones por vuelta, catorce millones de
     * ciclos, unos SETENTA MILISEGUNDOS con el bucle principal parado.
     *
     * Y no es solo el arranque: sdr_rx_bringup() corre en CADA cambio de tasa
     * desde el 05/08/2026, que es justo lo que ese cambio buscaba. O sea que
     * cada vez que se toca la casilla de la tasa -o que la red de los 192 kHz
     * vuelve sola a 96- la radio se queda setenta milisegundos sin atender al
     * bucle principal, para rellenar dos variables que nadie imprime.
     *
     * La medida de verdad -que el contador del DMA se mueve- sigue intacta
     * cuando el UART esta encendido, que es cuando alguien la va a leer.
     */
#if DEBUG_UART_ENABLED
    {
        uint32_t cnt_a, cnt_b;
        volatile uint32_t d;

        debug_print_hex32("sdr_rx: SPI_CTL1(SPI1) after spi_dma_enable "
                           "(bit0=DMAREN should be 1)", SPI_CTL1(SPI1));
        debug_print_hex32("sdr_rx: DMA_CHCTL(DMA0,CH3) raw (bit0=CHEN should be 1)",
                           DMA_CHCTL(DMA0, DMA_CH3));

        cnt_a = dma_transfer_number_get(DMA0, DMA_CH3);
        for (d = 0; d < 2000000U; d++) { __NOP(); }
        cnt_b = dma_transfer_number_get(DMA0, DMA_CH3);

        debug_print_dec("sdr_rx: DMA_CHCNT remaining, reading A", cnt_a);
        debug_print_dec("sdr_rx: DMA_CHCNT remaining, reading B (after delay)", cnt_b);
        if (cnt_a == cnt_b) {
            debug_print("sdr_rx: *** DMA_CHCNT NOT MOVING - the RX channel is armed but "
                        "INERT, never triggers a request ***\n");
        } else {
            debug_print("sdr_rx: DMA_CHCNT IS decrementing - the RX channel is firing "
                        "requests; if I/Q data is still stuck, the issue is upstream "
                        "(SPI1 not actually receiving real bits, or the AIC3204 ADC "
                        "not producing real samples)\n");
        }
        if (dma_flag_get(DMA0, DMA_CH3, DMA_FLAG_TAE) == SET) {
            debug_print("sdr_rx: *** DMA flag TAE (transfer access error) set ***\n");
        }
        if (dma_flag_get(DMA0, DMA_CH3, DMA_FLAG_FEE) == SET) {
            debug_print("sdr_rx: *** DMA flag FEE (FIFO error/exception) set ***\n");
        }

        {
            uint32_t stat = SPI_STAT(SPI1);
            debug_print_hex32("sdr_rx: SPI_STAT(SPI1) raw (bit0=RBNE, bit6=RXORERR, "
                               "bit8=FERR)", stat);
            if ((stat & SPI_STAT_FERR) != 0U) {
                debug_print("sdr_rx: *** SPI_STAT_FERR (format error) SET ***\n");
            }
            if ((stat & SPI_STAT_RXORERR) != 0U) {
                debug_print("sdr_rx: *** SPI_STAT_RXORERR (receive overrun) SET ***\n");
            }
            if ((stat & SPI_STAT_RBNE) != 0U) {
                debug_print("sdr_rx: SPI_STAT_RBNE is set right now - a received word is "
                            "sitting in the data register waiting to be read\n");
            }
        }
    }
#endif /* DEBUG_UART_ENABLED */
}

void sdr_rx_init(void)
{
    sdr_rx_bringup(SDR_RX_BLOCK_SAMPLES);
}

/* Vueltas de espera para que un canal de DMA suelte CHEN. Ver el
 * comentario de dentro de sdr_rx_stop(). */
#define DMA_CHEN_VUELTAS  100000UL

void sdr_rx_stop(void)
{
    /* Same disable-then-wait-for-CHEN-to-drop pattern gd32_i2s.c
     * already uses for its own DMA channels - a plain
     * dma_channel_disable() request can take a few cycles to actually
     * complete, so blindly reconfiguring right after it would race
     * the hardware.
     *
     * *** AQUI PONIA QUE LA PETICION DEL LADO DEL SPI NO SE TOCABA, Y QUE
     * ERA "HARMLESS". 08/10/2026. ***
     *
     * Decia: "spi_dma_enable() is NOT undone here (SPI1's DMA receive
     * request stays enabled) ... harmless and one less thing to get back in
     * sync". Pero su gemela del lado de audio -gd32_i2s_stream_stop()-
     * explica justo lo contrario y lo explica bien: "Primero la peticion y
     * despues el canal: al reves, entre las dos lineas el periferico
     * seguiria pidiendo sin nadie que sirva". Dos funciones que hacen lo
     * mismo y solo una seguia su propia regla.
     *
     * Dejar SPI1 pidiendo recepcion sin canal que la sirva es ademas lo que
     * puede retrasar -o impedir- que CHEN caiga, que es exactamente lo que
     * el bucle de abajo espera. Se puede quitar sin miedo porque
     * sdr_rx_arm_dma() lo vuelve a encender al final (ver su ultima linea),
     * y por ahi pasa todo rearmado.
     */
    spi_dma_disable(SPI1, SPI_DMA_RECEIVE);
    dma_channel_disable(DMA0, DMA_CH3);
    /*
     * Y CON TOPE. Un bucle sobre un bit de hardware sin salida es un
     * cuelgue esperando: esta radio no tiene perro guardian y su
     * HardFault_Handler es un bucle infinito, asi que aqui no se reinicia
     * nada, se queda la pantalla congelada con el audio sonando -va por
     * DMA-. Y este camino se recorre CADA VEZ que se cambia de modo
     * cruzando un cambio de tasa de muestreo, o sea a diario.
     *
     * El tope es el mismo razonamiento que BATTERY_EOC_VUELTAS: una vuelta
     * son unos pocos ciclos de nucleo y lo que se espera son unos pocos
     * tambien, asi que cien mil vueltas son dos ordenes de magnitud de
     * sobra. Si se agota, se sigue: lo que venga detras hace un
     * dma_deinit() entero, que es mas fuerte que este apagado.
     */
    {
        uint32_t guard = DMA_CHEN_VUELTAS;
        while (((DMA_CHCTL(DMA0, DMA_CH3) & DMA_CHXCTL_CHEN) != 0U)
               && (guard != 0U)) {
            guard--;
        }
        if (guard == 0U) {
            debug_print("sdr_rx_stop: DMA0/CH3 no suelta CHEN, sigo\n");
        }
    }
    /* Drop any pending half the ISR left behind - it references the
     * OLD buffer geometry and would otherwise get de-interleaved with
     * the wrong (stale or about-to-change) block size by
     * sdr_rx_poll_block_iq() on the very next poll. */
    s_pending_half = 0xFFU;
}

/*
 * *** 05/08/2026, REMOVED sdr_rx_reconfigure()/sdr_rx_start() -
 * superseded by sdr_rx_bringup() above ***, part of the "full reinit
 * instead of live resync" rewrite - see sdr_rx_bringup()'s own
 * comment.
 */

uint32_t sdr_rx_get_block_samples(void)
{
    return s_block_samples;
}

void (*sdr_rx_get_block_hook(void))(const int16_t *)
{
    return s_block_hook;
}

void sdr_rx_set_block_hook(void (*hook)(const int16_t *raw_interleaved))
{
    s_block_hook = hook;
}

/*
 * DMA0 Channel 3 (SPI1_RX) interrupt: fires on half-transfer (first
 * half of the raw buffer complete) and full-transfer (second half
 * complete). While this handler processes half N, the DMA is filling
 * the OTHER half, so the data is stable for the duration.
 *
 * Priority note: enabled at NVIC preemption priority IRQ_PRIO_AUDIO,
 * que hoy es 1 y no 6 -lo de "6" era el reparto viejo y se corrige el
 * 26/10/2026; el plan entero esta en irq_prio.h-. El gancho del
 * demodulador cuesta del orden de 100 us por bloque, asi que aunque
 * retrase el muestreo del mando que hace SysTick a 1 kHz, el decodificador
 * de cuadratura por tabla de transiciones aguanta ese temblor por
 * construccion.
 */
/*
 * *** 05/08/2026, added for WFM FERR frequency diagnostics *** - the
 * periodic sdr_tick check in main.c only samples SPI_STAT once every
 * ~30 waterfall ticks (roughly 1.5s), so "FERR was set" tells us
 * nothing about the REAL rate: once per check would sound like
 * occasional clicks, hundreds of times per second would sound like
 * continuous noise - which is what's actually reported, but we've had
 * no way to tell them apart. This counts every real occurrence, right
 * here in the ISR that already runs every RX block (~2.667ms either
 * rate). No debug_print anywhere near this - cheap on purpose, same
 * reasoning as demod_am.c's own ISR timing instrumentation.
 *
 * ESTE PARRAFO DECIA ALGO QUE DEJO DE SER CIERTO - corregido el
 * 26/10/2026, duodecima vuelta. Decia que la ISR borraba la bandera
 * leyendo "STAT y despues DATA, la misma secuencia que sdr_rx_resync_spi()",
 * y la lectura de DATA se quito de aqui el 05/08/2026 por la regresion que
 * cuenta el comentario de la propia ISR. Para el FERR da igual, porque esa
 * bandera si se borra leyendo STAT. Para el RXORERR es justo la mitad que
 * falta, y por eso ese contador cuenta FLANCOS: ver la ISR.
 */
static volatile uint32_t s_rx_ferr_count = 0U;
static volatile uint32_t s_rx_over_count = 0U; /* RXORERR: ver la ISR */
/* Como estaba la bandera el bloque anterior, para contar FLANCOS y no
 * bloques. Ver la ISR, que cuenta por que importa. NO lo borra
 * sdr_rx_cuentas_cero(): si la bandera esta pegada, ponerlo a cero
 * volveria a contar un flanco por bloque, que es justo lo que se evita. */
static volatile uint8_t  s_rx_over_ant   = 0U;

uint32_t sdr_rx_get_ferr_count(void)
{
    return s_rx_ferr_count;
}

void sdr_rx_reset_ferr_count(void)
{
    s_rx_ferr_count = 0U;
}

/* El de desbordamiento, por separado: ver donde se cuenta. */
uint32_t sdr_rx_get_over_count(void)
{
    return s_rx_over_count;
}

static volatile uint8_t s_bloque_parecio_roto = 0U;

uint8_t sdr_rx_last_block_corrupted(void)
{
    return s_bloque_parecio_roto;
}

/*
 * *** 05/08/2026, added to test the "channel/sample misalignment, not
 * missing data" theory *** - SPI_STAT_FERR's own datasheet meaning is
 * a frame-sync (WS-vs-internal-counter) mismatch, not a data-underrun/
 * overrun flag. That would explain something otherwise odd: the
 * panadapter spectrum (computed from these same raw I/Q samples, via
 * sdr_rx_poll_block_iq() below) has consistently looked fine even
 * during sessions with hundreds of FERR/window, while the demodulated
 * AUDIO is badly corrupted. A power spectrum barely reacts to a
 * handful of misassigned I/Q samples per block; a phase-sensitive FM
 * discriminator reacts violently to exactly that. This snapshot grabs
 * the raw interleaved I/Q words from the SAME block a FERR just fired
 * on, cheaply (a plain memcpy, no math) right here in the ISR, so
 * main.c can run a cross-correlation between the I and Q streams at a
 * few small sample shifts in the (slow, UART-affordable) main loop -
 * if the true peak correlation sits away from zero shift, that's
 * direct evidence of a systematic I/Q misalignment, not just noise or
 * missing samples. Only captures ONE snapshot at a time (a "pending"
 * flag guards it) - deliberately not on every single FERR, to avoid
 * this diagnostic itself adding ISR overhead.
 */
#define SDR_RX_FERR_SNAPSHOT_FRAMES 64U

/*
 * Per-block wild-jump corruption check constants (05/08/2026) - same
 * jump threshold as main.c's RX_LOCK_JUMP_THRESHOLD (~half full-scale
 * int16, "genuinely garbled" not "subtly off"), but a looser bad-
 * sample fraction (1/20 = 5%, vs rx_lock's stricter one at lock time)
 * since this runs on every single block during normal playback, not
 * just during the one-shot lock-verification step - see this check's
 * own call site in DMA0_Channel3_IRQHandler() for the reasoning.
 */
/* Los tres numeros viven ahora en sdr_rx.h, junto a la declaracion de
 * sdr_rx_bloque_corrupto(): son parte del contrato y el banco los lee de
 * ahi en vez de copiarlos. */

/*
 * ESTE CHEQUEO NO VALE PARA WFM, Y HAY QUE PODER APAGARLO - 05/10/2026.
 *
 * En WFM se oia un siseo mientras el espectro y la cascada se
 * repintan; al abrir FUNC desaparece al instante. Repasando el camino
 * entero, la unica cosa que se para al abrir FUNC es DIBUJAR -la FFT y el
 * poll de bloques quedan fuera de esa guarda-, asi que lo audible tenia
 * que ser un artefacto del audio, no carga de CPU.
 *
 * Y el artefacto es este chequeo. La cuenta, que es lo que decide:
 *
 *   En WFM la I/Q va SIN mezclar a banda base, a 192 kHz. Un tono a f de
 *   desviacion gira la fase 2*pi*f/192000 por muestra, y la diferencia
 *   entre muestras consecutivas vale 2*A*sin(giro/2):
 *
 *     desviacion 75 kHz -> giro 2,454 rad -> |delta| = 1,883 x amplitud
 *     desviacion 50 kHz -> giro 1,636 rad -> |delta| = 1,460 x amplitud
 *     desviacion 25 kHz -> giro 0,818 rad -> |delta| = 0,795 x amplitud
 *
 *   Con el umbral en 16000, a desviacion plena basta una amplitud de 8.496
 *   de 32.767 -el 26% del fondo de escala- para que CADA MUESTRA lo cruce.
 *   Y en WFM el PGA va clavado al tope (main.c, "WFM, al tope por perdida
 *   de VHF"), asi que cualquier emisora decente pasa de ahi.
 *
 * O sea que en WFM este chequeo no distingue basura de senal: da por
 * corrupto un bloque bueno, el bloque se descarta, su mitad del buffer de
 * salida no se refresca y se REPITEN 2,67 ms de audio ya sonado. El
 * comentario de demod_am.c da eso por "inaudible as a glitch" - y lo seria
 * UNA vez. A ritmo de bloque son 375 por segundo, y una cadencia de
 * discontinuidades a esa velocidad no suena a clic: suena a siseo.
 *
 * El umbral viene de rx_capture_looks_corrupted(), pensado para detectar un
 * ADC railado en el arranque. Alli vale. Aqui, sobre I/Q de FM de banda
 * ancha sin mezclar, no mide lo que cree que mide.
 *
 * Para AM/SSB se queda encendido: alli la senal SI va mezclada a banda base
 * y es estrecha comparada con la frecuencia de muestreo, asi que un salto
 * de medio fondo de escala entre muestras consecutivas si es una anomalia.
 */
/*
 * ARRANCA APAGADO, Y ESO ES UN ARREGLO - 13/10/2026.
 *
 * Valia 1 y lo apagaba main.c con sdr_rx_set_chequeo_corrupcion(0U)... en
 * una linea que el arranque NO RECORRE. Esa llamada esta dentro del bloque
 * `if (desired_rate != s_current_rate)` de apply_demod_mode(), y en frio
 * s_current_rate ya vale AIC3204_RATE_96K y s_nonwfm_use_48k vale cero, asi
 * que el apply_demod_mode del arranque calcula la MISMA tasa, se salta el
 * bloque entero y el chequeo se queda encendido toda la sesion.
 *
 * Se apagaba solo cuando el usuario cruzaba un cambio de tasa -entrar una
 * vez en WFM, o tocar la pastilla RATE-, y entonces ya no volvia hasta el
 * siguiente reinicio. O sea: un fallo que se cura solo si tocas lo que no
 * tiene nada que ver, que es la peor forma de que algo no se reporte.
 *
 * Y LO QUE HACIA MIENTRAS TANTO esta medido y escrito en main.c, donde esta
 * la llamada: en AM/BLU la I/Q llega a la interrupcion SIN mezclar a banda
 * base -eso lo hace nco_mezcla() mas tarde, ya en demod_am.c-, asi que la
 * senal vive entre 6 y 40 kHz del centro y cada carril cruza el umbral por
 * limpia que sea. Un tono perfecto al 49% del fondo de escala a 20 kHz del
 * oscilador aparcado se tiraba. Y tirar un bloque no es solo no oirlo:
 * demod_am_process_raw() vuelve en su guarda, la mitad del buffer de salida
 * no se refresca y se repiten 2,67 ms de audio ya sonado, hasta 375 veces
 * por segundo -siseo-, y ademas ese bloque no le llega a NINGUN
 * decodificador: huecos en SSTV, en el fax, en RTTY y en todo lo demas.
 *
 * La decision de apagarlo ya estaba tomada y razonada ("SE APAGA DEL TODO",
 * ver main.c); lo que fallaba era donde se ejecutaba. Ahora el valor por
 * omision ES cero, que no depende de que nadie pase por ningun sitio. El
 * codigo y el contador se quedan para el dia que la regla mire la
 * ENVOLVENTE en vez de cada carril; mientras tanto sdr_rx_get_descartes()
 * dice cero, que es la verdad.
 */
static uint8_t s_chequeo_corrupcion = 0U;

void sdr_rx_set_chequeo_corrupcion(uint8_t on)
{
    s_chequeo_corrupcion = (on != 0U) ? 1U : 0U;
}

/*
 * LA ISR LLEGO TARDE: LAS DOS BANDERAS PUESTAS A LA VEZ.
 *
 * Si esta ISR se retrasa mas de media vuelta del DMA, HTF y FTF estan
 * puestas las dos. La mitad vieja ya la esta pisando el DMA -es circular-
 * asi que NO se puede recuperar: se coge la nueva y la otra se pierde.
 *
 * Eso era correcto y era SILENCIOSO, que es lo que estaba mal: no habia
 * forma de saber que pasaba ni cada cuanto. s_hook_runs existia y no lo
 * leia nadie en todo el proyecto. Ahora se cuenta y se puede mirar.
 */
static volatile uint32_t s_rx_tarde = 0U;

uint32_t sdr_rx_get_tarde(void)
{
    return s_rx_tarde;
}

/* Cuantos bloques se han descartado por parecer corruptos. Sin esto, el
 * descarte -y su repeticion de 2,67 ms- no deja rastro ninguno. */
static volatile uint32_t s_rx_descartes = 0U;

uint32_t sdr_rx_get_descartes(void)
{
    return s_rx_descartes;
}

/*
 * LOS TRES DE GOLPE, PARA EL DEDO - 26/10/2026, revision a fondo.
 *
 * Mismo motivo que gd32_i2s_cuentas_cero(), y van siempre juntos con
 * aquella: el renglon de audio de la ventana de Informacion enseña los de
 * los dos modulos en la misma linea, asi que ponerlos a cero por separado
 * seria comparar un numero de hoy con otro de hace tres horas.
 */
void sdr_rx_cuentas_cero(void)
{
    s_rx_ferr_count = 0U;
    /*
     * Y EL DE RXORERR NO SE VA A CERO SI LA BANDERA SIGUE PUESTA -
     * 26/10/2026, decimotercera vuelta de la revision a fondo.
     *
     * Este contador cuenta flancos (ver la ISR). Si la bandera resulta
     * estar PEGADA -el caso que la ISR deja por confirmar-, ponerlo a cero
     * aqui lo dejaba en cero PARA SIEMPRE, porque ya no puede haber otro
     * flanco. Y las instrucciones del renglon de Informacion dicen "tocar,
     * mirar un rato, volver; la diferencia ES el dato": el usuario tocaba,
     * y a partir de ahi la celda leia 0 mientras el audio seguia saliendo
     * torcido. O sea, la averia leyendose como "todo bien", que es la
     * direccion peor para un diagnostico.
     *
     * Dejandolo en 1 cuando la bandera esta puesta, el numero sigue
     * diciendo la verdad despues del toque: "hay un desbordamiento vivo que
     * no se ha limpiado". Y si la bandera se borra sola -el otro caso-,
     * s_rx_over_ant vale 0 y esto es el cero de siempre.
     */
    s_rx_over_count = (uint32_t)(s_rx_over_ant ? 1U : 0U);
    s_rx_descartes  = 0U;
    s_rx_tarde      = 0U;
}

/* La regla del bloque corrupto vive en User/rx_corrupto.c, fuera de esta
 * interrupcion, para que el simulador pueda medirla. Ver alla el porque. */
static int16_t s_ferr_snapshot[SDR_RX_FERR_SNAPSHOT_FRAMES * 2U];
static volatile uint8_t s_ferr_snapshot_ready = 0U;

uint8_t sdr_rx_get_ferr_snapshot(int16_t *i_out, int16_t *q_out, uint32_t n)
{
    uint32_t k;

    if (s_ferr_snapshot_ready == 0U) {
        return 0U;
    }
    if (n > SDR_RX_FERR_SNAPSHOT_FRAMES) {
        n = SDR_RX_FERR_SNAPSHOT_FRAMES;
    }
    for (k = 0; k < n; k++) {
        i_out[k] = s_ferr_snapshot[2U * k];
        q_out[k] = s_ferr_snapshot[2U * k + 1U];
    }
    s_ferr_snapshot_ready = 0U; /* consumed - next FERR can capture again */
    return 1U;
}

void DMA0_Channel3_IRQHandler(void)
{
    const int16_t *half = 0;
    uint8_t ferr_this_block = 0U;
    uint8_t htf = 0U, ftf = 0U;

    if (dma_interrupt_flag_get(DMA0, DMA_CH3, DMA_INT_FLAG_HTF) == SET) {
        dma_interrupt_flag_clear(DMA0, DMA_CH3, DMA_INT_FLAG_HTF);
        half = &s_raw_buf[0];
        s_pending_half = 0U;
        htf = 1U;
    }
    if (dma_interrupt_flag_get(DMA0, DMA_CH3, DMA_INT_FLAG_FTF) == SET) {
        dma_interrupt_flag_clear(DMA0, DMA_CH3, DMA_INT_FLAG_FTF);
        half = &s_raw_buf[s_raw_half_words];
        s_pending_half = 1U;
        ftf = 1U;
    }
    /*
     * Las dos a la vez = hemos llegado tarde y se pierde la mitad vieja.
     * Ver el comentario de s_rx_tarde: no se puede recuperar, pero se
     * cuenta.
     *
     * Y CON LA MITAD QUE SE ESCOGE HAY UNA LETRA PEQUEÑA - 26/10/2026,
     * tercera vuelta de la revision a fondo. Con las dos banderas puestas
     * `half` acaba apuntando a la SEGUNDA, sin condicion. Eso es correcto
     * si el retraso cayo entre media vuelta y una vuelta enteras -orden
     * HTF, FTF: la nueva es la segunda-. Si el retraso paso de UNA VUELTA
     * -HTF, FTF, HTF- la nueva es la PRIMERA y la segunda es justo la que
     * el DMA esta pisando ahora mismo: se le entrega al discriminador medio
     * bloque viejo pegado a medio bloque que se esta sobreescribiendo, que
     * no suena a repeticion sino a chasquido fuerte.
     *
     * Las banderas son pegajosas y no cuentan cuantas vueltas, asi que
     * desde aqui no se puede distinguir; haria falta mirar
     * dma_transfer_number_get(). No se hace porque para llegar ahi hacen
     * falta 5,33 ms sin atender esta linea y la unica interrupcion por
     * encima son dos instrucciones. Queda escrito para que el dia que
     * s_rx_tarde se mueva nadie busque el sintoma equivocado.
     */
    if (htf && ftf) { s_rx_tarde++; }

    {
        /*
         * *** 05/08/2026, FIXED after a severe regression *** - this
         * used to also do `discard = SPI_DATA(SPI1)` here, copied from
         * sdr_rx_resync_spi()'s clear sequence. That's safe there
         * because DMA isn't running yet at that point - but THIS ISR
         * runs with DMA0/CH3 actively, continuously consuming SPI_DATA
         * via its own peripheral request (DMAREN). A manual CPU read of
         * the same register here can race the DMA controller for the
         * same word, and every FERR occurrence (frequent) was another
         * chance to do it - real hardware logs showed this compounding
         * into full-scale-saturated raw I/Q and near-100% FERR, far
         * worse than before this read existed. Just reading SPI_STAT
         * (no DATA touch) is enough to count/flag FERR without
         * touching the data path DMA owns.
         */
        uint32_t stat = SPI_STAT(SPI1);
        if ((stat & SPI_STAT_FERR) != 0U) {
            s_rx_ferr_count++;
            ferr_this_block = 1U;
        }
        /*
         * Y EL DESBORDAMIENTO, QUE ES LA OTRA AVERIA Y LA UNICA QUE PIERDE
         * MUESTRAS - 26/10/2026, sexta vuelta de la revision a fondo.
         *
         * La palabra de estado ya esta en el registro y lleva dentro
         * RXORERR, y no la miraba nadie. Fuera de aqui, RXORERR solo se
         * toca en sdr_rx_resync_spi(), que por su propio comentario "solo
         * corre en el arranque y en un cambio de tasa", y en trazas que la
         * compilacion de serie no incluye.
         *
         * Y NO ES LO MISMO QUE FERR. FERR dice que el sincronismo de trama
         * se torcio; RXORERR dice que llego una palabra y el DMA todavia no
         * se habia llevado la anterior, o sea UNA PALABRA PERDIDA. Si se
         * pierde un numero impar, todas las muestras siguientes entran con
         * la trama corrida: lo que se lee como I es Q. Para el espectro eso
         * casi no se ve -es una potencia-; para el discriminador de FM, que
         * vive de la fase, cambiar I por Q es conjugar la señal, y eso es
         * audio torcido y aspero de forma CONTINUA hasta que el usuario
         * cruce un cambio de tasa. O sea la averia que se cura sola al
         * tocar algo que no tiene nada que ver, que es la peor de encontrar.
         *
         * Es ademas el gemelo de entrada del TXURERR que se añadio el mismo
         * dia en gd32_i2s.c, y por el mismo motivo: el blit de la pantalla y
         * el IPA son maestros del bus y pueden robarle acceso a la SRAM al
         * DMA del audio.
         *
         * Es EL numero del renglon "rf" de la ventana de Informacion, y el
         * FERR ya no esta ahi: ver el comentario de ese renglon en main.c,
         * que cuenta por que meter el FERR en esa celda la saturaba en tres
         * segundos. El FERR se sigue contando y se lee con
         * sdr_rx_get_ferr_count().
         *
         * Y LO QUE CUENTA SON FLANCOS, NO BLOQUES CON LA BANDERA PUESTA -
         * 26/10/2026, duodecima vuelta de la revision a fondo. Aqui ponia
         * un "if (bandera) contador++" a secas, y eso podia dejar el
         * instrumento inservible.
         *
         * El motivo: la secuencia que borra RXORERR en este silicio es
         * leer SPI_DATA y DESPUES SPI_STAT - esta escrito arriba en este
         * mismo fichero y es lo que hace sdr_rx_resync_spi()-. Esta
         * interrupcion lee SOLO STAT, y a proposito: la lectura de DATA se
         * quito el 05/08/2026 por la regresion que cuenta el comentario de
         * aqui arriba, y no va a volver.
         *
         * QUEDA POR CONFIRMAR si la lectura continua que el DMA hace de
         * SPI_DATA vale como primera mitad de esa secuencia -el periferico
         * no puede distinguir un acceso del DMA de uno de la CPU-. Si
         * vale, la bandera se borra cada bloque. Si no vale, se queda
         * puesta PARA SIEMPRE desde el primer desbordamiento.
         *
         * Con el "if" a secas, el segundo caso contaba 375 veces por
         * segundo: la celda "rf" llegaba a su tope de 999 en DOS SEGUNDOS Y
         * MEDIO y ya no volvia a decir nada, ni despues de tocar el
         * renglon. O sea exactamente la averia por la que el FERR se saco
         * de esa celda (ver su comentario en main.c).
         *
         * Contando flancos vale en los dos casos: si la bandera se borra
         * sola, cada bloque con desbordamiento es un flanco y el numero es
         * el mismo que antes; si se queda pegada, cuenta 1 y se queda en 1,
         * que dice la verdad -"ha pasado"- sin destrozar el instrumento.
         *
         * COMO SE CONFIRMA, cuando haya placa delante: entrar en FM ancha
         * con el espectro pintando, tocar el renglon de audio, y mirar
         * "rf". Si sube de uno en uno y se queda quieto, la bandera se
         * borra sola. Si se queda clavado en 1 mientras el audio suena
         * torcido, esta pegada, y entonces el unico que la limpia es cruzar
         * un cambio de tasa, que es quien llama a sdr_rx_resync_spi().
         */
        if ((stat & SPI_STAT_RXORERR) != 0U) {
            if (s_rx_over_ant == 0U) { s_rx_over_count++; }
            s_rx_over_ant = 1U;
        } else {
            s_rx_over_ant = 0U;
        }
    }

    if ((half != 0) && (ferr_this_block != 0U) && (s_ferr_snapshot_ready == 0U)) {
        uint32_t k;
        uint32_t n = SDR_RX_FERR_SNAPSHOT_FRAMES;
        if (n > (s_raw_half_words / 2U)) {
            n = s_raw_half_words / 2U;
        }
        for (k = 0; k < (2U * n); k++) {
            s_ferr_snapshot[k] = half[k];
        }
        s_ferr_snapshot_ready = 1U;
    }

    /*
     * *** 05/08/2026, REPLACED after a second real regression *** -
     * this used to skip a block purely because SPI_STAT_FERR was set
     * (ferr_this_block above). Real hardware logs then showed FERR
     * firing on ~70% of blocks in some WFM sessions (highly variable
     * run to run, 0 to 400+/window, likely genuine hardware timing
     * margin - see aic3204_rate_switch_reset()'s comment for that
     * whole investigation) while the DC-removed I/Q correlation
     * diagnostic kept coming back "inconclusive" or shift=0 for most
     * of those same FERR-flagged blocks - meaning FERR fires far more
     * often than the actual sample data looks bad. Skipping on FERR
     * alone, at a 70% rate, meant the TX buffer almost never got
     * refreshed - reported as complete silence in WFM, which is worse
     * than the noise this was meant to fix. Now does the SAME kind of
     * per-sample wild-jump check rx_capture_looks_corrupted() already
     * uses at lock time (see main.c, RX_LOCK_JUMP_THRESHOLD's comment)
     * but on THIS block, every block, cheaply (plain integer deltas,
     * a few thousand cycles worst case at 512 samples - trivial next
     * to WFM's ~190k/532k cycle budget) - only skips a block that
     * genuinely LOOKS corrupted, regardless of whether FERR happened
     * to be set for it, which should skip far less often and preserve
     * far more real audio.
     */
    {
        uint8_t corrupted = 0U;
        if ((half != 0) && (s_chequeo_corrupcion != 0U)) {
            corrupted = sdr_rx_bloque_corrupto(half, s_raw_half_words / 2U);
        }
        if (corrupted != 0U) { s_rx_descartes++; }
        s_bloque_parecio_roto = corrupted;
    }

    /*
     * EL CORRECTOR DE ESPEJO, AQUI Y EN NINGUN OTRO SITIO - 07/10/2026.
     *
     * Esa señal es el espejo de otra, y el espejo sale del desequilibrio
     * entre I y Q. El porque esta entero en iqbal.h.
     *
     * El SITIO es lo unico que tiene miga. Esta es la unica linea del
     * proyecto por la que pasan TODAS las muestras una sola vez: por aqui
     * salen las dos ramas, la del demodulador -el gancho, justo debajo- y
     * la de la pantalla -sdr_rx_poll_block_iq(), que lee este mismo buffer-.
     * Corregir aqui es corregir las dos a la vez y exactamente una vez.
     * Ponerlo en las dos por separado seria corregir dos veces el camino que
     * usa las dos, y acabar enseñando en el espectro una señal distinta de
     * la que se oye.
     *
     * Y va DESPUES del chequeo de corrupcion, para no meter un bloque de
     * basura en el promedio: en un bloque roto las muestras pueden venir con
     * los canales cambiados, que es exactamente lo que este corrector mide.
     *
     * PERO QUE NADIE LO LEA COMO "NO ENTRAN LOS BLOQUES CON FERR"
     * 26/10/2026, segunda vuelta de la revision a fondo. Aqui ponia eso, y
     * no es verdad: la bandera que se mira es la del chequeo por SALTOS
     * -sdr_rx_bloque_corrupto()-, no la de FERR. La de FERR se calcula unas
     * lineas mas arriba, en ferr_this_block, y solo alimenta la foto de
     * diagnostico.
     *
     * Y es a proposito, por lo que cuenta el bloque grande de arriba: el
     * FERR de este hardware se dispara en el 70 % de los bloques de algunas
     * sesiones de FM ancha mientras las muestras de esos mismos bloques
     * salen bien en el diagnostico de correlacion. Cerrarle la puerta al
     * corrector por FERR seria tirar siete de cada diez medidas por una
     * bandera que no dice lo que parece decir.
     *
     * Lo que SI conviene saber es que s_chequeo_corrupcion arranca apagado
     * -y main.c lo deja apagado-, asi que hoy esta guarda no excluye nada.
     * Es el canje que esta escrito en la cabecera de ese interruptor: en FM
     * ancha descartar bloques salia mas caro que el ruido que evitaba.
     */
    /*
     * Y DESDE EL 07/12/2026 CON INTERRUPTOR, por el muestreo directo de
     * VLF: sin par en cuadratura este lazo no corrige, fabrica. El porque
     * entero esta en sdr_rx_iqbal(), en la cabecera. Arranca encendido, asi
     * que mientras nadie lo llame esto se porta igual que siempre.
     */
    if ((half != 0) && (s_bloque_parecio_roto == 0U) && (s_iqbal_on != 0U)) {
        /* half apunta dentro de s_raw_buf, que no es const; el const de la
         * variable local es para el gancho, que no debe escribir. */
        int16_t *b = &s_raw_buf[(half == &s_raw_buf[0]) ? 0U : s_raw_half_words];
        /*
         * Los dos, y EN ESTE ORDEN. El plano se come la parte constante del
         * desequilibrio -que es la grande; su constante de tiempo son 10,9 s a
         * 96 kHz, no "un segundo" como ponia aqui: mide uno de cada ocho
         * bloques. Corregido el 27/10/2026- y el de
         * banda ancha se queda con lo que depende de la frecuencia, que es
         * poco y tarda cuatro. Al reves, el de banda ancha tendria que
         * cargar tambien con la parte plana y los dos lazos se pelearian por
         * la misma magnitud. Ver iqancho.h.
         */
        /*
         * SOLO EL ESTRECHO. EL ANCHO SE QUEDA FUERA - 08/10/2026.
         *
         * ERA CIERTO Y YO LLEVABA TRES HIPOTESIS FALLADAS. Mire el coste de
         * la interrupcion del 4415, el de los repintados del panel y el del
         * detector; los tres eran defectos de verdad, los tres los arregle, y
         * la averia seguia. Lo que no mire fue lo que yo mismo habia metido
         * EN ESTA interrupcion el dia anterior, que es por donde pasan TODAS
         * las muestras de TODOS los modos.
         *
         * Medido, 60 s de audio del ADC a 96 kHz:
         *
         *     iqbal_bloque()    13,0 ms      el corrector estrecho
         *     iqa_bloque()     123,2 ms      el ancho, de seis tomas
         *
         * NUEVE VECES Y MEDIA. El ancho es un filtro complejo de seis tomas
         * sobre el conjugado, muestra a muestra, a 96 kHz: ese es su precio y
         * no se puede abaratar sin quitarle tomas. El estrecho son dos
         * multiplicaciones y una suma.
         *
         * Y LO QUE DAN NO ESTA EN PROPORCION. El estrecho es el que arregla
         * el espejo que se veia en la radio -de 25 a 86 dB de rechazo-.
         * El ancho solo añade algo EN LOS BORDES de la banda, donde el
         * estrecho se queda en 5,8 dB y el ancho llega a 24,5. Eso es una
         * mejora fina; lo otro era la averia. Pagar nueve veces mas por el
         * remate, dentro de una interrupcion, y que la radio pierda
         * pulsaciones, es un cambio malo.
         *
         * Asi que el ancho sale del camino de siempre. El codigo se queda
         * -esta escrito y medido, y su banco sigue pasando- para cuando haya
         * sitio o alguien lo quiera a mano.
         */
        iqbal_bloque(b, s_block_samples);
    }

    /*
     * Y AQUI SE VA ARMANDO LA VENTANA DE 512 - 07/12/2026.
     *
     * VA DESPUES DEL CORRECTOR a proposito: lo que se copia tiene que ser
     * exactamente lo mismo que se lleva sdr_rx_poll_block_iq(), que lee
     * este buffer YA corregido. Copiando antes, el espectro fino y el
     * normal enseñarian dos cosas distintas de la misma señal.
     *
     * SOLO SE ACEPTA la mitad 0 seguida de la mitad 1, que es el unico
     * par que va seguido en el tiempo. Cualquier otra cosa -una mitad
     * perdida porque el bucle llego tarde, una mitad que el chequeo de
     * corrupcion marco, un cambio de tamaño de bloque- deja la ventana a
     * cero y se vuelve a empezar: mas vale un cuadro menos que un cuadro
     * con un salto en medio, que en una transformada sale como un suelo
     * de ruido falso de punta a punta.
     *
     * LA REGLA SE MUDO A LA CABECERA - 07/12/2026, con el muestreo directo.
     * Lo que decide cuando se acepta una mitad y cuando se tira el par es
     * ahora sdr_rx_par_paso(), en sdr_rx.h: misma logica, misma linea de
     * maquina -es `static inline` y esta es la unica llamada-, pero
     * compilable fuera de la radio y por tanto medible. Ver el banco
     * deepsdr-ui/sim/vlf_ventana.c.
     */
    {
        uint8_t que = 0U;
        uint8_t copia = 0U;
        uint8_t nuevo;

        if (s_par_quiero != 0U)          { que |= SDR_PAR_PEDIDA; }
        if (half != 0)                   { que |= SDR_PAR_MITAD; }
        if (s_block_samples == (uint32_t)SDR_RX_BLOCK_SAMPLES) {
            que |= SDR_PAR_PEQUENO;
        }
        if (s_bloque_parecio_roto != 0U) { que |= SDR_PAR_ROTA; }
        if ((half != 0) && (half != &s_raw_buf[0])) {
            que |= SDR_PAR_SEGUNDA;
        }

        nuevo = sdr_rx_par_paso(s_par_estado, que, &copia);

        if (copia != 0U) {
            uint8_t segunda = (uint8_t)(copia == 2U);
            const int16_t *o = &s_raw_buf[segunda ? s_raw_half_words : 0U];
            int16_t *d = &s_raw_buf[PAR_BASE
                                    + (segunda ? (PAR_PALABRAS / 2U) : 0U)];
            uint8_t real = s_par_real;
            uint32_t j;

            if (real == 0U) {
                for (j = 0; j < (PAR_PALABRAS / 2U); j++) { d[j] = o[j]; }
            } else {
                /*
                 * MUESTRA REAL: el canal elegido a la I y cero a la Q. El
                 * buffer del DMA no se toca, asi que el audio y el gancho
                 * del demodulador reciben lo mismo de siempre. El porque de
                 * cero -y no el canal duplicado- esta en sdr_rx_par_real().
                 */
                uint32_t c = (real == 2U) ? 1U : 0U;

                for (j = 0; j < (uint32_t)SDR_RX_BLOCK_SAMPLES; j++) {
                    d[2U * j]      = o[2U * j + c];
                    d[2U * j + 1U] = 0;
                }
            }
            __DMB();
        }

        /* Y el estado DESPUES de copiar, nunca antes: ver sdr_rx_par_paso(). */
        s_par_estado = nuevo;
    }

    /*
     * EL GANCHO, LEIDO UNA SOLA VEZ - 09/10/2026.
     *
     * Estaba escrito como `if (s_block_hook != 0) { s_block_hook(half); }`,
     * que son DOS lecturas del mismo puntero global. Y main.c lo pone a
     * cero -sdr_rx_set_block_hook(0)- con el canal del DMA y su linea de
     * interrupcion TODAVIA VIVOS: sdr_rx_stop() viene cuatro lineas
     * despues. Si la interrupcion cae entre la comprobacion y la llamada,
     * salta a la direccion cero.
     *
     * En esta compilacion gcc se lo guarda en un registro y por eso no ha
     * pasado nunca; pero eso es suerte del optimizador, no una garantia. Y
     * aqui un fallo de CPU NO reinicia: HardFault_Handler es un bucle
     * infinito y no hay perro guardian, asi que la pantalla se queda
     * congelada con el DMA repitiendo el ultimo trozo de audio para
     * siempre. Con el puntero copiado a una local, la ventana no existe.
     *
     * Y NO se pone volatile: volatile obligaria a releerlo, que es
     * exactamente lo contrario de lo que hace falta.
     */
    {
        void (*gancho)(const int16_t *) = s_block_hook;

        if ((half != 0) && (gancho != 0)) {
            gancho(half);
            s_hook_runs++;
        }
    }
}

uint32_t sdr_rx_poll_block_iq(int16_t *i_out, int16_t *q_out, uint32_t max_n)
{
    uint32_t n;
    uint8_t half;
    uint32_t base;
    uint32_t primask;

    /* Take (and clear) the ISR's pending-half note atomically. */
    primask = __get_PRIMASK();
    __disable_irq();
    half = s_pending_half;
    s_pending_half = 0xFFU;
    __set_PRIMASK(primask);

    if (half == 0xFFU) {
        return 0U;
    }

    /* NOTE: while we de-interleave half N here, the DMA is writing
     * the other half - unless the main loop was so late that the ISR
     * already flipped again, in which case a torn block is possible.
     * That was equally true of the old flag-polling version, and for
     * a DISPLAY consumer a rare torn spectrum frame is acceptable;
     * the audio path (the hook, in ISR context) is never affected. */
    base = (half == 0U) ? 0U : s_raw_half_words;
    {
        /* Lo que pide el que llama, sin pasarse de lo que hay. Ver el
         * comentario de esta funcion en sdr_rx.h. */
        uint32_t tope = (max_n < s_block_samples) ? max_n : s_block_samples;

        for (n = 0; n < tope; n++) {
        /* de-interleave: even=left ADC channel, odd=right ADC channel */
            i_out[n] = s_raw_buf[base + 2U * n];
            q_out[n] = s_raw_buf[base + 2U * n + 1U];
        }
    }
    (void)s_last_half_delivered; /* superseded by the ISR model */
    return 1U;
}

/*
 * LA VENTANA DE 512, PARA EL QUE DIBUJA.
 *
 * No hace falta apagar la interrupcion para leerla: mientras el estado
 * vale 2 la interrupcion no escribe ahi -lo comprueba antes de tocar
 * nada-, y el unico que lo baja de 2 es este lector. O sea que la ventana
 * es suya hasta que la suelta.
 */
uint32_t sdr_rx_poll_par_iq(int16_t *i_out, int16_t *q_out)
{
    uint32_t n;

    if ((s_par_quiero == 0U) || (s_par_estado != SDR_PAR_LLENA)) {
        return 0U;
    }
    for (n = 0; n < PAR_MUESTRAS; n++) {
        i_out[n] = s_raw_buf[PAR_BASE + 2U * n];
        q_out[n] = s_raw_buf[PAR_BASE + 2U * n + 1U];
    }
    __DMB();
    s_par_estado = SDR_PAR_VACIA;
    return 1U;
}

void sdr_rx_par(uint8_t on)
{
    s_par_quiero = (uint8_t)(on ? 1U : 0U);
    s_par_estado = SDR_PAR_VACIA;
}

uint8_t sdr_rx_par_puesto(void) { return s_par_quiero; }

/*
 * EL CANAL, Y POR QUE EL ORDEN DE ESTAS DOS LINEAS BASTA.
 *
 * Main escribe, la interrupcion lee. Si el cambio cae justo entre las dos
 * mitades de un par, la ventana saldria con una mitad de cada canal; con
 * el estado puesto a cero DESPUES del canal eso no puede publicarse:
 *
 *   - si la interrupcion no ha corrido todavia, se encuentra la ventana a
 *     cero y empieza de nuevo con el canal nuevo;
 *   - y si ha corrido en medio y ha llegado a dejarla completa, la linea
 *     de abajo la tira igual, porque se ejecuta despues.
 *
 * Un cuadro perdido al cambiar de canal es exactamente lo que se quiere.
 */
void sdr_rx_par_real(uint8_t canal)
{
    s_par_real = (uint8_t)((canal > 2U) ? 0U : canal);
    s_par_estado = SDR_PAR_VACIA;
}

uint8_t sdr_rx_par_real_puesto(void) { return s_par_real; }

void sdr_rx_iqbal(uint8_t on) { s_iqbal_on = (uint8_t)(on ? 1U : 0U); }

uint8_t sdr_rx_iqbal_puesto(void) { return s_iqbal_on; }
