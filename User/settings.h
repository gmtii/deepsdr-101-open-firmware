#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdint.h>
#include "demod_am.h"

/*
 * Persistent settings (CONFIG.CSV, alongside CHANNEL.CSV) - built on
 * top of spi_flash.c's confirmed-working FAT12 read/write (17/08/2026:
 * chip identified as Winbond W25Q16, filesystem confirmed FAT12 and
 * confirmed to be the SAME volume the bootloader's USB-MSC mode
 * exposes for update4.bin, write path confirmed both by our own
 * read-back AND by mounting it on a PC after a real write).
 *
 * Format: plain "key,value\n" lines, no quoting/escaping - same
 * spirit as CHANNEL.CSV, and dead simple to parse/generate on a
 * bare-metal MCU without a heap (see settings.c's manual
 * parser/serializer - no sprintf/strtol, same policy as the rest of
 * this project). Unknown keys are silently ignored on load (forward
 * compatible: an older CONFIG.CSV still loads fine after this schema
 * grows); a key missing entirely just leaves that setting at whatever
 * the caller's own default already was.
 *
 * Currently covers: touch calibration (the 7 touch_calibration_t
 * fields - see touch.h), VFO frequency, demod mode, tune step, the
 * AM/SSB audio filter width, speaker volume, the AM/USB/LSB/NFM
 * sample rate choice (96kHz/48kHz - see main.c's s_nonwfm_use_48k,
 * persisted 01/09/2026 once it became a settled everyday preference
 * rather than just a bench A/B toggle), and the MS5351 crystal
 * reference frequency (ms5351_xtal_hz - see ms5351_get_xtal_hz()'s
 * comment; applied directly from settings_load(), same "no boot-order
 * dependency" reasoning as touch calibration). Does NOT currently cover memory
 * channels - CHANNEL.CSV already exists for that on this volume (727
 * bytes, format not yet reverse-engineered from this project's code)
 * and deserves its own look before deciding whether to read/write it
 * or keep it separate; out of scope for this first pass.
 *
 * 07/09/2026: five more fields added, split across the two existing
 * patterns depending on who OWNS the underlying state:
 *   - pga_gain_db_x2 (main.c's s_pga_gain_db_x2, the manual PGA
 *     ceiling - see main.c's own comment), spectrum_smooth_pct
 *     (main.c's s_spectrum_smooth_alpha, presented/stored as the same
 *     0-95% "history weight" the UI already uses rather than the raw
 *     0.0-0.95 float) and speaker_enabled (main.c's
 *     s_speaker_pa_enabled) are all static state main.c itself owns
 *     with no getter - same shape as vfo_hz/mode/volume_db_x2/
 *     nonwfm_use_48k above: passed IN by the caller on save (see
 *     settings_poll()/settings_save_now()'s new parameters) and
 *     handed back via their own have_ flag/value pair on load, for the
 *     caller to apply once boot ordering allows (PGA needs the codec
 *     already up - same as volume_db_x2 - and speaker_enabled needs
 *     speaker_pa_gpio_init() to have already run, or it would just be
 *     overwritten by that function's own GPIO-level sync of the
 *     compiled-in default).
 *   - backlight_pct is backlight.c-owned state WITH a getter
 *     (backlight_get_percent()) but, like PGA/speaker above, still
 *     needs a have_ flag/value pair rather than being applied directly
 *     from settings_load() - backlight_init() runs AFTER
 *     settings_load() in main()'s boot sequence and unconditionally
 *     calls backlight_set_percent() with the compiled-in default, so
 *     applying here first would just be clobbered a few lines later.
 *   - spectrum_style is spectrum.c-owned state (spectrum_get_style()/
 *     spectrum_set_style()) with NO such ordering hazard -
 *     spectrum_init() (called after settings_load() too) only builds
 *     the palette LUT and never touches the style - so this one IS
 *     applied directly from settings_load(), same as touch
 *     calibration and ms5351_xtal_hz, and needs no struct field at
 *     all.
 *
 * Tune step is stored as its Hz VALUE ("tune_step_hz"), not a raw
 * index into main.c's k_tune_steps[] - main.c looks up which index
 * matches on load, so a future reordering/insertion in that array
 * doesn't silently point an old saved CONFIG.CSV at the wrong step.
 *
 * Persistence policy: NOR flash write cycles are finite (~100k per
 * sector is typical for a W25Q part) - saving on every encoder tick
 * while tuning would burn through that fast for no benefit. See
 * settings_mark_dirty()/settings_poll()'s comments for the debounce
 * this module uses instead.
 */

/*
 * LOS AJUSTES "DE VALOR ENTERO" - 23/09/2026.
 *
 * Los de arriba llevan cada uno su parametro en tres firmas (build_csv,
 * settings_poll, settings_save_now) y su rama en el parser. Con once ya
 * escocia; con los diecisiete que faltaban por guardar habria sido
 * inmantenible, y sobre todo habria sido LA MISMA LISTA ESCRITA EN CUATRO
 * SITIOS, que es la clase de fallo que en este proyecto ya ha mordido cinco
 * veces (los modos, las paletas, el formato del ancho, k_act_slots, la rama
 * doble del boton Paso).
 *
 * Asi que estos van por indice contra UNA sola tabla:
 *   - settings.c tiene la tabla de claves, y su escritor y su parser son dos
 *     bucles sobre ella. Anadir un ajuste ahi es una linea.
 *   - main.c los lee y los aplica en extras_leer()/extras_aplicar(), donde
 *     vive todo lo que settings.c no tiene por que saber: rangos, setters,
 *     y en que orden se pueden aplicar en el arranque.
 *   - tools/persist_check.py comprueba que el enum, la tabla de claves y las
 *     dos funciones de main.c cubren exactamente los mismos identificadores.
 *     Es lo que sustituye al compilador, que aqui no puede ayudar.
 *
 * El valor es un int32_t con SIGNO a proposito: el suelo de la escala y el
 * silenciador son negativos. Los que son de coma flotante (el silenciador en
 * dB, el desplazamiento de RTTY, el tono de CW) se guardan redondeados a
 * entero, que es justo la resolucion que enseña la pantalla.
 */
typedef enum {
    SET_X_AGC = 0,      /* agc_profile_t: 0=manual, 1=lento, 2=medio, 3=rapido */
    SET_X_SQL,          /* silenciador, dB enteros (negativo = abierto) */
    SET_X_NR,           /* reduccion de ruido, 0..NR_STRENGTH_MAX */
    SET_X_NB,           /* noise blanker: 0=apagado, 1/2/3 = suave/medio/fuerte */
    SET_X_RFAGC,        /* AGC de RF, 0/1 */
    SET_X_ESCALA_LO,    /* suelo de la escala del espectro, dB */
    SET_X_ESCALA_HI,    /* techo de la escala del espectro, dB */
    SET_X_AUTOESC,      /* autoescala, 0/1 */
    SET_X_ZOOM,         /* 0=1x, 1=2x, 2=4x, 3=8x */
    SET_X_CONTORNO,     /* pasadas de suavizado de la traza */
    SET_X_TACTIL,       /* firmeza del tactil, 1..3 */
    /* Filtro de FI en WFM. OJO AL ORDEN, que es al reves de lo que parece:
     * 0 = ANCHO, 1 = ESTRECHO. Lo fija demod_am.h (WFM_IFBW_WIDE = 0,
     * WFM_IFBW_NARROW = 1) y aqui ponia justo lo contrario, que es
     * exactamente el texto que indujo el fallo que main.c cuenta haber
     * tenido al recortar este ajuste. 27/10/2026. */
    SET_X_IFBW,
    SET_X_RTTY_SHIFT,   /* desplazamiento, Hz */
    SET_X_RTTY_BAUD,    /* indice en la tabla de baudios */
    SET_X_RTTY_INV,     /* estacion invertida, 0/1 */
    SET_X_CW_TONO,      /* tono de CW, Hz */
    SET_X_CW_WPM,       /* indice en k_cw_wpm[] */
    SET_X_CW_AUTO,      /* autoenganche de CW, 0/1 */
    SET_X_WFVEL,        /* velocidad de la cascada, 0..3 */
    SET_X_NCO,          /* NCO de sintonia: 0=apagado (el oscilador sigue a la sintonia), 1=puesto */
    SET_X_RDS,          /* decodificador de RDS en FM ancha, 0/1 */
    SET_X_PUENTE,       /* puente de la traza del espectro, 0/1 (por defecto 1) */
    SET_X_WFX_LPM,      /* velocidad de linea del fax, indice 0..WEFAX_LPM_N-1 */
    SET_X_NOTCH,        /* notch automatico: 0=apagado, 1..4=fuerza+1 */
    /* Cortes del filtro de audio, lo*10000+hi (ver k_extra_claves[]). */
    SET_X_FIL_SSB,
    SET_X_FIL_AM,
    SET_X_FIL_SAM,
    SET_X_FIL_NFM,
    SET_X_SSTV_GUARDA,  /* fotos de SSTV al pendrive: 0=no, 1=BMP 24, 2=BMP 16 */
    SET_X_WFX_GUARDA,   /* cartas de fax al pendrive: 0=no, 1=BMP gris */
    /* Idioma de la interfaz: 0=espanol, 1=ingles (ver User/idioma.h).
     *
     * Entro AL FINAL de la lista a proposito -le toco el bit 31 de
     * `presentes`-, y el razonamiento vale para toda clave nueva: un
     * CONFIG.CSV escrito por una version anterior simplemente no la trae
     * -bit a 0- y arranca con el valor por defecto compilado. Ningun fichero
     * guardado se queda sin leer por anadir claves al final.
     *
     * Ya no es la ultima: SET_X_ENC_INV entro detras el mismo dia. Lo que no
     * se puede hacer nunca es meter una clave EN MEDIO, porque eso corre
     * todos los bits de despues y un fichero viejo se lee entero al reves. */
    SET_X_IDIOMA,
    /* Sentido del mando: 0 = como venga la placa, 1 = al reves. El
     * cableado del encoder varia entre unidades (ver encoder.h). */
    SET_X_ENC_INV,
    /*
     * ENCENDIDO DE LA REDUCCION DE RUIDO - 01/10/2026.
     *
     * Pedido por el usuario. Y era cierto.: no era que el fichero fallara,
     * es que **este dato no estaba en el fichero**. Se guardaba la
     * intensidad (SET_X_NR, "nr_strength") pero no el interruptor, asi que
     * la NR arrancaba apagada siempre por mucho que la dejaras puesta.
     *
     * Entra AL FINAL, como manda el comentario de SET_X_IDIOMA: un
     * CONFIG.CSV escrito por una version anterior no trae esta clave, su
     * bit queda a 0 y arranca con el valor compilado. Meterla en medio
     * correria los bits de todas las de despues y un fichero viejo se
     * leeria entero al reves.
     */
    SET_X_NR_ON,        /* reduccion de ruido encendida, 0/1 */
    /*
     * AJUSTE AUTOMATICO DEL RTTY - 06/10/2026. Al final, como las dos de
     * aqui arriba y por lo mismo: un CONFIG.CSV de una version anterior no
     * la trae, su bit queda a 0 y arranca con el valor compilado (encendido).
     */
    SET_X_RTTY_AUTO,    /* el RTTY se ajusta solo, 0/1 */
    /*
     * EL HUSO HORARIO EN MINUTOS - 10/10/2026. Hasta esta version la radio
     * tenia España cableada en tres sitios (hora_wwv.c, hora_rbu.c y el byte
     * 40 de EMISORAS.BIN), asi que un australiano se llevaba la hora de
     * Madrid. Ahora es un numero con signo, en MINUTOS -hay husos a media
     * hora y a cuarto de hora: India +330, Nepal +345, Chatham +765-, y el
     * que vale es el ultimo que le hayan dicho. Si falta en el CONFIG.CSV se
     * queda el que trae el byte 40 del EMISORAS.BIN, que es lo que habia.
     */
    SET_X_HUSO,         /* desplazamiento sobre UTC en minutos, -720..+840 */
    /*
     * EL AJUSTE DEL VOLTIMETRO - 12/10/2026, con el regulador de
     * 3 V. Al final, como las de aqui arriba y por lo mismo: un CONFIG.CSV
     * de una version anterior no la trae, su bit queda a 0 y arranca a
     * cero, que es "sin calibrar" - exactamente lo que es una radio que
     * nunca ha visto un multimetro-.
     */
    SET_X_VCALIB,       /* correccion del voltimetro en mV, -500..+500 */
    /*
     * EL MARGEN DE ENGANCHE DEL SAM - 12/10/2026, con el aviso recibido
     * sobre el detector sincrono enganchandose a la interferencia. Al final
     * de la lista, como todas las de aqui arriba y por lo mismo: un
     * CONFIG.CSV de una version anterior no la trae, su bit queda a 0 y
     * arranca con los 100 Hz compilados, que es justo lo que esta version
     * quiere por omision.
     */
    SET_X_SAM_MARG,     /* margen de enganche del SAM en Hz: 100/250/500/4000 */
    /*
     * LOS NOMBRES DE LAS EMISORAS SOBRE EL ESPECTRO - 15/10/2026,
     * pedido por el usuario.
     *
     * Al final de la lista, como todas las de aqui arriba y por lo mismo:
     * un CONFIG.CSV de una version anterior no la trae, su bit queda a 0 y
     * arranca APAGADA, que es como se comportaba la radio hasta hoy. Una
     * funcion nueva que se enciende sola cambia la pantalla de alguien que
     * no ha pedido nada.
     */
    SET_X_BD_ESPECTRO,  /* 0 = apagado, 1 = nombres de EMISORAS.BIN sobre el espectro */
    /*
     * SALTO DE EMISORA (JMP) - 15/10/2026, pedido por el usuario.
     *
     * Al final, por lo mismo que las de arriba: un CONFIG.CSV viejo no lo
     * trae, su bit queda a 0 y arranca APAGADO. Y aqui importa mas que en
     * otras: una radio que arranca sola en modo salto es una radio cuyo
     * mando no hace lo que el usuario espera que haga.
     */
    SET_X_JMP,          /* 0 = el mando sintoniza por pasos, 1 = salta de emisora */

    /*
     * EL SENTIDO DE LA CUADRATURA DE BANDA BAJA - 20/10/2026.
     *
     * Por debajo de 300 kHz el par en cuadratura lo hace un temporizador
     * del GD32. Su arranque ya es determinista (ver lo_gen_gd32.c), pero en
     * que SENTIDO queda es una propiedad de la placa que no se puede medir
     * desde el firmware. Por eso se puede invertir a mano, y por eso se
     * guarda: se prueba una vez y no se vuelve a tocar.
     *
     * Al final, como las de arriba: un CONFIG.CSV viejo no lo trae, su bit
     * queda a 0 y arranca sin invertir, que es como se ha comportado
     * siempre.
     */
    SET_X_IQ_INV,       /* 0 = cuadratura normal, 1 = I/Q invertida */
    /* Aqui vivio "wefax_centro", los puntos que se corria el renglon de fax
     * al entregarlo. Se fue el 20/10/2026 con el boton que lo movia: el
     * centrado se elige ahora al acabar la carta, con una linea vertical
     * sobre la imagen entera, y no es un ajuste que sobreviva al apagado
     * sino una decision por carta. Ver User/wfx_recoloca.h.
     *
     * Un CONFIG.CSV viejo trae la clave; no pasa nada, las que no estan en
     * k_extra_claves[] se ignoran al leer. */
    /*
     * ======================================================================
     * EL ANCHO DEL PASO BANDA DE CW - 24/10/2026, avisado por el usuario.
     * ======================================================================
     *
     * Y era cierto, y es el mismo fallo que el de la reduccion de ruido del
     * 01/10: NO ES QUE EL FICHERO FALLARA, ES QUE ESTE DATO NO ESTABA EN EL
     * FICHERO.
     *
     * El mando afina el paso banda de CW de 100 a 800 Hz de cincuenta en
     * cincuenta -ver el camino de ENCODER_TARGET_FILTRO en main.c- y esa
     * rama hasta llamaba a settings_mark_dirty(), o sea que el fichero se
     * reescribia... sin el numero dentro. Al encender, el ancho de CW se
     * sacaba del selector compartido de ancho de audio, que solo tiene tres
     * posiciones (1.000, 500 y 250 Hz), asi que cualquier valor afinado a
     * mano se perdia y aparecia uno de esos tres.
     *
     * Marcar sucio y no guardar el dato es peor que no marcar: deja la
     * cuenta cuadrada por fuera -el fichero se escribe- mientras el ajuste
     * se pierde igual, y por eso no se habia visto.
     *
     * Al final de la lista, como todas las de aqui arriba y por lo mismo: un
     * CONFIG.CSV de una version anterior no la trae, su bit queda a 0 y el
     * ancho de CW sale de donde salia, que es exactamente lo que hacia esa
     * radio hasta hoy.
     */
    SET_X_CW_BW,        /* paso banda de CW en Hz, 100..800 */
    /*
     * EL SILENCIADOR DE FM ANCHA LLEVA SU PROPIO NUMERO - 26/10/2026,
     * decimocuarta vuelta de la revision a fondo.
     *
     * Y hace falta, porque los dos silenciadores miden COSAS DISTINTAS en
     * escalas que no se solapan. El de AM/NFM mide el NIVEL de la señal; el
     * de FM ancha mide el RUIDO de arriba del multiplex, que es un numero
     * que sube cuando la señal baja. Compartir el ajuste, que es lo que se
     * hizo al meterlo esta misma tarde, sale asi:
     *
     *     mando       en AM/NFM          en FM ancha
     *      -10..0     abierto            abierto
     *       4..30     por debajo del     correcto
     *                 suelo de ruido
     *      36..60     correcto           MUDA, hasta una local
     *
     * O sea que un umbral razonable de onda media dejaba la FM comercial
     * callada del todo -con el medidor de S lleno y el RDS decodificando- y
     * encima se guardaba en el fichero, asi que sobrevivia al apagado y la
     * radio aparecia muerta sin que nada lo explicara.
     *
     * Al final de la lista, como todas las de aqui arriba y por lo mismo: un
     * CONFIG.CSV de una version anterior no la trae, su bit queda a 0 y el
     * silenciador de FM arranca apagado, que es como estaba esa radio hasta
     * hoy.
     */
    SET_X_SQL_WFM,      /* silenciador de FM ancha, dB enteros */
    /*
     * LA GANANCIA DE ENTRADA DE FM ANCHA, APARTE - 28/10/2026.
     *
     * *** Pedido por el usuario: que la de serie sean 25 dB, y que si se
     * cambia se guarde. ***
     *
     * Hasta hoy la FM ancha no tenia ganancia PROPIA: apply_demod_mode()
     * ponia el tope del codec (47,5 dB) al entrar, con el argumento de que
     * a 100 MHz el mezclador pierde 25 dB y "hace falta todo lo que hay".
     * Eso vale con antena de hilo y una emisora lejana; con una antena
     * decente y una local satura, y el mando no servia de nada porque el
     * valor vivo se tiraba a la basura al salir del modo.
     *
     * Ahora son dos ajustes de verdad, uno por familia:
     *
     *     pga_gain_db_x2   lo tuyo fuera de FM ancha (ya existia)
     *     pga_wfm_db_x2    lo tuyo DENTRO de FM ancha (esta clave)
     *
     * Entrar en FM ancha pone el segundo, salir repone el primero, y el
     * mando escribe el que corresponda al modo en el que estes. Ninguno
     * de los dos pisa al otro, que es lo que pasaba antes.
     *
     * Al final de la lista, como todas las de arriba: un CONFIG.CSV de una
     * version anterior no la trae, su bit queda a 0 y la FM ancha arranca
     * con CONFIG_PGA_WFM_DB_X2, el valor de serie.
     */
    SET_X_PGA_WFM,      /* ganancia de entrada en FM ancha, medios dB (0..95) */
    /*
     * Y UNA POR CADA UNO DE LOS OCHO MODOS DE PANEL ENTERO - 29/10/2026.
     *
     * Con 20 dB de ganancia HFDL perdia paquetes y con 35 va mejor, y una
     * por modo, no una compartida.
     *
     * EL ORDEN ES EL DE pga_digi_t EN main.c y tiene que seguir siendolo:
     * extras_leer() y extras_aplicar() recorren el array con un bucle
     * desde SET_X_PGA_FT8, asi que mover una de sitio aqui mueve la
     * ganancia de otro modo. Van las ocho seguidas a proposito, para que
     * ese bucle exista y no haya ocho lineas que copiar mal.
     *
     * Al final de la lista, como todas: un CONFIG.CSV anterior no las
     * trae, sus bits quedan a 0 y cada modo arranca con su valor de
     * serie -20,0 dB en siete y 35,0 en HFDL-.
     */
    SET_X_PGA_FT8,
    SET_X_PGA_HFDL,
    SET_X_PGA_WSPR,
    SET_X_PGA_AIS,
    SET_X_PGA_ALE,
    SET_X_PGA_JTTY,
    SET_X_PGA_STANAG,
    SET_X_PGA_IDENT,
    /*
     * LOS MILISEGUNDOS DE CADA CUADRO DEL PANADAPTADOR, Y EL CERO QUE LO
     * PARA - 30/10/2026: dentro del menu se escuchaba mejor y sin
     * interferencias, porque el panadaptador deja de repintar.
     *
     * Se guarda porque es un ajuste de RUIDO, no de gusto: el repintado
     * mete hasta 10 dB de siseo en el audio -medido- y quien lo baja o lo
     * congela no quiere volver a hacerlo en cada arranque. Antes no se
     * guardaba y la fila lo decia: "se toca para bajarlo; no se guarda".
     */
    SET_X_FPS_MS,
    /*
     * LA DERIVA DEL CRISTAL DEL RELOJ, EN CENTESIMAS DE PPM - 18/11/2026.
     *
     * Pedido por el usuario que propuso RWM. Se guarda porque medirla
     * cuesta DIAS -ver rtc_deriva.h-: perderla en cada apagado seria
     * hacerle empezar de cero cada vez, que es justo lo que convierte una
     * funcion util en una que nadie usa.
     *
     * Al final, como manda el comentario de SET_X_IDIOMA: un CONFIG.CSV de
     * una version anterior no la trae, su bit queda a 0 y arranca en cero,
     * que es "sin calibrar" y es lo correcto.
     */
    SET_X_RTC_PPM,
    /*
     * LA CUARTA LINEA DEL BANCO DE FILTROS, PA5 - 06/12/2026.
     *
     * El banco de entrada se maneja con tres patillas -PA1, PA2 y PA5- y
     * las cuatro posiciones documentadas salen SOLO de PA1 y PA2: PA5 esta
     * a cero en las cuatro. rf_lpf.h lo lleva apuntado desde que se
     * escribio el modulo, con la sospecha de que sea un bypass, un
     * atenuador o un rango de mas, y con el encargo de ampliar el modulo
     * si resultaba serlo en vez de dejar el pin al aire.
     *
     * Con el dial llegando a 480 MHz por el tercer armonico esa sospecha
     * deja de ser teorica: si PA5 es el bypass del filtro, AHI esta la
     * sensibilidad en UHF, porque la posicion mas alta del banco es un
     * paso-bajo de 180 MHz y 435 MHz esta muy por encima.
     *
     * ESTO NO ES UN AJUSTE DE GUSTO NI SABEMOS QUE HACE. Es un
     * interruptor para MEDIR: se pone, se mira el medidor sobre una señal
     * conocida, y se apunta. Por defecto va APAGADO, que es exactamente lo
     * que hacia la radio hasta hoy.
     *
     * Se guarda porque una medida a medias que se pierde al apagar es una
     * medida que no se termina.
     *
     * Al final de la lista, como manda el comentario de SET_X_IDIOMA.
     */
    SET_X_LPF_PA5,      /* cuarta linea del banco de filtros, 0/1 */
    /*
     * EL RANGO DEL BANCO DE FILTROS, A LA FUERZA - 06/12/2026.
     *
     * 0 = automatico, que es lo de siempre. 1..4 = esa posicion y solo
     * esa, pase lo que pase con el dial.
     *
     * Mismo motivo que SET_X_LPF_PA5 y la misma categoria: no es un
     * ajuste de escucha, es un interruptor para MEDIR. Los cuatro tramos
     * estan documentados hasta 180 MHz y lo que hacen por encima no lo
     * sabe nadie; con el dial llegando a 480 eso ya no es teorico.
     *
     * Se pone en el CONFIG.CSV, con `lpf_rango,3`.
     */
    SET_X_LPF_RANGO,    /* 0 = automatico, 1..4 = fijo */
    /*
     * EL ESPECTRO FINO - 07/12/2026.
     *
     * 0 = la transformada de siempre, del tamaño del bloque de audio.
     * 1 = la de 512, que es el doble de resolucion en hercios por bin.
     * Lo que hace y lo que cuesta esta delante de sdr_rx_par(), en
     * sdr_rx.h.
     *
     * Se guarda porque es una preferencia de como se mira el espectro,
     * no un interruptor de medir: quien lo quiere, lo quiere siempre.
     * Nace APAGADO, que es lo que la radio ha hecho hasta hoy.
     *
     * Se pone en el CONFIG.CSV, con `rbw_fina,1`.
     *
     * Al final de la lista, como manda el comentario de SET_X_IDIOMA.
     */
    SET_X_RBW_FINA,     /* 0 = normal, 1 = 512 bins */
    SET_X_LPF_EDGES,
    SET_X_N
} settings_extra_id_t;

typedef struct {
    int32_t  v[SET_X_N];
    /* Un bit por clave, en vez de diecisiete have_*: el que esta a 0 es una
     * clave que no venia en el fichero (primer arranque, o un CONFIG.CSV de
     * antes de que existiera), y ahi manda el valor por defecto de quien
     * llama, igual que con los have_ de arriba. */
    /* Pasa de 32 a 64 bits el 24/09/2026: con los cuatro cortes de filtro
     * de la etapa 34 la cuenta llegaba a 31 de 32, y quedarse a una clave
     * del tope es quedarse sin sitio la proxima vez. Ampliarlo cuesta
     * cuatro bytes de RAM y quita el problema de en medio, que es mejor
     * que empezar a empaquetar valores en bits y hacer CONFIG.CSV
     * ilegible para quien lo abra en el ordenador. */
    uint64_t presentes;
} settings_extra_t;

/* One flag+value pair per optional field - see settings_load()'s
 * comment. Grouped into a struct (rather than a growing list of
 * settings_load() out-parameters) so adding another persisted setting
 * later is one new pair of fields here, not a signature change
 * rippling through every caller. */
typedef struct {
    uint8_t      have_vfo_hz;
    uint32_t     vfo_hz;
    uint8_t      have_mode;
    demod_mode_t mode;
    uint8_t      have_tune_step_hz;
    uint32_t     tune_step_hz;
    uint8_t      have_audio_bw;
    audio_bw_t   audio_bw;
    uint8_t      have_volume_db_x2;
    int16_t      volume_db_x2;
    uint8_t      have_nonwfm_use_48k;
    uint8_t      nonwfm_use_48k;
    uint8_t      have_pga_gain_db_x2;
    int16_t      pga_gain_db_x2;      /* 0-95, 0.5dB units - see main.c's PGA_MIN_X2/PGA_MAX_X2 */
    uint8_t      have_spectrum_smooth_pct;
    uint8_t      spectrum_smooth_pct; /* 0-95 percent - see main.c's SPECTRUM_SMOOTH_MIN/MAX */
    uint8_t      have_speaker_enabled;
    uint8_t      speaker_enabled;     /* 0/1 */
    uint8_t      have_backlight_pct;
    uint8_t      backlight_pct;       /* 0-100, see backlight.h - backlight_set_percent() clamps up to its own floor */
    uint8_t      have_att_rin_level;
    uint8_t      att_rin_level;       /* 0=10k/1=20k/2=40k - aic3204_rin_t, see main.c's s_rf_agc_rin_level */
    uint8_t      have_tema_idx;
    uint8_t      tema_idx;            /* indice en k_temas[] de main.c: paleta de la interfaz + paleta del waterfall */
    /*
     * LA PALETA DE LA CASCADA, Y POR QUE YA NO SE APLICA SOLA - 07/10/2026,
     * la paleta puesta a TURBO, y al reiniciar salia SMOKE "aunque en el
     * fichero pone Turbo". El fichero no se estaba ignorando: se leia y se
     * machacaba.
     *
     * Asi que ahora tiene su par have_/valor como todos los que dependen del
     * orden, y main.c la aplica DESPUES del tema. El tema propone; lo que
     * guardaste manda.
     */
    uint8_t      have_spectrum_palette;
    uint8_t      spectrum_palette;    /* indice en la tabla de spectrum.c */
    settings_extra_t extra;           /* los de tabla, ver settings_extra_id_t */
} settings_loaded_t;

/* Reads CONFIG.CSV (if present) and:
 *   - applies touch calibration directly via touch_set_calibration(),
 *     if and only if ALL 7 fields were present (a partially-written
 *     or corrupt file must not silently apply a half-built
 *     calibration - see settings.c's comment);
 *   - fills the rest of `*out` field-by-field, each with its own
 *     have_* flag, for the CALLER to apply (unlike touch calibration,
 *     these have ordering dependencies on the rest of main()'s boot
 *     sequence - demod_am_init() for mode/audio_bw, the real LO tune
 *     for vfo_hz - that settings.c has no business knowing about; see
 *     main()'s boot sequence for exactly where/why each one gets
 *     applied). A have_* flag left at 0 means that key wasn't present
 *     (first boot, or an older CONFIG.CSV from before that key
 *     existed) - the caller's own pre-set default should stand.
 * Returns 1 if CONFIG.CSV was found and at least one recognized key
 * was parsed from it, 0 otherwise. Call once at boot, after
 * spi_flash_init(). */
uint8_t settings_load(settings_loaded_t *out);

/* spectrum_style is applied directly against spectrum.c inside
 * settings_load() itself (see this file's header comment on why it
 * has no ordering hazard) - unlike everything else in
 * settings_loaded_t, there is no have_/value pair for it because the
 * caller never needs to touch it. */

/* Marks settings as changed - does NOT write to flash immediately,
 * see this file's header comment on write-cycle wear.
 * settings_poll() is what actually saves, debounced. Safe/cheap to
 * call from a hot path (e.g. every encoder tick during tuning) -
 * that's the whole point of debouncing here instead of at each call
 * site. */
/*
 * Mira si la cadena de clusters de CONFIG.CSV es seguida y, si no, lo
 * reescribe para que lo sea. Se llama UNA VEZ al arrancar: con la cadena
 * rota cada guardado se hace por el camino bloqueante y son unos 176 ms
 * de parón cada vez. Ver su comentario en settings.c.
 */
void settings_cadena_repara(void);

void settings_mark_dirty(void);

/* Si settings_poll() va a hacer algo o se va a ir por donde ha venido. Ver
 * settings_hay_faena() en settings.c. */
uint8_t settings_hay_faena(void);

/* Cuantos guardados de CONFIG.CSV han terminado bien y cuantos han fallado
 * desde que arranco, y cuando fue el ultimo bueno. Sale en la ventana de
 * informacion: ver el comentario de los contadores en settings.c. */
void settings_cuentas(uint16_t *ok, uint16_t *mal, uint32_t *ultimo_ms);

/* Call once per main loop iteration (cheap - just a timestamp check
 * when nothing is dirty, or one small non-blocking step of an
 * in-progress save - see spi_flash.h's async-save comment). If
 * settings_mark_dirty() was called at least SETTINGS_SAVE_DEBOUNCE_MS
 * ago (see settings.c) and nothing has re-marked dirty since, starts
 * a save via spi_flash_async_save_start() - non-blocking, spread over
 * many subsequent settings_poll() calls instead of freezing the main
 * loop (and with it spectrum/waterfall drawing) for the flash chip's
 * own erase/program time. Same "wait for things to settle before
 * committing" idea as a text editor's autosave either way, so a
 * session of continuous tuning results in ONE save once you stop, not
 * one per encoder detent. Pass the CURRENT live value of everything
 * this module persists - it has no other way to know them.
 * pga_gain_db_x2/spectrum_smooth_pct/speaker_enabled/att_rin_level are
 * the four main.c-owned values (07-08/09/2026) with no getter -
 * backlight_pct and spectrum_style are NOT parameters here, since
 * settings.c reads those two straight from backlight_get_percent()/
 * spectrum_get_style() itself (see this file's header comment). */
void settings_poll(uint32_t vfo_hz, demod_mode_t mode, uint32_t tune_step_hz, audio_bw_t audio_bw, int16_t volume_db_x2, uint8_t nonwfm_use_48k,
                    int16_t pga_gain_db_x2, uint8_t spectrum_smooth_pct, uint8_t speaker_enabled, uint8_t att_rin_level,
                    uint8_t tema_idx, const settings_extra_t *extra);

/* Saves immediately, no debounce - for events that are already
 * naturally rare/deliberate (the touch calibration wizard finishing
 * is the current use, see main.c's touch_calib_done_callback()) where
 * waiting for the debounce window would just be a pointless delay
 * before the thing the user just did for its own sake gets persisted.
 * Same four trailing parameters as settings_poll() above. */
void settings_save_now(uint32_t vfo_hz, demod_mode_t mode, uint32_t tune_step_hz, audio_bw_t audio_bw, int16_t volume_db_x2, uint8_t nonwfm_use_48k,
                        int16_t pga_gain_db_x2, uint8_t spectrum_smooth_pct, uint8_t speaker_enabled, uint8_t att_rin_level,
                    uint8_t tema_idx, const settings_extra_t *extra);

#endif /* SETTINGS_H */
