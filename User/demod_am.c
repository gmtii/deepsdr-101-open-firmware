#include <string.h>  /* memset(): ver demod_am_set_wfm_ifbw() */
#include "demod_am.h"
#include "semibanda.h"
#include "agc.h"
#include "nco.h"
#include "rds.h"
#include "nb.h"
#include "dcf77.h"
#include "sam.h" /* DEMOD_MODE_SAM - 21/08/2026 */
#include "rapido.h" /* rapido_atan2(): ver fm_discriminate() */
#include "bip.h"    /* bip_mete(): el pitido de los avisos, al final del bloque */
#include "config.h"
#include "sdr_rx.h"
#include "gd32_i2s.h"
#include "gd32f4xx.h"
#include "debug_uart.h"
#include "arm_math.h"
#include "nr_ss.h" /* Spectral Subtraction NR, AM/USB/LSB only - see
                    * this file's NR INTEGRATION comment above the
                    * decimate/interpolate instances it reuses. */
#include "hfdl_modo.h" /* HFDL se engancha a la I/Q diezmada - ver el
                        * comentario en el paso 1 del proceso. */
#include "anotch.h" /* notch automatico, etapa 35 - va justo detras de la
                     * reduccion de ruido y a la misma tasa. */
#include "audiofil.h" /* filtro de audio de dos cortes, etapa 34 */
#include "rtty.h" /* RTTY decoder, USB/LSB only - see this file's
                    * RTTY INTEGRATION comment. */
#include "cw.h"   /* decodificador de CW, USB/LSB, se engancha en el
                     * mismo sitio y sobre el mismo audio que el RTTY */
#include "navtex.h"
#include "psk31.h"     /* decodificador de NAVTEX - ver donde se llama abajo */
#include "wefax.h"      /* y el de WEFAX, en el mismo sitio */
#include "sstv.h"       /* y el de SSTV */
#include "hell.h"       /* y el de Feld-Hell */
#include "ft8_modo.h"
#include "wspr_modo.h"
#include "ais_modo.h"
#include "ale_modo.h"  /* y el de FT8 - etapa 30 */
#include "jtty_modo.h"
#include "stanag_modo.h" /* JTTY: banda lateral a 12 kHz, como FT8 y WSPR */
#include "ident.h"        /* y el IDENT, que come de ese mismo sitio */
#include "ax25.h"       /* y el de APRS, que se engancha en la rama de FM */
#include "dsc.h"        /* y el DSC, que come del camino de banda lateral */
#include "rtty_scope.h" /* dedicated audio-domain tuning scope for RTTY,
                           * see this file's RTTY INTEGRATION comment
                           * and rtty_scope.h's own "why a separate FFT"
                           * story. */
#include <math.h> /* atan2f() for the WFM discriminator - see demod_am.h's
                    * WFM note on why this uses libm instead of
                    * arm_atan2_f32() (not present in this project's
                    * pruned CMSIS-DSP tree). */

#define SPK_EN_PORT GPIOB
#define SPK_EN_PIN  GPIO_PIN_7

/*
 * EL FILTRO DE CANAL Y EL PASO BAJO DE AUDIO. Los dos son Butterworth
 * paso bajo de cuarto orden -dos biquads DF1 de CMSIS en cascada cada
 * uno-, diseñados aparte por transformada bilineal con precompensacion a
 * fs = 96 kHz (eran 48 kHz, y 192 antes de eso; el por que esta en el
 * comentario de SDR_RX_BLOCK_SAMPLES en sdr_rx.h). Se regeneraron con
 * exactamente el mismo metodo de "cada etapa de biquad normalizada por su
 * cuenta a ganancia unidad en continua" que ya usaban los valores de
 * antes, y eso se comprobo reproduciendo primero bit a bit los
 * coeficientes de 48 kHz con ese metodo -que a su vez ya estaban
 * comprobados contra los originales de 192- antes de fiarse de el para
 * estos:
 *
 *   CHF_COEFFS:  -3 dB a unos 4 kHz. El filtro de canal, aplicado a I y
 *                a Q.
 *   ALPF_COEFFS: QUITADO EL 24/10/2026. Era el paso bajo de audio de
 *                -3 dB a unos 6 kHz. Lo sustituyo el filtro de dos
 *                cortes de audiofil.c y se quedo sin usar; ver el
 *                bloque "AQUI VIVIAN CUATRO FILTROS" mas abajo.
 *
 * El orden de los coeficientes es el convenio DF1 de CMSIS:
 * {b0,b1,b2,a1,a2}, con
 * y[n] = b0*x[n] + b1*x[n-1] + b2*x[n-2] + a1*y[n-1] + a2*y[n-2]
 * -a1 y a2 vienen ya con el signo que CMSIS espera, o sea cambiado
 * respecto a la forma de libro "-a1*y[n-1] - a2*y[n-2]"-. Los dos
 * filtros se comprobaron con numeros -respuesta en frecuencia en los
 * codos de diseño y bastante mas alla- antes de meterlos aqui. Para
 * retocar cualquiera de los dos codos se regenera el array de diez
 * valores entero: no se editan coeficientes sueltos a mano, porque los
 * cinco de cada etapa van juntos.
 *
 * Lo de arriba vale hoy para CHF_COEFFS. ALPF_COEFFS fue del NFM desde el
 * 02/08/2026 -AM, USB y LSB se pasaron a su propio selector de tres
 * posiciones- y los cuatro acabaron sin usar cuando llego el filtro de dos
 * cortes; ver mas abajo.
 *
 * *** 01/09/2026: se añadieron los equivalentes de 48 kHz
 * -CHF_48K_COEFFS y el ALPF_48K_COEFFS de entonces- al lado de estos de
 * 96; la historia entera de la tasa de 48 kHz -mejor relacion señal a
 * ruido y mas holgura de procesador- esta en el comentario de
 * demod_am_set_active_rate() en demod_am.h. Esos valores de
 * 48 kHz NO son una deduccion nueva: se recuperaron literalmente del
 * codigo real de la epoca de 48 kHz de este mismo proyecto -un ZIP que el
 * usuario todavia guardaba de antes de la migracion a 96- y despues se
 * volvieron a comprobar por separado reproduciendolos de cero con scipy
 * -el mismo metodo de unidad por etapa, fc = 4000 y 6000, fs = 48000-
 * antes de fiarse de ellos. Las dos fuentes coinciden bit a bit.
 * demod_am_set_active_rate() elige que par de instancias de CMSIS corre
 * de verdad en cada bloque; el mecanismo entero esta en esa funcion -es
 * una reinicializacion de CMSIS de verdad, no un cambio de puntero de
 * coeficientes, porque los buffers de estado del diezmador, el
 * interpolador y el Hilbert de mas abajo tambien tienen que enterarse del
 * cambio de tamaño; ver el comentario de DEC_BLOCK_SAMPLES_MAX-.
 */
#define CHF_STAGES 2U
static const float32_t CHF_96K_COEFFS[CHF_STAGES * 5U] = {
    0.0137494f, 0.0274987f, 0.0137494f,  1.5590543f, -0.6140518f,
    0.0155017f, 0.0310034f, 0.0155017f,  1.7577536f, -0.8197604f
};
static const float32_t CHF_48K_COEFFS[CHF_STAGES * 5U] = {
    0.0458208332f, 0.0916416663f, 0.0458208332f,  1.1847620863f, -0.3680454189f,
    0.0562284500f, 0.1124569000f, 0.0562284500f,  1.4538656576f, -0.6787794575f
};

/*
 * ======================================================================
 * EL MISMO FILTRO DE CANAL, PERO ANCHO - 10/12/2026.
 * ======================================================================
 *
 * Pedido por el dueno despues de ver que el arbol del colaborador deja
 * subir el corte de arriba del audio hasta 9.900 Hz.
 *
 * POR QUE HACE FALTA. El mando del audio no manda solo: delante hay un
 * filtro de CANAL de -3 dB a 4 kHz aplicado a I y a Q, o sea que por
 * encima de ahi no llega nada que el filtro de audio pueda dejar pasar.
 * Subir el corte de audio a 9.900 sin tocar esto habria sido un mando que
 * se mueve y no hace nada, que es peor que no tenerlo.
 *
 * COMO SE HAN SACADO. Con el mismo metodo que los de arriba y comprobado
 * de la misma forma: se reprodujeron primero los dos juegos que ya habia
 * -los de 4 kHz a 96 y a 48 kHz- bit a bit, y solo entonces se cambio la
 * frecuencia de codo a 12 kHz. Butterworth de cuarto orden, dos biquads,
 * bilineal con precompensacion, cada etapa normalizada a ganancia unidad
 * en continua. Si hay que retocar el codo se regeneran los diez valores
 * enteros; no se edita un coeficiente suelto.
 *
 * LO QUE DEJA PASAR, calculado y medido en sim/chf_ancho.c:
 *
 *             1 kHz    6 kHz   9.900 Hz   12 kHz   15 kHz
 *     96 kHz  -0,00    -0,01    -0,74     -3,01    -9,39
 *     48 kHz  -0,00    -0,00    -0,44     -3,01   -14,18
 *
 * O sea que a 9.900 el que manda vuelve a ser el filtro de audio, que es
 * justo lo que se queria.
 *
 * DONDE SE USA Y DONDE NO. Solo en AM y solo con el corte de arriba por
 * encima de 6.000, y nunca con una emisora horaria en marcha: DCF77, MSF,
 * WWV y BPM salen por la rama de AM y lo que decide su decodificador es
 * cuanto ruido entra, asi que abrirles el canal al doble seria pagar
 * ruido por un ancho que no usan. En banda lateral y en SAM no se toca
 * tampoco: ahi el resto de la cadena no esta hecha para ese ancho, y un
 * numero que sube en pantalla sin que suba lo que se oye es la misma
 * mentira de antes por otro lado.
 */
#define CHF_ANCHO_CORTE_HZ 6000U   /* por encima de aqui, el filtro ancho */

static const float32_t CHF_ANCHO_96K_COEFFS[CHF_STAGES * 5U] = {
    0.0885794f, 0.1771587f, 0.0885794f,  0.8553979f, -0.2097154f,
    0.1152580f, 0.2305160f, 0.1152580f,  1.1130299f, -0.5740619f
};
static const float32_t CHF_ANCHO_48K_COEFFS[CHF_STAGES * 5U] = {
    0.2598915f, 0.5197831f, 0.2598915f,  0.0000000f, -0.0395661f,
    0.3616157f, 0.7232313f, 0.3616157f,  0.0000000f, -0.4464627f
};

/*
 * ======================================================================
 * AQUI VIVIAN CUATRO FILTROS DE AUDIO QUE YA NO USABA NADIE - 24/10/2026.
 * ======================================================================
 *
 * Quitado en la revision a fondo pedida por el usuario.
 *
 * Eran ALPF_COEFFS -el paso bajo de ~6 kHz que en su dia corria para FM
 * estrecha- y el trio de anchos elegibles de AM y banda lateral
 * -ALPF_4K0/2K3/1K8, uno por cada posicion del selector-, cada uno con sus
 * dos juegos de coeficientes para 48 y 96 kHz, sus cuatro cascadas de CMSIS
 * y sus cuatro vectores de estado.
 *
 * El ancho de audio paso al filtro de DOS CORTES -alto y bajo a la vez- de
 * audiofil.c, y desde entonces el que corre de verdad es ese y nada mas:
 * `s_fil_inst[s_fil_act]`, o el de CW cuando la telegrafia esta puesta. Las
 * cuatro cascadas se quedaron declaradas y, peor, INICIALIZADAS en cada
 * cambio de tasa, sin que ninguna pasara por
 * arm_biquad_cascade_df1_f32() ni una sola vez.
 *
 * Lo que costaban eran unos 176 bytes de RAM y unos 320 de flash. Lo que
 * costaban DE VERDAD era el comentario del paso 3 de
 * demod_am_process_raw(), que seguia describiendo con detalle un reparto
 * -"NFM: unconditionally s_alpf_inst ... AM/USB/LSB: whichever of the three
 * s_audio_bw picked"- que llevaba meses sin existir. Ese es el tipo de
 * comentario que le hace perder una tarde al siguiente que venga a tocar el
 * ancho de banda.
 *
 * El diseño de aquellos filtros -Butterworth de cuarto orden, dos biquads
 * en cascada, bilineal con scipy a 96 kHz- esta contado en docs/CAMBIOS.md,
 * por si algun dia hiciera falta volver a ellos.
 */

/*
 * EL PASO BAJO DE AUDIO DEL WFM: Butterworth de cuarto orden -dos
 * biquads DF1 de CMSIS en cascada, la misma forma y el mismo convenio
 * que CHF_COEFFS de mas arriba-, -3 dB a unos 15 kHz con
 * fs = 192 kHz. Diseñado aparte con scipy.signal.butter -bilineal, el
 * metodo de diseño de filtros que ya usa el proyecto- y comprobado con
 * numeros en los puntos que importan para la FM comercial:
 *
 *   de 100 Hz a 10 kHz: practicamente plano, de 0 a -0,15 dB. La banda
 *                       de audio comercial pasa casi sin tocar.
 *   15 kHz:             -3,01 dB, el codo de diseño.
 *   19 kHz:             -9,21 dB, que hunde el tono piloto de estereo.
 *   23 kHz:             -15,95 dB, la falda de arriba del piloto.
 *   38 kHz:             -36,52 dB, la subportadora de L-R, bien dentro
 *                       de la banda eliminada.
 *
 * *** 05/08/2026: vuelta a 192 kHz ***. Se rediseño brevemente para 48
 * kHz el 04/08/2026, cuando el proyecto paso AM, banda lateral y NFM a
 * 48, pero el WFM solo se quedo elegible a esa velocidad
 * -fundamentalmente demasiado estrecha, ver la nota del WFM en
 * demod_am.h- durante un dia: el 05/08/2026 el WFM paso a tener su
 * propio camino de proceso, solo a 192 kHz (demod_wfm_process_raw()),
 * asi que este filtro -que usa SOLO esa funcion- vuelve a su diseño
 * original, igual que estaba antes del 04/08/2026.
 *
 * Esta es una instancia y un estado APARTE del filtro de audio de AM y
 * banda lateral. El codo mas estrecho de voz se llevaria por delante casi
 * todo lo que hace que merezca la pena escuchar FM comercial, asi que el
 * WFM tiene su propio filtro mas ancho en vez de compartirlo. Por que el objetivo son 15 kHz
 * y no 53 o mas esta en la nota del WFM de demod_am.h: recepcion solo en
 * mono, sin decodificar la subportadora de estereo.
 */
/*
 * EL FILTRO DE CANAL DEL WFM, ANTES DEL DISCRIMINADOR (IFBW), añadido el
 * 01/09/2026 y pedido por el usuario. Al contrario que los
 * WFM_ALPF_WIDE/NORM/NARROW_COEFFS de arriba, que son de audio y dan
 * forma al sonido YA DEMODULADO, detras del discriminador, este filtra
 * el I/Q COMPLEJO EN CRUDO, antes de que fm_discriminate() lo vea
 * siquiera: ver el paso "0a. Desintercalar" de demod_wfm_process_raw(),
 * que es justo donde se aplica. La nota del WFM en demod_am.h explica
 * por que si no corre el discriminador sobre I/Q sin filtrar en
 * absoluto, con los +/-96 kHz enteros de Nyquist; eso sigue siendo la
 * opcion ANCHA y por defecto de aqui, que no se aplica a ningun canal
 * -se salta entera, es una no-operacion de verdad y no un filtro muy
 * ancho, asi que quien no toque este mando se queda con el mismo camino
 * de señal byte a byte que antes-. La opcion ESTRECHA aplica este MISMO
 * filtro igual a I y a Q -un paso bajo "complejo" en el sentido de que
 * trata igual la parte real y la imaginaria de la señal analitica, no de
 * que sus coeficientes sean complejos- con un codo de -3 dB de verdad
 * ancho, 80 kHz: ni de lejos los 4 kHz de CHF_COEFFS de AM y banda
 * lateral, ni siquiera los 6,25 de NFM_CHF_COEFFS, que es exactamente
 * por lo que esos filtros de canal nunca sirvieron para el WFM -ver la
 * nota del WFM en demod_am.h- y por lo que este es nuevo en vez de
 * reaprovechar ninguno.
 *
 * PARA QUE SIRVE: tirar el ruido y cualquier otra señal que ande por la
 * parte de fuera de la captura de +/-96 kHz -energia del canal de al
 * lado, ruido de banda ancha- antes de que llegue al discriminador, en
 * las emisoras que lo agradecen: señales flojas, o una banda llena. Los
 * canales de FM comercial van separados 200 kHz -aqui 400- en Europa, y
 * 100 -aqui 200- en otras regiones, asi que hay energia de fuera del
 * canal de verdad dentro del propio ancho de captura de este receptor
 * siempre que una emisora vecina tambien venga fuerte.
 *
 * POR QUE 80 kHz Y NO MAS ESTRECHO: el peor caso de la propia FM
 * comercial son +/-75 kHz de desviacion de pico -terreno de la regla de
 * Carson-. Con 80 kHz quedan solo 5 kHz de margen por encima de eso, y
 * se comprobo con numeros (scipy sosfreqz) que aun asi es lo bastante
 * suave justo en el borde: solo -0,41 dB de atenuacion y unos 22,5
 * microsegundos de muestra -4,3 muestras- de retardo de grupo a 75 kHz,
 * subiendo a rechazo de verdad -34,8 dB- en 90 kHz. Un codo mas apretado
 * empezaria a recortar y distorsionar picos legitimos de desviacion
 * completa, y no solo a quitar ruido. Aqui no hay piloto ni
 * subportadora de estereo que proteger -de eso se ocupan los WFM_ALPF_*,
 * mas adelante y sobre el audio ya demodulado, no este filtro-, asi que
 * los 80 kHz salen solo de la envolvente de desviacion y de ninguna
 * consideracion sobre subportadoras.
 *
 * Butterworth de cuarto orden (scipy `signal.butter(4, 80000, fs=192000,
 * output='sos')`), con el mismo cambio de signo para el DF1 de CMSIS que
 * explica el comentario de WFM_ALPF_WIDE/NORM/NARROW_COEFFS de arriba.
 * Comprobado con numeros, no sobre la placa:
 *   -3 dB en 79.992 Hz. 1 kHz: 0,00 dB; 60 kHz: -0,00; 75 kHz: -0,41;
 *   80 kHz: -3,01; 90 kHz: -34,77; 96 kHz: -239,86 -o sea que al borde
 *   de Nyquist no llega practicamente nada de energia-.
 *   Retardo de grupo: 0,35 muestras a 1 kHz, 1,23 a 60 kHz y 4,32 a 75
 *   kHz. Suave, sin pico cerca del codo que haga sospechar de
 *   resonancias en los saltos rapidos de desviacion.
 *
 * El propio wfm_ifbw_t -WFM_IFBW_WIDE y WFM_IFBW_NARROW- se declara en
 * demod_am.h, al lado de demod_am_set_wfm_ifbw() y
 * demod_am_get_wfm_ifbw(); el por que del mando esta alli. Este
 * comentario va solo del diseño del filtro.
 */
#define WFM_IFBW_STAGES 2U
static const float32_t WFM_IFBW_NARROW_COEFFS[WFM_IFBW_STAGES * 5U] = {
    0.4998149976f, 0.9996299951f, 0.4998149976f, -1.1847620863f, -0.3680454189f,
    1.0000000000f, 2.0000000000f, 1.0000000000f, -1.4538656576f, -0.6787794575f
};

#define WFM_ALPF_STAGES 2U
/*
 * *** 01/09/2026: tres anchos elegibles donde antes habia un solo filtro
 * fijo de 15 kHz (WFM_ALPF_COEFFS) ***, pedido por el usuario: darle al
 * WFM un mando de ancho de banda de verdad en vez de un codo clavado.
 * Reaprovecha el selector audio_bw_t/s_audio_bw y la casilla BW que YA
 * existian para el filtro de audio de tres posiciones de AM y banda
 * lateral -ver el comentario de demod_am_set_audio_bw() en demod_am.h-
 * en vez de añadir una cuarta casilla al menu: los tres valores de la
 * enumeracion significan ahora "15 kHz / 8 kHz / 4 kHz" estando en WFM,
 * en lugar de "4,0 / 2,3 / 1,8 kHz" estando en AM o banda lateral. El
 * mismo mando fisico, con significado segun el modo; el cambio de
 * rotulo esta en el caso de WFM de badges_draw() y en
 * menu_tile_bw_refresh(), en main.c, y por que esto es ya un mando vivo
 * tambien en WFM y no solo en AM, USB y LSB, en el comentario de
 * audio_bw_button_callback().
 *
 * ANCHO (15 kHz) es el filtro original sin tocar, con los coeficientes
 * byte a byte iguales a los que se entregaron antes de este cambio:
 * elegirlo no cambia el sonido en nada. NORMAL (8 kHz) y ESTRECHO (4
 * kHz) cambian fidelidad por menos siseo y menos ruido de multitrayecto
 * en emisoras flojas, con el mismo espiritu de "AUDIO_BW_2K3 y 1K8 para
 * señales flojas o sucias" que las opciones estrechas de AM y banda
 * lateral.
 *
 * Los tres son Butterworth de cuarto orden (scipy `signal.butter(4, fc,
 * fs=192000, output='sos')`), pasados a la forma [b0,b1,b2,a1,a2] del
 * DF1 de CMSIS con a1 y a2 CAMBIADOS DE SIGNO respecto al convenio de
 * scipy: el DF1 de CMSIS es
 * y[n] = b0*x[n] + b1*x[n-1] + b2*x[n-2] + a1*y[n-1] + a2*y[n-2], con
 * realimentacion POSITIVA, al reves que el y[n] = ... - a1*y[n-1] -
 * a2*y[n-2] de scipy. El metodo de generacion es el mismo que el del
 * propio WFM_ALPF_WIDE_COEFFS, y reproducir con el los coeficientes de
 * ANCHO sirvio de comprobacion de que el metodo era correcto antes de
 * diseñar NORMAL y ESTRECHO -eso esta en las notas de trabajo del
 * proyecto, no aqui-. Los puntos de -3 dB reales y las atenuaciones de
 * referencia, comprobados con numeros (scipy sosfreqz) y no medidos
 * sobre la placa:
 *
 *   ANCHO    (fc = 15000 Hz): -3 dB en 14.988 Hz. 1 kHz: -0,00 dB;
 *            8 kHz: -0,03; 15 kHz: -3,01; 19 kHz: -9,20; 23 kHz:
 *            -15,96; 38 kHz: -36,52. (Sin cambios respecto al
 *            WFM_ALPF_COEFFS original; por que importan justo esos
 *            puntos del piloto y la subportadora esta en la nota del
 *            WFM de demod_am.h: recepcion solo en mono, y el trabajo
 *            entero de este filtro, ademas de la fidelidad de voz y
 *            musica, es hundir el piloto de 19 kHz y la subportadora
 *            de L-R de 38 kHz lo bastante como para que no batan
 *            audiblemente contra la banda de audio.)
 *   NORMAL   (fc = 8000 Hz):  -3 dB en 7.992 Hz. 1 kHz: -0,00 dB;
 *            4 kHz: -0,02; 8 kHz: -3,02; 15 kHz: -22,37; 19 kHz:
 *            -30,99; 38 kHz: -58,87.
 *   ESTRECHO (fc = 4000 Hz):  -3 dB en 3.996 Hz. 1 kHz: -0,00 dB;
 *            2,5 kHz: -0,10; 4 kHz: -2,99; 8 kHz: -24,27; 15 kHz:
 *            -46,58; 19 kHz: -55,22.
 *
 * NORMAL y ESTRECHO hunden el piloto y la subportadora todavia mas que
 * ANCHO -caen mas rapido y empezando mas abajo-, asi que ninguno de los
 * dos necesito su propia comprobacion contra esos dos puntos de
 * referencia: ANCHO ya era por diseño el caso de margen mas apretado.
 */
static const float32_t WFM_ALPF_WIDE_COEFFS[WFM_ALPF_STAGES * 5U] = {
    0.0020570668f, 0.0041141336f, 0.0020570668f,  1.2287186181f, -0.3932293820f,
    1.0000000000f, 2.0000000000f, 1.0000000000f,  1.4942806865f, -0.6943470431f
};
static const float32_t WFM_ALPF_NORM_COEFFS[WFM_ALPF_STAGES * 5U] = {
    0.0002131387f, 0.0004262775f, 0.0002131387f,  1.5590543011f, -0.6140517819f,
    1.0000000000f, 2.0000000000f, 1.0000000000f,  1.7577536095f, -0.8197604429f
};
static const float32_t WFM_ALPF_NARROW_COEFFS[WFM_ALPF_STAGES * 5U] = {
    0.0000155517f, 0.0000311034f, 0.0000155517f,  1.7695043485f, -0.7847733318f,
    1.0000000000f, 2.0000000000f, 1.0000000000f,  1.8885559539f, -0.9048522288f
};

/*
 * EL DESENFASIS DEL WFM, un paso bajo de un polo:
 * y[n] = ALFA*y[n-1] + (1-ALFA)*x[n], con
 * ALFA = exp(-1/(fs*tau)), fs = 192 kHz y tau = 50 us -la constante de
 * tiempo de desenfasis de Europa, del CCIR; este receptor esta hecho y
 * se usa en España, ver la nota del WFM en demod_am.h. Las emisiones de
 * Estados Unidos usan 75 us, que serian ALFA = 0,9329119604f: si algun
 * dia hay que poder elegir, se añade una bandera en ejecucion, no se
 * cambia la constante a secas-. El codo sale en unos 3,18 kHz
 * (1/(2*pi*tau)), que es el que casa con el preenfasis que aplican los
 * transmisores comerciales. Saltarse esta etapa hace que el audio de
 * WFM suene aspero y cargado de agudos, no en otra frecuencia, asi que
 * es un fallo facil de no notar en el banco a la primera.
 *
 * De vuelta a su valor original de 192 kHz el 05/08/2026; el por que
 * esta en el comentario de WFM_ALPF_COEFFS, justo encima.
 */
#define WFM_DEEMPH_ALPHA 0.9010751057f

/*
 * ======================================================================
 * EL SILENCIADOR DE FM ANCHA, POR RUIDO DE ALTA FRECUENCIA
 * 26/10/2026, decimotercera vuelta de la revision a fondo. Pedido por el
 * usuario despues de acotar entre los dos de donde venia el siseo.
 * ======================================================================
 *
 * POR QUE NO LO HABIA. La cabecera de demod_wfm_process_raw() lo dice con
 * todas las letras desde que se partio la funcion: "no squelch, no NR ...
 * squelch/NR were never wired up for WFM either". Y se nota: en FM ancha
 * el firmware clava el PGA en el tope, asi que entre emisoras -o sin
 * antena- el discriminador recibe RUIDO, la fase da vueltas al azar y sale
 * ruido a todo trapo. Eso no es una averia, es lo que hace cualquier
 * receptor de FM; lo que falta es lo que lo tapa.
 *
 * POR QUE NO SE MIDE EL NIVEL, QUE ES LO QUE HACE EL DE AM. Porque en FM
 * el nivel no dice si hay emisora: el discriminador sale de un atan2, o
 * sea que NO depende de la amplitud. Una emisora floja y una local dan la
 * misma salida. Medir el nivel obligaria a reajustar el mando cada vez que
 * cambias de emisora, que es justo lo que los receptores de FM NO hacen.
 *
 * LO QUE SI LO DICE: EL RUIDO DE ARRIBA. La señal multiplex de una emisora
 * ocupa hasta los 57 kHz de la subportadora de datos, con sus bandas
 * laterales, o sea unos 60 kHz. Por encima de eso una emisora NO PONE
 * NADA. Y el ruido de un canal vacio, en cambio, llena todo el margen
 * hasta los 96 kHz de Nyquist. Asi que la energia entre 70 y 96 kHz es un
 * interruptor limpio: casi nada con portadora, mucho sin ella, y lo mismo
 * con emisora fuerte que con floja. Es el silenciador clasico de las
 * radios comerciales.
 *
 * DONDE SE PINCHA: en el mismo sitio que el RDS, o sea con el multiplex
 * ENTERO, antes de la deenfasis. Dos lineas mas abajo la deenfasis ya es
 * un paso bajo y se come lo que hay que medir.
 *
 * LO QUE CUESTA: un biquad y un valor absoluto por muestra, sin buffer
 * ninguno -se acumula al vuelo, que ademas ahorra 2 kB de pila y el ir y
 * venir a memoria-. Contado en el desensamblado de verdad, no estimado:
 * GCC saca **14 instrucciones por muestra** para este bucle (dos vfma, dos
 * vfms, un vmul, un vabs, un vadd, tres vmov de arrastre, la carga, la
 * comparacion y el salto). Son 7.168 por bloque de los 533.333 ciclos que
 * hay: el **1,34 %**.
 *
 * El paso alto es un Butterworth de segundo orden con el codo en 70 kHz a
 * 192 kHz de muestreo. K = tan(pi*70/192) = 2,1930; de ahi salen los cinco
 * numeros. Comprobado: la ganancia en continua es exactamente cero
 * (b0+b1+b2 = 0) y en Nyquist 0,9999.
 */
#define WFM_SQL_B0   0.1122250f
#define WFM_SQL_B1  (-0.2244500f)
#define WFM_SQL_B2   0.1122250f
#define WFM_SQL_A1   0.8549250f
#define WFM_SQL_A2   0.3038650f

/*
 * CUANTO RUIDO DE ARRIBA HAY EN UN CANAL VACIO, en decibelios sobre la
 * misma escala que usa el silenciador de AM (20*log10(media + 1)). De aqui
 * sale la raya: el ajuste del usuario la BAJA desde este numero, asi que
 * con el mando en su suelo -que es el "apagado" de siempre- la raya queda
 * por encima del canal vacio y el silenciador no cierra nunca.
 *
 * El numero sale medido en sim/wfm_squelch.c, no supuesto. Lo que mide ese
 * banco, con el mando en el suelo para que no corte:
 *
 *     emisora, portadora de 500 a 30.000 cuentas    47,3 dB   <- IDENTICO
 *     la misma con un 5 % de ruido de recepcion     51,5 dB
 *     la misma con un 10 %                          56,1 dB
 *     canal vacio, sigma de 200 a 3.000             75,1 dB   <- IDENTICO
 *
 * Las dos columnas que importan son las dos que NO se mueven: ni la
 * emisora depende de lo fuerte que llegue, ni el canal vacio de lo ruidoso
 * que sea. Entre una y otra hay 19 dB de margen limpio donde poner la raya,
 * y por eso el mando no hay que reajustarlo al cambiar de emisora.
 *
 * (El composite de la emisora lleva piloto, estereo y RDS, o sea energia
 * hasta los 60 kHz: aun asi se queda 28 dB por debajo del canal vacio,
 * que es la prueba de que el codo en 70 kHz esta donde tiene que estar.)
 */
#define WFM_SQL_REF_DB   75.0f
/* La media que corre, para que un pico de ruido de un bloque no abra ni
 * cierre. Un bloque son 2,67 ms; con 0,75 la constante son unos 9 ms, que
 * es mas rapido que el oido y mas lento que un chasquido. */
#define WFM_SQL_ALFA     0.75f
/* La zona muerta, repartida a cada lado, para que una emisora justo en la
 * raya no castanetee. La misma idea que SQUELCH_HYSTERESIS_DB. */
#define WFM_SQL_HIST_DB  4.0f

static float   s_wfm_sql_x1, s_wfm_sql_x2, s_wfm_sql_y1, s_wfm_sql_y2;
static float   s_wfm_sql_db = 0.0f;
static uint8_t s_wfm_sql_abierto = 1U;   /* arranca abierto, como el de AM */
/*
 * Y SU PROPIO UMBRAL, QUE NO ES EL DE AM - 26/10/2026, decimocuarta vuelta.
 *
 * Al meter esto por la tarde se colgo del mismo s_squelch_threshold_db que
 * usan AM y NFM, y fue un fallo gordo: los dos miden cosas distintas en
 * escalas que no se solapan. El de AM mide el NIVEL de la señal y pide de
 * 35 a 60 dB para hacer algo util; este mide el RUIDO de arriba, que sube
 * cuando la señal baja, y con 36 o mas CIERRA HASTA UNA LOCAL.
 *
 * Medido, con la raya puesta por el mando compartido:
 *
 *     mando   raya   emisora local (46,9 dB)   canal vacio (75,4 dB)
 *      -10     85    abierta                   abierto     <- no silencia
 *        0     75    abierta                   abierto     <- no silencia
 *     4..30  71..45  abierta                   callado     <- correcto
 *    36..60  39..15  CALLADA                   callado     <- MUDA
 *
 * Y como el ajuste va a CONFIG.CSV, poner el silenciador en onda media,
 * apagar y encender en FM dejaba la radio muerta sin explicacion, con el
 * medidor de S lleno y el RDS decodificando.
 *
 * Dos numeros, entonces. El rango util de este es de 0 a 30 dB, que es
 * justo lo que separa la peor emisora del canal vacio; fuera de ahi no
 * tiene sentido, asi que se recorta en demod_am_set_wfm_sql_db() en vez de
 * dejarselo al mando.
 */
#define WFM_SQL_UMBRAL_MIN  0.0f    /* apagado: la raya queda sobre el vacio */
#define WFM_SQL_UMBRAL_MAX  30.0f   /* lo mas que tiene sentido apretar */
static float   s_wfm_sql_umbral = WFM_SQL_UMBRAL_MIN;

void demod_am_set_wfm_sql_db(float db)
{
    if (db < WFM_SQL_UMBRAL_MIN) { db = WFM_SQL_UMBRAL_MIN; }
    if (db > WFM_SQL_UMBRAL_MAX) { db = WFM_SQL_UMBRAL_MAX; }
    s_wfm_sql_umbral = db;
}

float demod_am_get_wfm_sql_db(void) { return s_wfm_sql_umbral; }
/* Los dos topes, para que el mando no tenga que saberselos. */
float demod_am_wfm_sql_min(void) { return WFM_SQL_UMBRAL_MIN; }
float demod_am_wfm_sql_max(void) { return WFM_SQL_UMBRAL_MAX; }

/* Los dos, para el banco y para el renglon de diagnostico: sin esto no hay
 * forma de ver por que se abre o se cierra. Mismo motivo que
 * demod_wfm_get_fuga(). */
float   demod_wfm_get_sql_db(void)   { return s_wfm_sql_db; }
uint8_t demod_wfm_get_sql_abierto(void) { return s_wfm_sql_abierto; }

/*
 * LA GANANCIA DEL DISCRIMINADOR DE WFM: escala la salida en radianes
 * por muestra que da atan2f() antes de que entre en la cadena
 * compartida de bloqueador de continua, automatico de ganancia y
 * salida. Se eligio para que una desviacion entera de +/-75 kHz -un
 * salto de fase de unos 2,454 radianes a la velocidad vieja de 192 kHz,
 * ver demod_am.h- caiga cerca del AGC_TARGET de mas abajo. Tampoco es
 * que el valor exacto importe mucho, porque el automatico normaliza al
 * pico mas adelante de todas formas -paso 4-; esto solo deja su
 * excursion de ganancia en algo razonable en vez de arrancar desde una
 * señal casi muda o recortada a lo bruto.
 *
 * *** 04/08/2026: a la velocidad nueva de 48 kHz, esa misma desviacion
 * de +/-75 kHz sale como un salto de fase de unos 9,82 radianes, por
 * encima de +/-pi, lo que significa que el atan2f() del discriminador
 * da la vuelta y confunde en vez de seguirlo bien. Es el MISMO problema
 * de fondo que la nota de ancho de banda de radiofrecuencia de la
 * seccion del WFM en demod_am.h -que un canal entero de FM comercial ya
 * no cabe a esta velocidad de muestreo- asomando por segunda via: en el
 * propio demodulador y no solo en la ventana de captura de la entrada.
 * No es algo que esta constante de ganancia pueda arreglar. Se deja
 * como esta -sigue siendo el orden de magnitud correcto para el audio
 * de WFM que llegue, degradado y todo- porque de momento se acepta que
 * el WFM este peor pero se pueda elegir, decision del usuario; el plan
 * aplazado de doble velocidad que si arregla esto esta en la nota del
 * WFM de demod_am.h. */
#define WFM_DISC_GAIN 7300.0f

/*
 * NFM CHANNEL FILTER, 4th-order Butterworth (2 cascaded biquad DF1
 * stages, same shape/convention as CHF_COEFFS/WFM_ALPF_COEFFS), -3dB
 * at 6.25kHz @ fs=96kHz (was 48kHz, and 192kHz before that - see
 * sdr_rx.h's SDR_RX_BLOCK_SAMPLES comment) - applied to I and Q
 * post-down-mix, same spot CHF_COEFFS occupies for AM/SSB, just wider.
 * Designed offline via scipy.signal.butter (same method as the other
 * filters here, reproduced against the 48kHz values bit-for-bit - in
 * turn already verified against the original 192kHz ones - before
 * trusting it for these) and verified numerically:
 *
 *   500Hz-2.5kHz: essentially flat (0 to -0.0dB)
 *   5kHz:         -0.65dB
 *   6.25kHz:      -3.02dB (the design corner)
 *   8kHz:         -9.41dB
 *   10kHz:        -17.20dB
 *   12.5kHz:      -25.62dB (adjacent 12.5kHz-spaced channel, well
 *                 attenuated)
 *
 * Sized via Carson's rule for a 12.5kHz-spaced narrowband FM channel
 * (+/-2.5kHz max deviation, ~3kHz voice -> ~11kHz occupied bandwidth,
 * so a complex LPF corner around half that, 6.25kHz, passes the whole
 * modulated channel through to the discriminator) - see demod_am.h's
 * NFM note for why this can't just reuse CHF_COEFFS' ~4kHz corner.
 * SEPARATE CMSIS instance/state from both s_chf_i/q_inst (AM/SSB) and
 * anything WFM uses - NFM needs its own filter running, potentially
 * mid-session right after AM/SSB were using CHF_COEFFS' instances.
 */
#define NFM_CHF_STAGES 2U
static const float32_t NFM_CHF_96K_COEFFS[NFM_CHF_STAGES * 5U] = {
    0.0010801f, 0.0021602f, 0.0010801f,  1.3418845f, -0.4625531f,
    1.0000000f, 2.0000000f, 1.0000000f,  1.5925797f, -0.7357921f
};
static const float32_t NFM_CHF_48K_COEFFS[NFM_CHF_STAGES * 5U] = {
    0.0116848837f, 0.0233697674f, 0.0116848837f,  0.8165677084f, -0.1945244350f,
    1.0000000000f, 2.0000000000f, 1.0000000000f,  1.0686916613f, -0.5633465418f
};

/*
 * EL FILTRO DE CANAL DE AIS: el mismo sitio que el de NFM, mas ancho.
 * 27/09/2026.
 *
 * AIS es GMSK a 9.600 bits por segundo con +-2.400 Hz de desviacion. Por la
 * regla de Carson ocupa 2*(2400+4800) = 14,4 kHz, o sea que el filtro
 * complejo tiene que pasar +-7,2 kHz limpios. El de NFM corta a 6,25 y
 * redondearia los flancos de la GMSK hasta cerrar el ojo: no filtraria el
 * audio, destrozaria la informacion antes del discriminador. Es el mismo
 * razonamiento por el que NFM no puede usar el de AM (ver su comentario
 * arriba), un escalon mas arriba.
 *
 * Butterworth de cuarto orden a 9 kHz. Medido:
 *
 *      4,8 kHz   -0,02 dB    (donde vive el grueso de la senal)
 *      7,2 kHz   -0,62 dB    (el borde de Carson: practicamente plano)
 *      9,0 kHz   -3,01 dB
 *     25,0 kHz  -43,72 dB    (el canal de al lado, a 25 kHz)
 *
 * COMPARTE INSTANCIA Y ESTADO CON EL DE NFM y no es dejadez: AIS va por
 * debajo en NFM (como el APRS) y los dos no pueden estar a la vez, asi que
 * dos juegos de biquads serian 80 bytes de estado para que uno de los dos
 * este siempre parado. Lo que decide cual se carga es demod_am_chf_ancho().
 */
static const float32_t AIS_CHF_96K_COEFFS[NFM_CHF_STAGES * 5U] = {
    0.0038695f, 0.0077390f, 0.0038695f,  1.0988973f, -0.3216325f,
    1.0000000f, 2.0000000f, 1.0000000f,  1.3713747f, -0.6493383f
};
static const float32_t AIS_CHF_48K_COEFFS[NFM_CHF_STAGES * 5U] = {
    0.0379730f, 0.0759461f, 0.0379730f,  0.4129187f, -0.0790086f,
    1.0000000f, 2.0000000f, 1.0000000f,  0.5654501f, -0.4775923f
};

/* 1 mientras el modo AIS esta puesto: manda sobre que coeficientes se
 * cargan en el filtro de canal de NFM. */
static uint8_t s_ais_chf;

/*
 * LA GANANCIA DEL DISCRIMINADOR DE NFM: el mismo razonamiento que
 * WFM_DISC_GAIN, escalado a la desviacion mucho menor del NFM. El peor
 * caso, +/-5 kHz -que cubre los dos convenios de desviacion estrecha en
 * uso, el de 2,5 y el de 5-, da un salto de fase de unos 0,3273
 * radianes a 96 kHz; eran unos 0,6545 a 48 kHz y unos 0,1636 a los 192
 * originales de antes, ver el comentario de SDR_RX_BLOCK_SAMPLES en
 * sdr_rx.h. En cualquiera de los tres se queda comodamente por debajo
 * de +/-pi, asi que, al contrario que el caso del WFM de aqui arriba,
 * el discriminador de NFM sigue siendo valido a la velocidad que sea:
 * no da la vuelta. La amplitud en crudo antes del automatico de
 * ganancia es ahora proporcionalmente menor -mas o menos la mitad,
 * siguiendo al salto de fase, que tambien se ha partido por dos
 * respecto al valor de 48 kHz-, pero eso es justo lo que el automatico
 * de mas adelante se come solo: la ganancia de abajo se deja como
 * estaba en vez de reajustarla, con el mismo razonamiento de "el valor
 * exacto no importa mucho" que en WFM_DISC_GAIN.
 */
#define NFM_DISC_GAIN 110000.0f

/*
 * Las constantes del SILENCIADOR (AM y NFM). El razonamiento de diseño
 * entero -medida por nivel de radiofrecuencia, no por banda de ruido-
 * esta en el bloque del silenciador de demod_am.h, al lado de
 * agc_profile_t.
 *
 * SQUELCH_HYSTERESIS_DB: el ancho total de la zona muerta, repartido por
 * igual a los dos lados del umbral -+/-0,5 de esto- entre el punto de
 * disparo de ABRIR y el de CERRAR, para que una señal que se quede justo
 * en el umbral no castañetee. Tres dB son un margen modesto y muy usado:
 * bastante ancho para matar el castañeteo y bastante estrecho para que
 * el silenciador siga notandose donde lo pones, y no "unos dB mas tarde
 * de lo que esperabas".
 *
 * SQUELCH_LEVEL_ALPHA: el suavizado exponencial de la lectura de nivel
 * de radiofrecuencia de cada bloque, aplicado UNA VEZ POR BLOQUE y no
 * por muestra; o sea, una media exponencial a ritmo de bloque, al
 * contrario que la soltada de pico del automatico de ganancia, que va
 * por muestra. Con SDR_RX_BLOCK_SAMPLES = 128 muestras por bloque a 48
 * kHz -eran 512 a 192 kHz antes del 04/08/2026, ver el comentario de
 * sdr_rx.h; los mismos 2,667 ms por bloque de las dos maneras, a
 * proposito, asi que el valor de esta constante NO cambia-, un alfa de
 * 0,85 da una constante de tiempo de unos
 * -2,667 ms / ln(0,85) = unos 16 ms. Reacciona a una emisora que
 * aparece o se desvanece en un par de decenas de milesimas -lo bastante
 * rapido para no quedarse visiblemente detras de cuando el audio se
 * abre- y a la vez amortigua el baile de bloque a bloque lo suficiente
 * para que la histeresis de arriba sirva para lo que tiene que servir.
 */
#define SQUELCH_HYSTERESIS_DB 3.0f
#define SQUELCH_LEVEL_ALPHA   0.85f

/*
 * ======================================================================
 * *** EL SILENCIADOR CONTABA EN CUENTAS DEL CONVERTIDOR, Y EN 70 CM NO
 * HAY CUENTAS *** - 07/12/2026
 * ======================================================================
 *
 * EL SINTOMA, Y ES LA PEOR FORMA DE FALLAR QUE HAY: la portadora SE VE en
 * la cascada y la radio esta MUDA. Un umbral que abre bien en 2 metros no
 * abre NUNCA en 70 cm.
 *
 * LA CAUSA. El dial pasa de 180 MHz recibiendo por el TERCER ARMONICO del
 * oscilador (ver armonico.h). Por ese camino el nivel que llega al filtro
 * de canal cae 9,6 dB solo por el armonico -eso es la cuadrada, no hay
 * firmware que lo arregle- y encima de eso lo que ataje el filtro de
 * entrada, que a 439 MHz es mucho porque rf_lpf.c no tiene nada pensado
 * para ahi arriba. Treinta decibelios largos, con el mismo mando puesto.
 *
 * Y la metrica del silenciador es 20*log10(media|I+jQ| + 1): CUENTAS DEL
 * CONVERTIDOR. Medido en sim/sql_relativo.c, una portadora de amplitud
 * 1.000 lee 60,00 dB y una de 100 lee 40,09 dB, o sea que el numero es la
 * amplitud y nada mas. Un umbral de 40 dB -lo normal en onda media, ver
 * sim/wfm_squelch.c- pide una media de 100 cuentas, las haya o no las
 * haya en el canal. Bajada la entrada 30 dB, esas 100 cuentas no estan
 * aunque la emisora sobresalga del ruido lo mismo que sobresalia abajo.
 *
 * Y NO ES SOLO COSA DEL ARMONICO. El mismo numero absoluto deja de
 * significar nada con el atenuador puesto, con otra antena, o en
 * cualquier banda con otro suelo de ruido. Lo que el usuario quiere decir
 * con el mando no es "cien cuentas": es "cuanto tiene que sobresalir una
 * emisora del ruido que hay AQUI para que la oiga".
 *
 * ----------------------------------------------------------------------
 * LO QUE SE HACE: EL CANAL SE SUBE HASTA UNA REFERENCIA, Y EL UMBRAL NO
 * SE TOCA.
 * ----------------------------------------------------------------------
 *
 * El firmware mide el suelo de ruido del canal -s_sql_suelo, en la misma
 * media de |I+jQ| en cuentas-. Si ese suelo esta POR DEBAJO de
 * SQL_SUELO_REF_MAG, la media del bloque se multiplica por
 * SQL_SUELO_REF_MAG/suelo ANTES del logaritmo: el canal entero -ruido y
 * señal juntos- se sube hasta la referencia y se mide alli. El ajuste del
 * usuario sigue siendo el mismo numero, en los mismos dB, con el mismo
 * rango y el mismo nombre; lo que cambia es DESDE DONDE se cuenta.
 *
 * POR QUE EL ESCALADO VA ANTES DEL LOGARITMO Y NO SE SUMAN dB DESPUES. Por
 * el "+ 1,0f" de la metrica, que ahi abajo pesa: con el suelo en una media
 * de 1,4 cuentas, 20*log10(1,4 + 1) son 7,6 dB y no 2,9, asi que una
 * correccion sumada en dB se quedaria corta justo donde hace falta.
 * Multiplicando antes, el uno vuelve a ser el uno que era: despreciable
 * frente a lo que se mide. Cuesta una division y un logaritmo mas por
 * bloque, y SOLO cuando hay correccion que hacer.
 *
 * ----------------------------------------------------------------------
 * LAS DOS GARANTIAS, QUE SON LO QUE HACE QUE ESTO SE PUEDA ENTREGAR.
 * ----------------------------------------------------------------------
 *
 * (1) EN ONDA CORTA Y EN 2 METROS NO CAMBIA NI UN BIT. Con el suelo
 *     medido por encima de SQL_SUELO_REF_MAG no hay correccion: la
 *     comparacion es la de siempre, sobre el mismo s_squelch_level_db de
 *     siempre, sin un solo logaritmo de mas. Y por si el suelo se midiera
 *     mal, la correccion esta recortada por abajo a cero: NUNCA puede
 *     dejar el nivel por debajo del que habria hoy, asi que esto no puede
 *     callar nada que hoy suene. Medido bloque a bloque en
 *     sim/sql_relativo.c.
 *
 * (2) EL SILENCIADOR NO PUEDE ABRIRSE CON EL RUIDO QUE ACABA DE MEDIR.
 *     La correccion lleva un tope que deja el suelo corregido
 *     SQL_SUELO_MARGEN_DB por debajo del umbral, pase lo que pase con la
 *     referencia. Sin ese tope, un usuario con el mando puesto por debajo
 *     de la referencia -perfectamente razonable en una banda callada- se
 *     habria encontrado con que el silenciador deja de cerrar. Seis dB
 *     son cuatro veces la media histeresis, asi que no roza el borde.
 *
 * Y LAS DOS JUNTAS DICEN ALGO MAS FUERTE QUE CADA UNA, que es lo que hace
 * que la referencia de abajo no de miedo: con el tope puesto, la
 * referencia que manda de verdad es la MENOR de las dos -la constante o
 * el umbral del usuario menos seis dB-. O sea que por mucho que la
 * constante se quede alta, cualquier banda cuyo suelo este a menos de
 * seis dB del ajuste que el usuario tiene puesto se queda EXACTAMENTE
 * como estaba. Comprobado poniendo la constante veinte dB de mas: la
 * escena de onda corta sigue dando cero bloques de diferencia.
 *
 * ----------------------------------------------------------------------
 * SQL_SUELO_REF_MAG: EL UNICO NUMERO QUE HAY QUE MEDIR EN LA RADIO.
 * ----------------------------------------------------------------------
 *
 * Es el suelo de ruido contra el que el umbral absoluto estaba calibrado,
 * en media de |I+jQ|: 31,6 cuentas, que en la escala del medidor son 30,1
 * dB. De donde sale: en onda media un silenciador normal esta en 40 dB, y
 * un silenciador se pone POR ENCIMA del suelo, asi que el suelo de banda
 * queda por debajo de eso; 30 dB deja unos decibelios de margen para que
 * la variacion normal de banda a banda NO toque nada, que es la garantia
 * (1).
 *
 * SI HAY QUE RETOCARLO, asi se mide: en una frecuencia vacia de 2 metros,
 * demod_am_get_sql_suelo_db() dice lo que la radio esta midiendo de
 * verdad. Este numero va unos decibelios POR DEBAJO de esa lectura.
 * Subirlo de mas hace que el silenciador abra antes de lo que abria en 2
 * metros -abrir, no callar-; bajarlo de mas solo deja sin recuperar parte
 * de los 30 dB de arriba. O sea que equivocarse por abajo es barato y por
 * arriba no, y por eso el valor elegido tira a bajo.
 *
 * ----------------------------------------------------------------------
 * EL SUELO SE MIDE POR LA FORMA DEL BLOQUE, NO POR SU NIVEL.
 * ----------------------------------------------------------------------
 *
 * Un seguidor de "baja deprisa y sube despacio" -el del suelo por memoria
 * del barrido en main.c, el del portero de hfdl_modo.c- no vale aqui por
 * si solo. Un repetidor abierto mete portadora TODO EL RATO, y POR NIVEL
 * una portadora quieta y un suelo de ruido son la misma cosa: cualquier
 * seguidor que mire solo el nivel acaba aprendiendose la portadora, y
 * entonces la puerta SE CIERRA SOLA encima de la señal. Que es
 * exactamente el fallo que este cambio venia a quitar.
 *
 * Lo que los separa de verdad es la FORMA. El canal vacio es ruido
 * gaussiano complejo, asi que |I+jQ| es Rayleigh, y para Rayleigh la
 * razon (media|z|)^2 / media(|z|^2) vale pi/4 = 0,785 SIEMPRE, sea cual
 * sea el nivel. Una portadora -y en AM y en FM estrecha la señal ES una
 * portadora, de modulo casi constante- da 1,0. Es una razon, asi que no
 * depende de la amplitud: funciona igual en 7 MHz que en 439 por el
 * armonico, que es justo lo que el nivel no hacia.
 *
 * MEDIDO, con el filtro de canal de FM estrecha dentro y entrando por
 * donde entra el codec (sim/sql_relativo.c, apartado 2):
 *
 *     canal vacio, sigma 3,16 / 100 / 150   0,792  0,794  0,794
 *     portadora de FM estrecha                     1,000
 *     portadora 9,5 dB sobre el ruido              0,986
 *     emisora de AM modulada al 100 %              0,666
 *
 * Los tres primeros son el MISMO numero con 33 dB de diferencia de nivel
 * entre ellos, que es la propiedad entera.
 *
 * LA VENTANA ES DE DOS LADOS, y eso no es adorno: la emisora de AM de ahi
 * arriba tiene razon 1/1,5 = 0,67, o sea POR DEBAJO de la del ruido, y una
 * ventana de un solo lado se la habria tragado como si fuera ruido. Lo
 * mismo los parasitos de onda corta, que son picudos y tambien bajan la
 * razon. Fuera de la ventana el suelo NO SE MUEVE: congelar es siempre la
 * opcion segura, porque un suelo congelado deja el silenciador como estaba
 * y uno mal aprendido lo cierra.
 *
 * Y LO ANCHA QUE ES SALE DE LO QUE BAILA LA RAZON, no de redondear pi/4:
 * en 10 s de canal vacio, ya suavizada, va de 0,760 a 0,814 -y los mismos
 * numeros en las tres bandas-. La ventana de 0,72 a 0,85 deja a cada lado
 * casi el doble de ese baile.
 *
 * LA ESQUINA QUE DEJA, y se dice entera porque es real: la razon de una
 * emisora de AM pasa por la del ruido cuando la profundidad de modulacion
 * ronda el 76 %, asi que una de AM modulada entre el 60 y el 88 % cae
 * DENTRO de la ventana y se puede aprender como suelo. No hay forma de
 * evitarlo con esta razon -es continua, y en algun indice de modulacion
 * tiene que cruzar la del ruido-, pero esta acotado por lo que vale: por
 * la garantia (1) lo peor que puede hacer un suelo mal medido es quitar la
 * mejora y dejar el silenciador como estaba hoy, nunca callar algo que hoy
 * suena. Y donde vive la AM -onda media, onda corta y la banda aerea,
 * todas por el fundamental- el suelo esta por encima de la referencia y no
 * hay correccion ninguna que quitar.
 *
 * LO QUE ESTO NO ARREGLA, dicho para que nadie lo busque: si la radio
 * arranca -o el usuario sube el mando- con el repetidor YA transmitiendo
 * y sin haber visto nunca el canal vacio, el suelo sigue en la referencia
 * y el silenciador se porta como se portaba hoy, o sea mudo ahi arriba. Al
 * primer hueco entre transmisiones -unas decimas de segundo- queda medido
 * y ya no vuelve a pasar. Medir FUERA del canal habria quitado tambien
 * eso, pero eso es otra bajada en frecuencia y otro filtro, y no cabe en
 * lo que queda de flash.
 *
 * LAS CONSTANTES, UNA A UNA:
 *
 * SQL_SUELO_BAJA / SQL_SUELO_SUBE: cuanto se mueve el suelo por bloque,
 * hacia abajo y hacia arriba. Con 2,667 ms por bloque -los mismos que
 * SQUELCH_LEVEL_ALPHA y por el mismo motivo- salen unos 267 ms bajando y
 * unos 3,0 s subiendo. Baja deprisa para que meter el atenuador o cambiar
 * de banda se note en seguida; sube despacio para que un bloque mal
 * clasificado -o una emisora debil que la ventana no llegue a rechazar-
 * no se lleve el suelo consigo. La asimetria es la misma idea que el suelo
 * por memoria del barrido, solo que aqui la ventana de forma hace casi
 * todo el trabajo y la asimetria es el cinturon.
 *
 * Esos 3,0 s subiendo son tambien lo que tarda en recuperarse el caso
 * contrario, que es el otro lado del cuchillo y hay que mirarlo: bajar de
 * 70 cm a onda corta con el suelo de arriba todavia puesto deja la puerta
 * abierta con el ruido de banda hasta que el suelo se pone al dia.
 * Medido: 1,3 s (apartado 7 del banco). Por eso el suelo sigue subiendo
 * tambien con la puerta ABIERTA; congelarlo mientras se oye algo habria
 * sido mas comodo para el repetidor, pero deja ese caso colgado para
 * siempre, y quien lo paga es la banda que SI funcionaba.
 *
 * SQL_FORMA_ALFA: el suavizado de la razon. Un bloque suelto no basta:
 * con el filtro de canal de por medio las muestras van correlacionadas, y
 * sin suavizar la razon de un bloque se sale de la ventana sola. Con 0,90
 * -unos 25 ms- el baile medido es el de arriba, 0,760 a 0,814.
 *
 * LO QUE CUESTA TODO ESTO, contado con el compilador de la radio sobre
 * este fichero: 504 bytes de codigo, 16 de RAM -dos sumas de bloque, el
 * suelo, la forma y la constante en dB-, 256 sumas por bloque en el bucle
 * que ya recorre las muestras, y por bloque una division, un logaritmo y
 * una multiplicacion mas, estas tres SOLO donde hay correccion que hacer.
 * En onda corta y en 2 metros no se paga ninguna de las tres.
 */
#define SQL_SUELO_REF_MAG   31.6f
#define SQL_SUELO_MARGEN_DB  6.0f
#define SQL_SUELO_BAJA      0.010f
#define SQL_SUELO_SUBE      0.0009f
#define SQL_FORMA_ALFA      0.90f
#define SQL_FORMA_MIN       0.72f
#define SQL_FORMA_MAX       0.85f

/*
 * LA BANDA LATERAL (USB/LSB), con arquitectura DIEZMADA por el metodo de
 * desfase. Del 30/07/2026, sustituyendo al transformador de Hilbert a
 * velocidad entera de ese mismo dia, despues de que las cuentas de
 * ciclos de la interrupcion de verdad enseñaran que mataba de hambre al
 * bucle principal; la historia entera esta en la nota de banda lateral
 * de demod_am.h.
 *
 * UN FALLO EN EL ORDEN DE LOS COEFICIENTES, ENCONTRADO AL REHACER ESTO:
 * las funciones de FIR en crudo de CMSIS -arm_fir_f32,
 * arm_fir_decimate_f32 y arm_fir_interpolate_f32, al contrario que las
 * de biquad DF1, que usan otra forma de ecuacion en diferencias {b,a}-
 * piden todas los coeficientes en orden INVERTIDO EN EL TIEMPO:
 * {b[numTaps-1], ..., b[1], b[0]}, y no en orden cronologico natural. El
 * array HILBERT_COEFFS original, el de velocidad entera, estaba en orden
 * natural. Para un filtro ANTISIMETRICO como un transformador de
 * Hilbert, darle la vuelta al array es matematicamente lo mismo que
 * cambiarle el signo -invertido[i] = h[N-1-i] = -h[i]-, asi que ese
 * fallo estuvo calculando en silencio el Hilbert NEGADO todo el rato: un
 * error de orden, llano y arreglable, y no la situacion de "a lo mejor
 * hay que intercambiar en el banco, el sentido de I/Q de este hardware
 * es raro" que el interruptor SSB_SWAP_SIDEBANDS de mas abajo supuso al
 * principio. Los tres arrays de abajo se generan ya invertidos. Los
 * pasos bajos de diezmado e interpolado son simetricos -de fase
 * lineal-, asi que darles la vuelta no cambia nada de las dos maneras:
 * el unico orden que importaba de verdad era el del Hilbert.
 *
 * LA CADENA: despues de los pasos 0a a 0c compartidos -bajada en
 * frecuencia y filtro de canal, todavia a los 96 kHz enteros; eran 48, y
 * 192 antes de eso, ver el comentario de SDR_RX_BLOCK_SAMPLES en
 * sdr_rx.h-, la banda lateral se separa:
 *   1. DIEZMAR I y Q por 8 (de 96 kHz a 12 kHz, de 256 muestras por
 *      bloque a 32). Antes era diezmar por 4 -de 48 a 12, de 128 a 32- y
 *      antes por 16 -de 192 a 12, de 512 a 32-: SIEMPRE los mismos 12
 *      kHz de velocidad diezmada y SIEMPRE el mismo bloque diezmado de
 *      32 muestras, porque la gracia de cada mudanza era cambiar la
 *      velocidad ENTERA dejando a proposito este dominio diezmado como
 *      estaba; ver la cabecera de nr_ss.c, que depende de ello. Se hace
 *      con arm_fir_decimate_f32 y DECIM_COEFFS, un paso bajo de
 *      antialias de 96 tomas: -3 dB por los 5 o 6 kHz, -54,7 dB en 8
 *      kHz y -69 dB en 10 kHz, comprobado con numeros. Junto con la
 *      caida que ya tiene el filtro de canal, esto cubre de sobra todo
 *      lo que si no se doblaria dentro de la banda de Nyquist diezmada
 *      de 0 a 6 kHz. Son mas tomas que las 41 de cuando se diezmaba por
 *      4, porque un antialias de diezmado por 8 necesita mas o menos el
 *      doble de tomas para la misma pendiente de transicion en hercios
 *      absolutos, ahora que es una rebanada mas estrecha de una
 *      velocidad de muestreo que se ha doblado. Y aun con esas tomas de
 *      mas sigue saliendo BARATO: arm_fir_decimate_f32 solo evalua la
 *      suma del FIR a la velocidad de salida DIEZMADA -32 muestras-,
 *      asi que cuesta numTaps*32 = 3.072 multiplicaciones con
 *      acumulacion por canal, y no numTaps*256. Esa es justamente la
 *      gracia de hacerlo asi.
 *   2. DESPLAZAR con Hilbert la Q diezmada y retrasar la I diezmada
 *      para que casen -la misma tecnica de siempre, todavia a 12 kHz y
 *      SIN cambios por ninguna mudanza de velocidad, ver el paso 1-.
 *      HILBERT_COEFFS sigue teniendo 63 tomas, sigue a 12 kHz y cubre
 *      de 300 Hz a 6 kHz igual que siempre: |H| = 0,913 en 300 Hz y
 *      practicamente plano en 1,000 a partir de 500, comprobado con
 *      numeros. Despues se combinan como explica demod_am.h.
 *   3. INTERPOLAR el audio de 12 kHz que sale de vuelta a 96 kHz -de 32
 *      muestras a 256- con arm_fir_interpolate_f32 e INTERP_COEFFS,
 *      directamente dentro de s_env[]. A partir de ahi todo
 *      -bloqueador de continua, paso bajo de audio, automatico de
 *      ganancia y salida- es IDENTICO al de AM, sin cambios.
 *      INTERP_COEFFS es el MISMO diseño de paso bajo de 5 o 6 kHz que
 *      DECIM_COEFFS pero escalado a ganancia 8 en continua en vez de 1
 *      -era 4 a 48 kHz y 16 a los 192 originales: la ganancia que tiene
 *      que poner un filtro de reconstruccion es siempre exactamente el
 *      factor L de diezmado o interpolado-. Meter L-1 ceros entre
 *      muestras divide la energia por L, asi que el filtro de
 *      reconstruccion tiene que devolver esa L o el audio sale a la
 *      enesima parte del volumen. Eso se confirmo con una simulacion de
 *      ida y vuelta antes de escribir una linea de firmware -ver las
 *      notas de diseño citadas arriba-; si no, habria sido otro informe
 *      mas de "por que se oye tan bajo". El numero de tomas, 96, tiene
 *      que ser multiplo del factor de interpolacion, 8:
 *      arm_fir_interpolate_init_f32() lo exige y demod_am_init()
 *      comprueba lo que devuelve.
 */
#define DECIM_FACTOR_96K 8U /* era 4U a 48 kHz, y 16U antes, a 192; ver el
                          * bloque de comentario de arriba. AM, banda lateral
                          * y NFM pasaron de 48 a 96 kHz para cubrir mas
                          * radiofrecuencia, manteniendo el MISMO dominio
                          * diezmado de 12 kHz en el que ya corren el Hilbert,
                          * la reduccion de ruido y el interpolado: diezmar
                          * por 8 -de 96 a 12- sustituye a diezmar por 4 -de
                          * 48 a 12-, y la velocidad de salida es la misma de
                          * las dos maneras. */
/*
 * *** 01/09/2026: se añadieron DECIM_FACTOR_48K, DECIM_COEFFS_48K e
 * INTERP_COEFFS_48K al lado de lo de arriba, pedido por el usuario; la
 * historia de "la opcion de 48 kHz" esta en el comentario de
 * demod_am_set_active_rate() en demod_am.h. NO son una deduccion nueva:
 * son los valores reales de la epoca de 48 kHz de este mismo proyecto,
 * recuperados literalmente de un ZIP viejo que el usuario todavia
 * guardaba, de antes de que la migracion de 48 a 96 los sobrescribiera.
 * DECIM_FACTOR_48K = 4 -de 48 a 12 kHz- cae exactamente en el mismo
 * dominio diezmado de 12 kHz que el diezmado por 8 del camino de 96, asi
 * que el Hilbert y la reduccion de ruido se quedan intactos de las dos
 * maneras; ver sus propios comentarios.
 *
 * UNA DIFERENCIA IMPORTANTE CON EL PROYECTO DE LA EPOCA DE 48 kHz: alli
 * SDR_RX_BLOCK_SAMPLES encogia a la vez que la velocidad de muestreo
 * -de 512 a 128-, asi que DEC_BLOCK_SAMPLES se quedaba numericamente
 * CONSTANTE en 32 todo el rato. Esta vez SDR_RX_BLOCK_SAMPLES se queda
 * fijo en 256 -a proposito, por lo que ahorra de carga de procesador
 * tener bloques mas largos y menos por segundo; ver el comentario de
 * SDR_RX_BLOCK_SAMPLES en main.c-, y eso hace que DEC_BLOCK_SAMPLES_48K
 * salga 64 (256/4) y NO 32 como en el camino de 96 (256/8): los tamaños
 * de bloque diezmado de las dos velocidades ahora si son distintos de
 * verdad, al contrario que en todas las mudanzas de velocidad anteriores
 * de este proyecto. Por eso DEC_BLOCK_SAMPLES_MAX y varios buffers de
 * aqui abajo tuvieron que crecer. A nr_ss_process() le da igual -recibe
 * una longitud `n` en ejecucion y guarda en su propio anillo de tamaño
 * fijo pase lo que pase-, pero a los arrays de C de TAMAÑO FIJO que este
 * fichero declara para las señales del dominio diezmado no les da igual,
 * porque en C el tamaño de un array se decide al compilar.
 */
#define DECIM_FACTOR_48K 4U
#define DEC_BLOCK_SAMPLES_96K (SDR_RX_BLOCK_SAMPLES / DECIM_FACTOR_96K) /* 32, @ 12kHz - UNCHANGED
                                                                   * numeric value across every
                                                                   * Fs move this project has made
                                                                   * (192k/16, 48k/4, now 96k/8 -
                                                                   * all land on 32 samples @ 12kHz
                                                                   * by design, see the comment
                                                                   * above) - this is also why
                                                                   * nr_ss.h's NR_SS_BLOCK_SAMPLES
                                                                   * needed zero changes, again. */
#define DEC_BLOCK_SAMPLES_48K (SDR_RX_BLOCK_SAMPLES / DECIM_FACTOR_48K) /* 64, @ 12kHz - see the
                                                                   * "IMPORTANT DIFFERENCE" comment
                                                                   * just above for why this does
                                                                   * NOT match DEC_BLOCK_SAMPLES_96K
                                                                   * this time. */
#define DEC_BLOCK_SAMPLES_MAX 64U /* = DEC_BLOCK_SAMPLES_48K, the larger of the two - every fixed-
                                     * size decimated-domain buffer below is sized to this, not to
                                     * whichever rate happens to be active, so switching rates live
                                     * never needs to reallocate anything, only reinterpret how much
                                     * of an already-large-enough buffer is actually in use. */

/*
 * DECIM_COEFFS e INTERP_COEFFS, regenerados el 05/08/2026 para diezmar e
 * interpolar por 8 (96 kHz <-> 12 kHz), sustituyendo al par de por 4
 * (48 <-> 12). El OBJETIVO de banda de paso y banda eliminada es el
 * mismo que antes -pasar hasta unos 5 kHz y proteger del solapamiento a
 * partir de unos 8-, con diseño equirizado de Parks-McClellan/Remez via
 * scipy.signal.remez. NO es el mismo metodo de diseño que el filtro de
 * por 4 anterior: el algoritmo y la ventana exactos de aquel no se
 * sacaron bit a bit antes de este cambio, solo se conocia su
 * especificacion -tomas, codos y atenuacion declarada- y aqui se tomo
 * como OBJETIVO de diseño, no se reprodujo literalmente. Necesita
 * muchas mas tomas que la version de por 4 para el mismo ancho de
 * transicion en hercios -96 contra 41-: la banda de transicion
 * normalizada -de paso a eliminada, respecto a la velocidad de
 * muestreo- es mas o menos la MITAD de ancha ahora que la velocidad se
 * ha doblado para el mismo reparto en hercios absolutos, y la longitud
 * de un FIR crece mas o menos como la inversa de ese ancho normalizado
 * para una misma profundidad de banda eliminada. Comprobado con numeros
 * (scipy freqz): banda de paso practicamente plana hasta 5 kHz -0,01
 * dB-, -54,68 dB en 8 kHz y -69,06 dB en 10 kHz. Algo menos agresivo
 * que los -45 y -88 dB declarados del filtro de por 4, pero sigue
 * quedando de sobra por debajo de lo que necesita el suelo de ruido de
 * esta aplicacion; y lo que cuestan las tomas de mas -96 contra 41,
 * unas 2,3 veces- es despreciable frente al presupuesto de tiempo real
 * de la interrupcion (ver las cuentas de ciclos que saca sdr_tick).
 */
#define DECIM_COEFFS_96K_TAPS 96U
static const float32_t DECIM_COEFFS_96K[DECIM_COEFFS_96K_TAPS] = {
    0.0010989f, 0.0003992f, 0.0002785f, 0.0000067f, -0.0003927f, -0.0008565f,
    -0.0012870f, -0.0015684f, -0.0015915f, -0.0012798f, -0.0006144f, 0.0003447f,
    0.0014523f, 0.0025049f, 0.0032565f, 0.0034804f, 0.0030143f, 0.0018132f,
    -0.0000196f, -0.0022256f, -0.0044165f, -0.0061322f, -0.0069256f, -0.0064572f,
    -0.0045839f, -0.0014265f, 0.0026122f, 0.0068766f, 0.0105477f, 0.0127755f,
    0.0128414f, 0.0103201f, 0.0052114f, -0.0019850f, -0.0102740f, -0.0182575f,
    -0.0243083f, -0.0268031f, -0.0243839f, -0.0162023f, -0.0021094f, 0.0172491f,
    0.0404497f, 0.0654278f, 0.0897184f, 0.1107682f, 0.1262732f, 0.1344935f,
    0.1344935f, 0.1262732f, 0.1107682f, 0.0897184f, 0.0654278f, 0.0404497f,
    0.0172491f, -0.0021094f, -0.0162023f, -0.0243839f, -0.0268031f, -0.0243083f,
    -0.0182575f, -0.0102740f, -0.0019850f, 0.0052114f, 0.0103201f, 0.0128414f,
    0.0127755f, 0.0105477f, 0.0068766f, 0.0026122f, -0.0014265f, -0.0045839f,
    -0.0064572f, -0.0069256f, -0.0061322f, -0.0044165f, -0.0022256f, -0.0000196f,
    0.0018132f, 0.0030143f, 0.0034804f, 0.0032565f, 0.0025049f, 0.0014523f,
    0.0003447f, -0.0006144f, -0.0012798f, -0.0015915f, -0.0015684f, -0.0012870f,
    -0.0008565f, -0.0003927f, 0.0000067f, 0.0002785f, 0.0003992f, 0.0010989f
};

#define HILBERT_COEFFS_TAPS 63U
#define HILBERT_GROUP_DELAY_DEC ((HILBERT_COEFFS_TAPS - 1U) / 2U) /* 31 samples @ 12kHz */
static const float32_t HILBERT_COEFFS[HILBERT_COEFFS_TAPS] = {
    -0.0000000000f, 0.0000000000f, 0.0000823578f, 0.0000000000f, 0.0003687313f, 0.0000000000f,
    0.0009524519f, 0.0000000000f, 0.0019780775f, 0.0000000000f, 0.0036465115f, 0.0000000000f,
    0.0062203355f, 0.0000000000f, 0.0100344372f, 0.0000000000f, 0.0155222771f, 0.0000000000f,
    0.0232796443f, 0.0000000000f, 0.0342170741f, 0.0000000000f, 0.0499393402f, 0.0000000000f,
    0.0738018099f, 0.0000000000f, 0.1145266784f, 0.0000000000f, 0.2042978004f, 0.0000000000f,
    0.6339440957f, 0.0000000000f, -0.6339440957f, 0.0000000000f, -0.2042978004f, 0.0000000000f,
    -0.1145266784f, 0.0000000000f, -0.0738018099f, 0.0000000000f, -0.0499393402f, 0.0000000000f,
    -0.0342170741f, 0.0000000000f, -0.0232796443f, 0.0000000000f, -0.0155222771f, 0.0000000000f,
    -0.0100344372f, 0.0000000000f, -0.0062203355f, 0.0000000000f, -0.0036465115f, 0.0000000000f,
    -0.0019780775f, 0.0000000000f, -0.0009524519f, 0.0000000000f, -0.0003687313f, 0.0000000000f,
    -0.0000823578f, 0.0000000000f, 0.0000000000f
};

#define INTERP_COEFFS_96K_TAPS 96U /* must be a multiple of DECIM_FACTOR_96K (8) - was 40 @
                                 * diezmado por 4 a 48 kHz, y 160 con diezmado por 16 a
                                 * 192. La MISMA forma que DECIM_COEFFS de arriba -las
                                 * dos con 96 tomas ahora, y por primera vez con el mismo
                                 * numero exacto: el par de por 4 tenia 41 en el
                                 * diezmador, que no tiene que ser multiplo de L, y 40 en
                                 * el interpolador, donde
                                 * arm_fir_interpolate_init_f32() si lo exige; parecidas
                                 * pero no literalmente el mismo array-, escalada a
                                 * ganancia 8 en continua -el factor L de interpolacion-
                                 * en vez de 1. Por que el filtro de reconstruccion tiene
                                 * que devolver exactamente esa L despues de meter L-1
                                 * ceros entre muestras esta en el comentario que hay
                                 * encima del valor viejo de DECIM_COEFFS_96K_TAPS. */
static const float32_t INTERP_COEFFS_96K[INTERP_COEFFS_96K_TAPS] = {
    0.0087911f, 0.0031937f, 0.0022281f, 0.0000539f, -0.0031416f, -0.0068521f,
    -0.0102960f, -0.0125474f, -0.0127322f, -0.0102388f, -0.0049153f, 0.0027572f,
    0.0116186f, 0.0200389f, 0.0260523f, 0.0278433f, 0.0241143f, 0.0145053f,
    -0.0001567f, -0.0178046f, -0.0353319f, -0.0490577f, -0.0554052f, -0.0516576f,
    -0.0366711f, -0.0114122f, 0.0208977f, 0.0550129f, 0.0843813f, 0.1022039f,
    0.1027312f, 0.0825604f, 0.0416915f, -0.0158798f, -0.0821919f, -0.1460602f,
    -0.1944667f, -0.2144249f, -0.1950712f, -0.1296186f, -0.0168749f, 0.1379930f,
    0.3235973f, 0.5234220f, 0.7177471f, 0.8861453f, 1.0101856f, 1.0759478f,
    1.0759478f, 1.0101856f, 0.8861453f, 0.7177471f, 0.5234220f, 0.3235973f,
    0.1379930f, -0.0168749f, -0.1296186f, -0.1950712f, -0.2144249f, -0.1944667f,
    -0.1460602f, -0.0821919f, -0.0158798f, 0.0416915f, 0.0825604f, 0.1027312f,
    0.1022039f, 0.0843813f, 0.0550129f, 0.0208977f, -0.0114122f, -0.0366711f,
    -0.0516576f, -0.0554052f, -0.0490577f, -0.0353319f, -0.0178046f, -0.0001567f,
    0.0145053f, 0.0241143f, 0.0278433f, 0.0260523f, 0.0200389f, 0.0116186f,
    0.0027572f, -0.0049153f, -0.0102388f, -0.0127322f, -0.0125474f, -0.0102960f,
    -0.0068521f, -0.0031416f, 0.0000539f, 0.0022281f, 0.0031937f, 0.0087911f
};

/*
 * *** 01/09/2026: DECIM_COEFFS_48K/INTERP_COEFFS_48K, this project's
 * own real 48kHz-era values, recovered verbatim from an old source ZIP
 * (see DECIM_FACTOR_48K's own comment above for the full story) - not
 * a fresh design, a restoration. DECIM_COEFFS_48K (41 taps, DC gain=1)
 * anti-aliases 48kHz->12kHz; INTERP_COEFFS_48K (40 taps, DC gain=4=
 * the interpolation factor L, same "must supply back the gain zero-
 * stuffing removed" reasoning as the 96K pair above) reconstructs
 * 12kHz->48kHz. Both were reported, at the time, as verified
 * numerically via scipy - not independently re-verified in THIS
 * session beyond confirming the byte values match the recovered
 * source exactly (unlike the shorter biquad filters above, which were
 * cheap enough to also re-derive fresh and cross-check bit-for-bit).
 */
#define DECIM_COEFFS_48K_TAPS 41U
static const float32_t DECIM_COEFFS_48K[DECIM_COEFFS_48K_TAPS] = {
    0.0000464098f, 0.0001604721f, 0.0002054552f, -0.0001018100f, -0.0009420342f, -0.0019856045f,
    -0.0022039177f, -0.0003366122f, 0.0039477596f, 0.0088755645f, 0.0105351209f, 0.0047914879f,
    -0.0093236751f, -0.0267037662f, -0.0362087960f, -0.0248893350f, 0.0149572705f, 0.0796076886f,
    0.1526768100f, 0.2105814863f, 0.2326200509f, 0.2105814863f, 0.1526768100f, 0.0796076886f,
    0.0149572705f, -0.0248893350f, -0.0362087960f, -0.0267037662f, -0.0093236751f, 0.0047914879f,
    0.0105351209f, 0.0088755645f, 0.0039477596f, -0.0003366122f, -0.0022039177f, -0.0019856045f,
    -0.0009420342f, -0.0001018100f, 0.0002054552f, 0.0001604721f, 0.0000464098f
};

#define INTERP_COEFFS_48K_TAPS 40U /* must be a multiple of DECIM_FACTOR_48K (4) */
static const float32_t INTERP_COEFFS_48K[INTERP_COEFFS_48K_TAPS] = {
    0.0002119268f, 0.0005815043f, 0.0003992317f, -0.0013967222f, -0.0049632048f, -0.0080461863f,
    -0.0060033199f, 0.0052135661f, 0.0239471765f, 0.0393545157f, 0.0342535584f, -0.0040805948f,
    -0.0697381812f, -0.1303465951f, -0.1346151143f, -0.0361678797f, 0.1768670476f, 0.4640366160f,
    0.7403911421f, 0.9101015131f, 0.9101015131f, 0.7403911421f, 0.4640366160f, 0.1768670476f,
    -0.0361678797f, -0.1346151143f, -0.1303465951f, -0.0697381812f, -0.0040805948f, 0.0342535584f,
    0.0393545157f, 0.0239471765f, 0.0052135661f, -0.0060033199f, -0.0080461863f, -0.0049632048f,
    -0.0013967222f, 0.0003992317f, 0.0005815043f, 0.0002119268f
};

/*
 * El convenio de signo de la banda lateral:
 * audio = I_retrasada + signo*Hilbert(Q).
 * NOTA del 30/07/2026: la implementacion original a velocidad entera
 * tenia el fallo de orden de coeficientes que se explica encima de
 * HILBERT_COEFFS, y eso negaba en silencio la salida del Hilbert. Si en
 * aquella compilacion las bandas laterales parecian "cambiadas", ese
 * fallo -ya arreglado- era el motivo. Con el orden corregido, lo de
 * abajo es la mejor apuesta de partida: si USB y LSB siguen saliendo
 * cambiadas en el banco, se pone esto a 1 y no se toca nada mas.
 */
#define SSB_SWAP_SIDEBANDS 0
#if SSB_SWAP_SIDEBANDS
#define SSB_USB_SIGN (+1.0f)
#define SSB_LSB_SIGN (-1.0f)
#else
#define SSB_USB_SIGN (-1.0f)
#define SSB_LSB_SIGN (+1.0f)
#endif

/* DC blocker pole: y[n] = x[n] - x[n-1] + R*y[n-1]. R=0.9990 at
 * 96kHz (was 0.9980 @ 48kHz, and 0.9995 @ 192kHz before that - see
 * sdr_rx.h's SDR_RX_BLOCK_SAMPLES comment), same tau (~10.4ms) puts
 * the corner around the same ~15Hz regardless of Fs, since R=exp(-1/
 * (fs*tau)) - verified: fs=96000 gives 0.99900 to 5 decimal places.
 * Left as a scalar one-pole - cheap enough (1 MAC/sample) that a
 * CMSIS block call isn't worth the extra buffer/call overhead.
 *
 * *** 01/09/2026: two values now, selected by demod_am_set_active_
 * rate() into s_dcb_r below *** - DCB_R_48K is this project's own
 * real, previously-shipped 48kHz-era value (recovered verbatim from
 * an old source ZIP, then independently re-verified with the same
 * exp(-1/(fs*tau)) formula before trusting it). */
#define DCB_R_96K 0.9990f
#define DCB_R_48K 0.9980f

/* AGC_TARGET y AGC_GAIN_MAX viven ahora en agc.h, con el lazo que los
 * usa - ver alli por que el lazo dejo de estar copiado dos veces en este
 * fichero. Aqui se quedan los dos SUELOS DE PICO, que si son de cada
 * camino: la escala de la señal no es la misma a la salida del detector
 * de envolvente que a la del discriminador de FM. */
#define AGC_PEAK_MIN 40.0f
/*
 * EL SUELO DE PICO DEL AUTOMATICO DE GANANCIA, PROPIO DEL WFM. Añadido
 * el 05/08/2026, despues de que los registros de la placa de verdad
 * clavaran en esta constante exacta el informe de "la primera vez que
 * entro en WFM despues de arrancar suena mudo o distorsionado, la
 * segunda vez va bien". El AGC_PEAK_MIN de arriba -40,0f- esta ajustado
 * a la escala de señal de AM, banda lateral y NFM. El discriminador en
 * crudo del WFM llega de forma natural hasta mas o menos
 * +/-pi*WFM_DISC_GAIN -unos +/-22.900, confirmado en los registros- e
 * incluso despues de la cadena de bloqueador de continua, desenfasis y
 * paso bajo de audio, su envolvente tipica se queda en los miles bajos
 * -entre unos 3.000 y 9.000, tambien confirmado-. Arrancar el lazo de
 * s_wfm_agc_peak desde un suelo de 40 cuando la señal de verdad es de
 * 100 a 200 veces mayor hacia que los primeros bloques calcularan una
 * ganancia de AGC_TARGET/40 -recortada a AGC_GAIN_MAX = 300- y
 * empujaran la salida a recorte duro, justo en +/-AGC_TARGET (18.000),
 * muestra tras muestra, hasta que el seguimiento de pico se ponia al
 * dia varios bloques despues. Eso se oye como un zumbido aspero y
 * recortado, no como silencio, pero por lo visto en el banco no se
 * distingue de "no funciona". La SEGUNDA entrada en WFM sonaba bien
 * porque s_wfm_agc_peak se conserva entre sesiones de WFM -no se
 * reinicia salvo al arrancar, ver el comentario donde se declara- y
 * para entonces ya se habia adaptado a algo parecido al nivel real.
 * Aqui se pone a 4000,0f: comodamente dentro del margen de regimen
 * permanente observado, asi que el primer bloque arranca ya en el orden
 * correcto en vez de tener que subir hasta alli por las malas.
 */
#define WFM_AGC_PEAK_MIN 4000.0f

/*
 * Per-profile release coefficients (peak *= this, per sample @ 96kHz,
 * was 48kHz, and 192kHz before that - see sdr_rx.h's
 * SDR_RX_BLOCK_SAMPLES comment) - see agc_profile_t's comment in
 * demod_am.h for what each one is for. Computed offline as
 * exp(-1/(fs*tau)) for the target time constant tau (UNCHANGED tau
 * values across every Fs move - only fs itself moves), same method as
 * WFM_DEEMPH_ALPHA above:
 *
 *   AGC_RELEASE_SLOW   : tau=700ms -> 0.99998512f
 *   AGC_RELEASE_MEDIUM : tau=175ms -> 0.99994048f (this was, to 5
 *                         decimal places at the OLD 192kHz rate, the
 *                         ORIGINAL single AGC_RELEASE value this
 *                         project always used before profiles existed
 *                         - MEDIUM is the default specifically so
 *                         existing behavior doesn't change for anyone
 *                         who never touches the new badge)
 *   AGC_RELEASE_FAST   : tau=60ms  -> 0.99982640f
 *
 * AGC_PROFILE_MANUAL doesn't use any of these - see the loop in
 * demod_am_process_raw() and agc_profile_t's MANUAL note.
 *
 * *** 01/09/2026: _48K counterparts added, same tau targets, computed
 * at fs=48000 - this project's own real, previously-shipped 48kHz-era
 * values (recovered verbatim from an old source ZIP, then
 * independently re-verified with the same exp(-1/(fs*tau)) formula
 * before trusting them - see demod_am_set_active_rate()'s comment in
 * demod_am.h for the full "48kHz option" story). ***
 */
#define AGC_RELEASE_SLOW_96K   0.99998512f
#define AGC_RELEASE_MEDIUM_96K 0.99994048f
#define AGC_RELEASE_FAST_96K   0.99982640f
#define AGC_RELEASE_SLOW_48K   0.99997024f
#define AGC_RELEASE_MEDIUM_48K 0.99988096f
#define AGC_RELEASE_FAST_48K   0.99965284f

/*
 * WFM's OWN DC blocker pole + AGC release coefficients, at WFM's
 * actual 192kHz rate - added 05/08/2026 when WFM got its own separate
 * processing path (demod_wfm_process_raw()) running at 192kHz while
 * AM/SSB/NFM (DCB_R/AGC_RELEASE_* above) stayed at 48kHz. These are
 * simply the ORIGINAL values this project used everywhere before
 * 04/08/2026's 48kHz move - same tau targets (DCB ~15Hz corner;
 * AGC_RELEASE tau=700/175/60ms), just computed at fs=192kHz instead of
 * 48kHz, since exp(-1/(fs*tau)) genuinely depends on fs. WFM has its
 * own separate AGC state (s_wfm_agc_peak) and DC blocker state
 * (s_wfm_dcb_x1/y1) too - see demod_wfm_process_raw().
 */
#define WFM_DCB_R               0.9995f
#define WFM_AGC_RELEASE_SLOW    0.99999256f
#define WFM_AGC_RELEASE_MEDIUM  0.99997024f
#define WFM_AGC_RELEASE_FAST    0.99991320f

/*
 * LA BAJADA EN FRECUENCIA, GIRANDO A SR/4. Del 30/07/2026; el usuario
 * aporto el codigo, eficiente y ya probado en otro sitio. Todo el fondo
 * esta en la nota de SINTONIA POR FRECUENCIA INTERMEDIA BAJA de
 * demod_am.h, incluido el intento anterior con un oscilador a Fs/8 que
 * se deshizo, y el fallo de tiempos del I2C a pedales al pasar de -O0 a
 * -O2 -sin relacion ninguna- que resulto ser la causa de verdad de
 * aquella regresion.
 *
 * ARREGLO DEL SENTIDO, del 30/07/2026, el mismo dia: la primera version
 * de este giro usaba e^(+j*2*pi*n/4) -el espectro sube-, suponiendo que
 * la señal buena, con el oscilador local sintonizado
 * DEMOD_IF_OFFSET_HZ por debajo de la emisora elegida, iba a caer en
 * +SR/4. En el banco resulto que caia en -SR/4. La correspondencia de
 * canales I/Q de esta placa ya esta documentada en otra parte de este
 * codigo como que no es la de los libros -ver sdr_rx.h-, asi que el
 * signo de "para donde es arriba" no es algo que aqui se pueda suponer
 * desde los principios. Arreglado usando el giro conjugado,
 * e^(-j*2*pi*n/4), que recorre 1, -j, -1, +j en vez de 1, +j, -1, -j.
 * Sigue sin multiplicaciones: solo cambios de signo y un intercambio de
 * I con Q, aplicados a cada grupo de cuatro muestras:
 *   n%4==0: igual                        (por 1, sin tocar)
 *   n%4==1: (I,Q) -> (Q, -I)             (por -j)
 *   n%4==2: (I,Q) -> (-I, -Q)            (por -1)
 *   n%4==3: (I,Q) -> (-Q, I)             (por +j)
 * SDR_RX_BLOCK_SAMPLES (512) es multiplo entero de 4, asi que -el mismo
 * argumento que en la version de Fs/8 de antes- la fase no se va ni se
 * rompe en los limites de bloque: la n = 0 de cada bloque cae siempre en
 * el caso de "igual".
 */

/* CMSIS biquad instances + their state (state must be caller-owned,
 * 4 floats per stage: x[n-1], x[n-2], y[n-1], y[n-2]). chf_i/chf_q
 * share CHF_COEFFS (read-only) but each needs its own state, since
 * I and Q are independent signals through the same filter shape. */
static arm_biquad_casd_df1_inst_f32 s_chf_i_inst;
static arm_biquad_casd_df1_inst_f32 s_chf_q_inst;

static float32_t s_chf_i_state[CHF_STAGES * 4U];
static float32_t s_chf_q_state[CHF_STAGES * 4U];



/* Las instancias y el estado del filtro de audio de AM y banda lateral:
 * TRES por separado -4K0, 2K3 y 1K8-. El juego de diseño esta en el
 * comentario de ALPF_4K0_COEFFS de mas arriba y el selector en si en el
 * de demod_am_set_audio_bw() de demod_am.h. Son instancias
 * independientes en vez de reapuntar una sola compartida a otros
 * coeficientes en cada cambio, y por un motivo: el buffer de estado del
 * biquad de CMSIS guarda el historico de x[n-1], x[n-2], y[n-1] e
 * y[n-2] de cada etapa, que solo es valido para los coeficientes que lo
 * produjeron. Cambiar los coeficientes por debajo de un estado vivo
 * seria darle a la ecuacion en diferencias del filtro NUEVO el
 * historico rancio del VIEJO, y eso chasquea unas cuantas muestras en
 * cada cambio. Con tres instancias enteras el problema no existe: cada
 * una solo ve datos a traves de sus propios coeficientes, asi que no hay
 * nada que resincronizar cuando demod_am_process_raw() cambia de cual
 * usa la SALIDA. El mismo razonamiento en el que ya se apoyan las
 * instancias aparte del WFM y el NFM, solo que aplicado a un selector en
 * ejecucion y no a un cambio de modo. */
/* Las cuatro cascadas de audio de antes del filtro de dos cortes se
 * quitaron el 24/10/2026: estaban declaradas e inicializadas y no las usaba
 * nadie. Ver el comentario del paso 3 de demod_am_process_raw(). */

/*
 * EL FILTRO DE DOS CORTES - etapa 34, 24/09/2026.
 *
 * Los tres de arriba (4K0/2K3/1K8) eran paso BAJO y estaban precalculados.
 * Este se DISEÑA en marcha a partir de los dos cortes que pida el
 * operador - ver audiofil.h-, asi que sus coeficientes cambian mientras
 * la radio suena.
 *
 * Y AHI ESTA LO DELICADO: los coeficientes los lee la interrupcion de
 * audio. Escribir quince floats encima de los que esta usando deja al
 * filtro, durante unas muestras, con media cascada vieja y media nueva -
 * que no es un filtro, es cualquier cosa, y con polos de cualquier cosa.
 *
 * Por eso hay DOS juegos completos y un indice. Se construye en el que NO
 * se esta usando y luego se cambia el indice, que es una sola escritura
 * de una palabra. La interrupcion lee el indice una vez por bloque y a
 * partir de ahi todo lo que toca es coherente.
 *
 * Cambiar de juego tira el historial del biquad, o sea que se oye un
 * chasquido al mover el filtro. Es honrado: mover un filtro chasquea
 * siempre, y lo unico que se podria hacer para evitarlo -copiar el
 * historial- seria darle al filtro nuevo una historia que no es la suya.
 */
/* Declarada aqui arriba porque el filtro la necesita y su definicion de
 * verdad viene mas abajo: los cortes estan diseñados PARA una tasa. */
static uint8_t s_active_rate_is_48k;
static void fil_construye(uint8_t fam);

#define FIL_JUEGOS 2U
static float32_t s_fil_coef[FIL_JUEGOS][AUDIOFIL_COEFS];
static float32_t s_fil_state[FIL_JUEGOS][AUDIOFIL_ETAPAS * 4U];
static arm_biquad_casd_df1_inst_f32 s_fil_inst[FIL_JUEGOS];
static volatile uint8_t s_fil_act;    /* cual usa la interrupcion */

/*
 * Los cortes, uno por familia de modo. Que cada familia recuerde el suyo
 * es lo que hace util tener dos mandos: el filtro que quieres en banda
 * lateral no es el que quieres en AM, y tener que reajustarlo cada vez
 * que cambias de modo convierte un ajuste fino en una molestia.
 *
 * Los valores de fabrica son los de SIEMPRE -4 kHz por arriba y nada por
 * abajo, que es exactamente lo que hacia AUDIO_BW_4K0- para que quien no
 * toque esto no note ningun cambio. NFM se queda con sus 6 kHz de
 * siempre, ahora ajustables.
 *
 * ======================================================================
 * *** MENOS EL CORTE BAJO DE BANDA LATERAL, QUE PASA A 300 Hz.
 * 27/10/2026, revision a fondo de espejos y armonicos. ***
 * ======================================================================
 *
 * Estaba en CERO, y eso dejaba dentro del paso de banda justo la zona
 * donde el metodo de fases NO rechaza la banda contraria. Medido extremo
 * a extremo sobre las 63 tomas de HILBERT_COEFFS:
 *
 *     100 Hz   -7,7 dB      400 Hz  -41,6 dB
 *     150 Hz  -11,8         500 Hz  -66,1
 *     200 Hz  -16,2         700 Hz a 5 kHz: cancelacion EXACTA
 *     300 Hz  -26,9
 *
 * O sea que por debajo de 400 Hz la banda que se supone rechazada entra
 * casi entera: una emisora pegada al dial POR EL LADO MALO se cuela como
 * retumbe a menos de 20 dB. Y eso no es un fallo del filtro, es lo que da
 * de si un transformador de Hilbert de 63 tomas; lo que estaba mal era no
 * acotarlo por ningun sitio.
 *
 * 300 Hz es ademas el corte bajo de toda la vida en banda lateral -la
 * voz empieza ahi- asi que no se pierde nada que se quiera oir, y se
 * gana no oir lo que no esta.
 *
 * SIGUE SIENDO AJUSTABLE: quien quiera los graves se baja el mando y ya.
 * Lo que cambia es de donde parte.
 *
 * AM, SAM y FM estrecha se quedan en cero: alli no hay banda lateral
 * contraria que rechazar, asi que el corte bajo no compra nada y quitar
 * graves en AM si se nota.
 */
static uint16_t s_fil_lo[FIL_FAM_N] = {  300U,    0U,    0U,    0U };
static uint16_t s_fil_hi[FIL_FAM_N] = { 4000U, 4000U, 4000U, 6000U };
static uint8_t  s_fil_fam_puesta = 0xFFU;   /* la que hay construida */

/*
 * FILTRO DE CW - 22/09/2026, a peticion del usuario del proyecto.
 *
 * Paso banda de unos 500 Hz centrado en el tono de CW, que es lo que
 * lleva cualquier radio de telegrafia y lo que le faltaba a esta: el
 * filtro mas estrecho que habia eran 1800 Hz, o sea que en CW se oian
 * todas las estaciones de un trozo de banda a la vez.
 *
 * ES PARA EL OIDO, NO PARA EL DECODIFICADOR, y conviene tenerlo claro:
 * cw.c se alimenta de s_ssb_dec, que esta ANTES de este filtro en la
 * cadena (ver el comentario de la integracion del CW), asi que esto no
 * cambia ni para bien ni para mal lo que decodifica. Lo que cambia es
 * poder encontrar la estacion de oido y no tener que hacerlo mirando el
 * osciloscopio.
 *
 * Los coeficientes se calculan en marcha y no salen de una tabla, porque
 * el centro sigue al tono ajustado y ese lo mueve el usuario. Formula de
 * paso banda de Robert Bristow-Johnson con Q 0,9 en dos secciones, que
 * medido da 499 Hz de anchura a -3 dB y ganancia 1,000 en el centro a
 * las dos frecuencias de muestreo.
 */
/*
 * CUATRO etapas, no dos - 22/09/2026, pedido por el usuario: en CW hacia
 * falta un ancho mas estrecho, porque se colaban varias senales a la vez.
 *
 * El ancho no era el unico problema, ni el principal. Medido con
 * sim/cwbw.c, que evalua ESTOS coeficientes:
 *
 *   etapas   -3 dB     -20 dB    -40 dB
 *      2     250 Hz    1167 Hz   3851 Hz
 *      4     250 Hz     846 Hz   1725 Hz
 *      6     250 Hz     769 Hz   1364 Hz
 *
 * O sea: con dos etapas, aunque estreches el filtro a 250 Hz, una senal a
 * 1,9 kHz del tono sigue entrando a -40 dB, que se oye perfectamente de
 * fondo. La falda es lo que decide cuantas senales escuchas a la vez, no el
 * numero de -3 dB. Cuatro etapas la parten por la mitad; de seis en adelante
 * ya casi no se gana.
 *
 * Cuesta dos biquads mas por muestra de audio. arm_biquad_cascade_df1_f32()
 * son unos 10 ciclos por etapa y muestra: a 96 kHz, 2 Mciclos/s de 200, o
 * sea un 1% del reloj, y solo en CW.
 */
/*
 * DOS JUEGOS TAMBIEN AQUI - revision a fondo del 08/10/2026.
 *
 * Esto era UN solo juego de coeficientes y alpf_cw_build() los reescribia
 * encima, con la interrupcion de audio viva. Es exactamente la averia que
 * el comentario de s_fil_coef -unas lineas mas arriba- describe y evita
 * desde el 24/09, solo que al filtro de CW se le olvido darle la misma
 * solucion.
 *
 * Y AQUI DUELE MAS QUE EN EL OTRO, porque son cuatro secciones iguales en
 * cascada: si la interrupcion entra entre la escritura de a1 y la de a2,
 * la cascada entera corre con el a1 nuevo y el a2 viejo. Medido sobre la
 * formula de arriba, con el tono en 800 Hz y bajando el ancho de 500 a
 * 450 Hz, los polos de esa mezcla salen en 1,04; entre dos de los anchos
 * que ofrece la radio, en 1,21. Un polo fuera del circulo es una
 * exponencial creciente: unas pocas muestras bastan para llevar el audio
 * al tope de escala, y eso es el chasquido fuerte que se oye al mover el
 * mando de ancho o el de tono en CW.
 *
 * El arreglo es el mismo de s_fil_coef y por las mismas razones: se
 * construye en el juego que NO suena y luego se cambia el indice, que es
 * una sola escritura de una palabra. La interrupcion lo lee una vez por
 * bloque y a partir de ahi todo lo que toca es coherente. Lo que queda es
 * el chasquido honrado de tirar el historial del biquad, que es el que
 * hace cualquier radio al mover un filtro.
 */
#define ALPF_CW_STAGES 4U
static arm_biquad_casd_df1_inst_f32 s_alpf_cw_inst[FIL_JUEGOS];
static float32_t s_alpf_cw_state[FIL_JUEGOS][ALPF_CW_STAGES * 4U];
static float32_t s_alpf_cw_coeffs[FIL_JUEGOS][ALPF_CW_STAGES * 5U];
static volatile uint8_t s_alpf_cw_act;   /* cual usa la interrupcion */
static float     s_alpf_cw_hz = CONFIG_CW_PITCH_HZ;
/* Ancho a -3 dB del filtro de CW. 500 Hz de partida, que es el ancho
 * clasico de un filtro de CW de radio comercial. */
static float     s_alpf_cw_bw = 500.0f;

/* WFM audio LPF instance/state - separate from s_alpf_inst above
 * (NFM), see WFM_ALPF_COEFFS' comment for why. */
static arm_biquad_casd_df1_inst_f32 s_wfm_ifbw_i_inst;
static arm_biquad_casd_df1_inst_f32 s_wfm_ifbw_q_inst;
static arm_biquad_casd_df1_inst_f32 s_wfm_alpf_wide_inst;
static arm_biquad_casd_df1_inst_f32 s_wfm_alpf_norm_inst;
static arm_biquad_casd_df1_inst_f32 s_wfm_alpf_narrow_inst;
static float32_t s_wfm_ifbw_i_state[WFM_IFBW_STAGES * 4U];
static float32_t s_wfm_ifbw_q_state[WFM_IFBW_STAGES * 4U];
static float32_t s_wfm_alpf_wide_state[WFM_ALPF_STAGES * 4U];
static float32_t s_wfm_alpf_norm_state[WFM_ALPF_STAGES * 4U];
static float32_t s_wfm_alpf_narrow_state[WFM_ALPF_STAGES * 4U];

/* NFM channel filter instance/state - separate from s_chf_i/q_inst
 * above (AM/SSB) - see NFM_CHF_COEFFS' comment for why NFM can't just
 * reuse CHF_COEFFS' narrower corner. NFM has no audio-LPF instance of
 * its own (unlike WFM) - it reuses s_alpf_inst, see demod_am.h's NFM
 * note. */
/* La nota que deja demod_am_chf_ancho() y que aplica la interrupcion:
 * 0 = nada que hacer, 1 = cargar el de AIS, 2 = cargar el de NFM. */
static volatile uint8_t s_ais_chf_pide;
static arm_biquad_casd_df1_inst_f32 s_nfm_chf_i_inst;
static arm_biquad_casd_df1_inst_f32 s_nfm_chf_q_inst;
static float32_t s_nfm_chf_i_state[NFM_CHF_STAGES * 4U];
static float32_t s_nfm_chf_q_state[NFM_CHF_STAGES * 4U];

/*
 * Carga el filtro de canal de NFM con los coeficientes que tocan: los de
 * NFM de siempre, o los anchos de AIS si el modo esta puesto.
 *
 * arm_biquad_cascade_df1_init_f32() pone a cero el estado que le das, asi
 * que llamar a esto ademas deja el filtro sin transitorios - que es justo
 * lo que hace falta al entrar y salir del modo.
 */
static void nfm_chf_carga(uint8_t es_48k)
{
    const float32_t *c;

    if (s_ais_chf) { c = es_48k ? AIS_CHF_48K_COEFFS : AIS_CHF_96K_COEFFS; }
    else           { c = es_48k ? NFM_CHF_48K_COEFFS : NFM_CHF_96K_COEFFS; }

    arm_biquad_cascade_df1_init_f32(&s_nfm_chf_i_inst, NFM_CHF_STAGES, c,
                                    s_nfm_chf_i_state);
    arm_biquad_cascade_df1_init_f32(&s_nfm_chf_q_inst, NFM_CHF_STAGES, c,
                                    s_nfm_chf_q_state);
}

/*
 * Y SE PIDE DESDE FUERA, PERO SE APLICA DENTRO - 09/10/2026.
 *
 * Esto lo llama el bucle principal al entrar y salir de AIS. Y AIS, NFM y
 * APRS son los tres DEMOD_MODE_NFM a la misma tasa, asi que
 * apply_demod_mode() no toca el gancho de audio: la interrupcion sigue
 * corriendo y sigue filtrando CON ESTE MISMO filtro mientras
 * arm_biquad_cascade_df1_init_f32() le cambia los coeficientes y le pone el
 * array de estado a cero. Las dos cosas se entrelazan y el filtro acaba con
 * un estado que no es ni el viejo ni el nuevo: un golpe audible en NFM al
 * conmutar, y la primera rafaga de AIS pasando por un filtro descuadrado -
 * justo lo que el comentario del sitio donde se llama dice que este orden
 * existe para evitar.
 *
 * Este fichero ya resuelve dos veces el mismo problema bien: fil_construye()
 * y alpf_cw_build() montan el juego NUEVO aparte y lo ponen en servicio con
 * UNA escritura de una palabra. Aqui no hay dos juegos que alternar -el
 * estado es el mismo array- asi que se hace al reves y sale mas barato: se
 * deja una NOTA de una palabra, y quien la aplica es la propia
 * interrupcion, al principio del bloque, donde no hay nadie filtrando.
 */
void demod_am_chf_ancho(uint8_t si)
{
    s_ais_chf_pide = si ? 1U : 2U;   /* 1 = ancho de AIS, 2 = el de NFM */
}

/*
 * ======================================================================
 * CUANTO PASA EL FILTRO DE CANAL DE FM ESTRECHA - 25/10/2026.
 * ======================================================================
 *
 * Avisado por quien la prueba: en AM y en banda lateral la banda sombreada
 * del espectro tiene el ancho de la modulacion, y en FM estrecha solo se ve
 * una raya fina.
 *
 * Y es verdad, y la razon es que main.c no tenia a quien preguntarle. En
 * AM y banda lateral el ancho lo pone el filtro de AUDIO -los dos cortes de
 * audiofil.c- y eso se consulta con fil_cortes(). En FM estrecha ese filtro
 * no dice nada del sitio que ocupa la señal en la antena: lo que lo decide
 * es el filtro de CANAL, que corre sobre el I/Q complejo ANTES del
 * discriminador y vive aqui dentro.
 *
 * Asi que se pregunta aqui. Devuelve el semiancho en hercios, que es lo que
 * se sombrea a cada lado de la marca:
 *
 *     6.250 Hz   el de siempre, el codo de NFM_CHF_COEFFS -canal de voz de
 *                12,5 kHz, que es el reparto europeo-
 *     9.000 Hz   el ancho, el codo de AIS_CHF_COEFFS, que es el que se carga
 *                con AIS y con la SSTV en FM
 *
 * Los dos numeros son los CODOS DE DISEÑO de esos dos filtros, medidos y
 * escritos en el comentario de cada tabla de coeficientes. No son una
 * estimacion y no hay que ajustarlos a ojo: el dia que se rediseñe uno de
 * los dos filtros, este numero se cambia con el.
 *
 * Mira la peticion y no el estado aplicado -s_ais_chf_pide, no lo que la
 * interrupcion haya cargado ya- a proposito: la nota la deja el bucle
 * principal y la aplica la interrupcion al principio del bloque siguiente,
 * y lo que se dibuja tiene que ser lo que se acaba de pedir y no lo de hace
 * dos milisegundos.
 */
uint16_t demod_am_nfm_ancho_hz(void)
{
    return (s_ais_chf_pide == 1U) ? 9000U : 6250U;
}

/* FM discriminator state: previous block's last complex sample,
 * carried across blocks so the delay-and-conjugate-multiply (see
 * demod_am.h's WFM note) has a valid z[n-1] for n=0 of every new
 * block, same pattern as the SSB delay-match history below. SHARED
 * BETWEEN WFM AND NFM (added 31/07/2026) - both call the same
 * fm_discriminate() helper and are never active at once, so one set
 * of state is enough; see demod_am.h's NFM note. WFM de-emphasis
 * state (single-pole LPF, see WFM_DEEMPH_ALPHA) is NFM-irrelevant
 * (NFM doesn't de-emphasize, see demod_am.h) and stays WFM-only. */
static float32_t s_fm_i_prev;
static float32_t s_fm_q_prev;
static float s_wfm_deemph_y1;
/* La continua que se le esta quitando a la I y a la Q antes del
 * discriminador - 11/10/2026. El porque, las medidas y la constante de
 * tiempo estan en el comentario largo delante de fm_discriminate(); aqui
 * solo viven porque demod_am_init() las pone a cero y esta mas arriba. */
#define WFM_DC_ALFA (1.0f / 512.0f)   /* ~1,4 s con bloques de 2,667 ms */
/*
 * EL TOPE DE LA CORRECCION, Y ES LO QUE HACE QUE ESTO SEA SEGURO.
 *
 * Sin mezclador -esta cadena no lo lleva, a proposito: ver su comentario-
 * la portadora de WFM VIVE EN CONTINUA. Y entonces un quitador de continua
 * no puede distinguir el offset del convertidor de una portadora sin
 * modular: las dos son un vector quieto. No es un detalle de
 * implementacion, es una ambiguedad de verdad.
 *
 * El primer intento de esto no llevaba tope, y el banco lo cazo. Portadora
 * FUERTE, offset CERO, modulacion cada vez mas floja -o sea un pasaje
 * tranquilo, que es cuando mas se nota lo que suene mal-:
 *
 *   beta   J0(beta)   sin tope   con tope 512   antes de todo esto
 *   2,0      0,224       0,7 %        0,1 %          0,0 %
 *   0,8      0,846      17,7 %        0,0 %          0,0 %
 *   0,4      0,960      33,7 %        0,0 %          0,0 %
 *   0,2      0,990      44,8 %        0,0 %          0,0 %
 *
 * (beta = desviacion / frecuencia de audio; J0(beta) es la parte de la
 * senal que esta en continua. Con beta pequena casi TODA la senal es
 * continua, y quitarla es quitar la emisora.)
 *
 * Lo que deshace la ambiguedad no es mas matematica, es saber de que
 * tamano son las cosas: el offset de un convertidor son decenas o unos
 * pocos cientos de cuentas, y una portadora utilizable son miles. Asi que
 * la correccion se ACOTA a lo que un offset puede ser. Pasado el tope, lo
 * que hay delante ya no es un offset.
 *
 * 512 cuentas salieron del barrido de arriba: es el mayor que sigue
 * dejando el caso malo igual que estaba (0,1 % contra 0,0 %), y cubre de
 * sobra el offset de un codec. Con 1.024 ya se nota (0,3 %).
 *
 * =====================================================================
 * Y 512 SE QUEDO CORTO - 26/10/2026, revision a fondo de WFM.
 * =====================================================================
 *
 * El barrido de arriba midio una sola cara: cuanto DAÑA el tope al caso
 * protegido. La otra cara -que pasa cuando la fuga de verdad es MAYOR que
 * el tope- no la midio nadie, porque el banco de entonces solo probaba
 * offsets de 0, 120 y 300 cuentas y los tres caben dentro.
 *
 * sim/wfm_tope.c los pasa de ahi. Con una emisora mediana (portadora de
 * 4.000 cuentas) y el tope en 512:
 *
 *     fuga   residuo   residuo/portadora    THD    basura audible
 *     1.000      488                 12%   0,49%           0,03%
 *     2.000    1.488                 37%   1,17%           0,04%
 *     3.000    2.488                 62%   2,59%           0,41%
 *     5.000    4.488                112%    645%          97,51%
 *
 * El acantilado esta clavado en residuo = portadora, que es lo que ya
 * predice el comentario de fm_discriminate(): el vector deja de dar la
 * vuelta al origen. Lo que el tope garantiza es que ese acantilado EXISTA
 * para cualquier fuga mayor que el. Y esto es FM ancha, donde el firmware
 * pone el PGA al tope -47,5 dB- al entrar en el modo, que es justo lo que
 * amplifica la fuga.
 *
 * El numero nuevo sale de correr LOS DOS BANCOS con el tope barrido, que
 * es lo que no se hizo la primera vez:
 *
 *     tope    caso protegido (wfm_dc)       fuga de 2.000 con portadora
 *             beta 0,8 / 0,4 / 0,2          de 4.000: residuo y THD
 *      512       0,0 / 0,0 / 0,0 %            1.488 (37%)   1,17%
 *    1.024       0,0 / 0,0 / 0,0 %              488 (12%)   0,49%
 *    2.048       0,3 / 0,4 / 0,1 %              152 ( 4%)   0,32%
 *    4.096       7,3 / 3,1 / 0,3 %   <- MAL     152 ( 4%)   0,32%
 *
 * 2.048 es el mayor que deja el caso protegido por debajo del 1 % -la
 * raya roja del banco es el 2 %- y cuadruplica la fuga que se puede
 * corregir. Con 4.096 el quitador ya se come una portadora poco modulada,
 * que es exactamente lo que el tope viene a impedir.
 *
 * Y para saber si incluso 2.048 se queda corto en una radio concreta no
 * hay que adivinar: demod_wfm_get_dc_crudo() devuelve lo que el lazo mide
 * SIN topar, y la ventana de Informacion enseña los dos numeros.
 */
#ifndef WFM_DC_TOPE
#define WFM_DC_TOPE 2048
#endif
/*
 * ======================================================================
 * Y EL TOPE DE VERDAD ES UNA FRACCION DE LA PORTADORA, NO UN NUMERO.
 * 26/10/2026, al revisar la subida de arriba.
 * ======================================================================
 *
 * Subir el tope de 512 a 2.048 a secas ROMPIA un caso que ninguno de los
 * dos bancos pisaba: beta = 0, o sea portadora QUIETA. Los dos barren la
 * modulacion hasta beta = 0,2 y se paran ahi. Medido despues, con 1,5 s de
 * portadora sin modular y el tono volviendo luego:
 *
 *     portadora   con tope 512          con tope 2048
 *         800     resta 512 (64%)  ok   resta 800 (100%)  44,8 % de basura
 *       1.000     resta 512 (51%)  ok   resta 1000 (100%) 44,8 %
 *       2.000     resta 512 (26%)  ok   resta 2000 (100%) 44,8 %
 *       3.000     resta 512 (17%)  ok   resta 2048 (68%)  ok
 *
 * Cualquier portadora entre el tope viejo y el nuevo se BORRA ENTERA
 * mientras no haya modulacion -el silencio entre canciones, el mono sin
 * piloto, una portadora de prueba- y al volver la modulacion salen 44,8 %
 * de basura durante medio segundo. Ese 44,8 % es, cifra por cifra, el que
 * la tabla "sin tope" de aqui arriba da para beta = 0,2: subir el tope
 * reintroducia exactamente la averia que el tope existe para impedir.
 *
 * LA LECCION: el peligro nunca fue el numero de cuentas, es LA RAZON
 * entre lo que se resta y la portadora. 512 sobre 4.000 es seguro; 512
 * sobre 800 ya es el 64 %, y 2.000 sobre 2.000 es el 100 % y borra la
 * emisora. Un tope fijo es seguro para las emisoras fuertes y peligroso
 * para las flojas, que es al reves de lo que hace falta.
 *
 * Asi que el tope es ahora el MENOR de dos cosas: el absoluto de arriba y
 * una fraccion de la portadora medida, que esta cadena ya calcula para el
 * medidor de S (s_sig_peak, el pico con caida). Medido en el mismo banco:
 * el 51 % y el 68 % de la portadora se portan bien y el 100 % la borra,
 * asi que 0,40 deja un margen de sobra y sigue cuadruplicando lo que se
 * podia corregir en una emisora fuerte.
 */
#ifndef WFM_DC_FRAC
#define WFM_DC_FRAC 0.40f
#endif
/*
 * ======================================================================
 * Y EL SUELO SE MIDE, NO SE INVENTA - 26/10/2026, segunda vuelta de la
 * revision a fondo de FM ancha.
 * ======================================================================
 *
 * Aqui habia un suelo absoluto de 512 cuentas, puesto el mismo dia que la
 * fraccion de arriba y por un motivo correcto: con 120 cuentas de
 * portadora la fraccion sale a 48 y una fuga de 300 no se puede quitar.
 *
 * Pero el suelo se aplicaba SIN CONDICION, o sea tambien en una radio sin
 * fuga ninguna. Y entonces hace exactamente lo que el comentario de la
 * fraccion acaba de explicar que no hay que hacer: para cualquier
 * portadora por debajo de 512/0,286 = 1.792 cuentas, el tope deja de
 * morder y el estimador se come la portadora entera. Medido en
 * sim/wfm_silencio.c, radio sin fuga, 5 s de portadora quieta:
 *
 *     portadora   quita   % de la portadora   tono al volver   basura
 *           300   291,7         97,2 %              -5,8 dB     29,3 %
 *           500   486,2         97,2 %              -5,7 dB     29,0 %
 *           800   512,0         64,0 %               limpio      0,1 %
 *         4.000  1142,9         28,6 %               limpio      0,0 %
 *
 * 500 cuentas no son una emisora al borde del ruido: con la escala del
 * medidor de S de este firmware son siete segmentos de doce, media
 * escala. O sea que el suelo rompia casi todo lo que no fuera una local
 * en cada hueco de programa, y la aspereza de vuelta duraba el segundo y
 * medio que tarda el estimador en soltarla.
 *
 * LO QUE EL SUELO DEBERIA VALER es la fuga de continua DE ESTA RADIO, que
 * es el unico numero que justifica restar mas de lo que la fraccion deja.
 * Y ese numero NO hay que adivinarlo: se mide, aqui mismo, aprovechando
 * que la ambiguedad que da nombre a todo esto solo existe con la
 * portadora QUIETA. Una portadora de FM MODULADA gira, y la media de su
 * giro -el termino J0 de Bessel- es pequeña: medido en sim/wfm_tope.c,
 * con el composite entero y sin fuga ninguna, el lazo sin topar se queda
 * en el 3,8 % de la portadora. O sea que mientras hay modulacion, lo que
 * mide el lazo ES la fuga.
 *
 * Asi que el suelo es s_rf_fuga, que se sigue en el propio bloqueador de
 * continua de demod_wfm_process_raw() -ver alli, que lo cuenta entero- y
 * escala con la ganancia de entrada igual que la estimacion de WFM. En
 * una radio sin fuga se queda en ese 4 % y nunca llega a morder, porque
 * la fraccion deja un 28,6 %. En una radio con fuga vale la fuga, que es
 * lo que el suelo queria decir. Y en el primer medio segundo de cada
 * entrada en el modo vale cero, que cae dentro del silencio de entrada.
 */
static float s_wfm_dc_i;
static float s_wfm_dc_q;
/* Lo mismo, SIN el tope: lo que el lazo cree de verdad. Ver donde se
 * escribe, en demod_wfm_process_raw(), y demod_wfm_get_dc_crudo(). */
static float s_wfm_dc_crudo_i;
static float s_wfm_dc_crudo_q;
/* Bloques vistos desde el ultimo arranque, topado. Sirve para que al
 * principio el filtro sea una MEDIA CORRIENTE -alfa = 1/n, que es la
 * convergencia mas rapida que existe sin sesgo- y solo despues se quede en
 * el seguimiento lento de WFM_DC_ALFA. Sin esto, arrancar costaba segundo
 * y medio de emisora debil sin aparecer; con esto aparece en cuanto hay
 * audio. Es el mismo truco de arranque que usa el AGC de este fichero. */
static uint16_t s_wfm_dc_n;
/* Declaraciones tentativas: las de verdad viven mas abajo en el fichero -el
 * pico con el resto de lo del medidor de S, la fuga con los numeros de la
 * entrada- y wfm_olvida_continua() las necesita antes. El compilador funde
 * cada par. */
static float s_sig_peak;
static uint16_t s_rf_fuga_n;
/* "Hay continua encima de la portadora, y cuanta": salen de la envolvente
 * del bloque. Ver donde se calculan, detras del desentrelazado. */
static uint8_t  s_wfm_hay_dc;
static float    s_wfm_dc_est;
static float    s_wfm_p_ant;     /* la media de |v|^2 del bloque anterior */
/*
 * ======================================================================
 * CUANTO RIZADO HACE FALTA PARA TOCAR NADA: Q/P - 26/10/2026, septima
 * vuelta. Este numero es el que decide si la radio corrige o no corrige,
 * y conviene dejar escrito por que es ALTO y no bajo.
 * ======================================================================
 *
 * Q/P vale A*D/(A^2+D^2), o sea que depende solo de la RAZON entre la
 * continua y la portadora: 0,08 con una continua del 8 % de la portadora,
 * 0,28 con el 30 %, 0,4 con el 50 %, 0,5 con las dos iguales.
 *
 * Y UNA CONTINUA PEQUEÑA NO HACE DAÑO. Medido en sim/wfm_dc.c, radio con
 * un offset de 300 cuentas: con la portadora en 4.000 -o sea un 8 %- el
 * tono sale identico con offset y sin el, y la basura es 0,0 %. Lo que
 * rompe la emisora es la continua GRANDE, la que se acerca a la portadora
 * o la pasa. Asi que corregir por debajo de ahi es meterse a arreglar lo
 * que no esta roto.
 *
 * Y meterse sale caro, porque el numero que sale del rizado NO ES LIMPIO:
 * el ruido de recepcion tambien mueve la envolvente y aporta Q = 1,25*
 * sigma*A, o sea Q/P = 1,25*sigma/A. Con la puerta en el 3 % se abria con
 * un ruido del 2,4 % de la portadora -34 dB de relacion señal/ruido en
 * los 192 kHz, o sea CUALQUIER emisora que no sea local- y entonces la
 * radio se ponia a restarle a la emisora 1,13 veces el ruido. Medido:
 * 1,7 % de distorsion con un 5 % de ruido, 7 % con un 20 %, y el tercer
 * armonico de -58 a -23 dBc.
 *
 * Con la puerta en 0,15 hace falta un ruido del 12 % de la portadora para
 * abrirla por error, y se abre con cualquier continua por encima del 15 %
 * de la portadora, que es muy por debajo de donde empieza a oirse. Entre
 * las dos cosas queda sitio de sobra.
 *
 * PERO EL 12 % NO ES "UNA EMISORA QUE YA NO SE ESCUCHA", que es lo que
 * decia aqui hasta el 26/10/2026 (duodecima vuelta). Un 12 % de amplitud
 * son 18,4 dB de relacion portadora/ruido en los 192 kHz, que despues de
 * la ganancia de FM y del filtro de 15 kHz es una emisora perfectamente
 * escuchable. Asi que la puerta SI se abre sola en recepcion real, y lo
 * que se resta entonces es el residuo J0 de la propia emisora topado en
 * WFM_DC_TOPE. Medido contra una copia con la puerta clavada cerrada,
 * portadora de 12.000 cuentas sin fuga ninguna, +-5 kHz de desviacion:
 *
 *     ruido    resta    basura con puerta    basura sin puerta
 *      10 %      0,0         0,06 %               0,06 %
 *      12 %  1.826,3         0,56 %               0,08 %
 *      20 %  2.048,0         0,79 %               0,18 %
 *      35 %  2.048,0         3,04 %               2,45 %
 *
 * Lo mismo pasa con el convertidor RECORTANDO, que deforma la envolvente y
 * la puerta lo lee como rizado: con la portadora al 183 % del fondo de
 * escala la basura pasa de 0,2 a 0,44 %, y al 366 % a 1,85 %.
 *
 * QUE SE DEJA ASI Y POR QUE. El daño esta acotado por el tope -nunca pasa
 * de WFM_DC_TOPE- y queda por debajo del ruido que la emisora ya trae a
 * esa relacion. Subir la puerta lo alejaria, pero a cambio de dejar de
 * corregir continuas de verdad en ese mismo tramo, que es el caso para el
 * que existe todo esto. El que venga a tocarlo que lo mida contra esta
 * tabla, no contra la frase de antes.
 */
#define WFM_DC_PUERTA 0.15f
/*
 * LA MISMA PUERTA, VISTA DESDE UN SALTO DE NIVEL - 26/10/2026, duodecima
 * vuelta de la revision a fondo.
 *
 * Aqui habia un 0,25 a ojo, y era MAS FLOJO que la puerta, asi que dejaba
 * un hueco por el que se colaba justo lo que venia a tapar.
 *
 * La cuenta. La desviacion se acumula contra la media del bloque
 * ANTERIOR, asi que en un escalon de nivel limpio TODAS las muestras del
 * bloque se desvian lo mismo: MAD = |salto| exacto, sin rizado ninguno. Y
 * entonces Q = (pi/4)*|salto|. La puerta pide Q > 0,15*P, o sea
 *
 *     |salto|/P  >  0,15 * 4/pi  =  0,1910
 *
 * mientras que la guarda pedia |salto|/P < 0,25. Entre 0,1910 y 0,25 el
 * escalon abria la puerta el solo. En amplitud eso es de +0,92 a +1,25 dB
 * subiendo y de -0,76 a -0,97 dB bajando: un desvanecimiento cualquiera.
 *
 * Medido con el 0,25, emisora LIMPIA y radio SIN fuga ninguna, lo que se
 * restaba despues del escalon:
 *
 *     x1,11  +0,91 dB      0,0      x0,92  -0,72 dB      0,0
 *     x1,12  +0,98 dB   2.048,0     x0,91  -0,82 dB   1.805,2
 *     x1,15  +1,21 dB   2.048,0     x0,90  -0,92 dB   2.025,7
 *     x1,16  +1,29 dB      0,0      x0,88  -1,11 dB      0,0
 *
 * y un minuto de desvanecimiento log-normal dejaba la fuga entre 333 y
 * 1.385 cuentas SIN SOLTARLA, porque la puerta se reabre mas deprisa de lo
 * que la ventana de 512 bloques la limpia. Lo que se resta es el residuo
 * J0 de la propia emisora topado en WFM_DC_TOPE, o sea exactamente lo que
 * el tope esta puesto para que no pase.
 *
 * Atado a la puerta, el hueco no existe: lo que abre la puerta por el
 * salto, la guarda ya lo rechaza.
 */
#define WFM_DC_SALTO  (WFM_DC_PUERTA * (4.0f / 3.1415927f))
/* El menor valor visto en la ventana que corre, y cuantos bloques lleva. */
static float    s_wfm_fuga_cand = 3.4e38f;
static uint16_t s_wfm_fuga_vent;
/* Si en la ventana que corre ha habido audio de verdad. Ver donde se usa. */
static uint8_t  s_wfm_hubo_audio;
/*
 * CUANDO CUENTA QUE "HA HABIDO AUDIO" - 26/10/2026, duodecima vuelta de la
 * revision a fondo. Aqui habia un umbral sobre el pico del automatico de
 * ganancia, y tenia dos averias.
 *
 * La primera, el umbral: 2.000 cuentas de pico son unos 8,4 kHz de
 * desviacion, o sea que un pasaje de +-5 kHz -musica tranquila, voz- NO
 * contaba como audio. Medido: canal vacio con ruido, y despues una
 * emisora de 2.000 cuentas con +-5 kHz. El suelo se queda en 843,6 y a las
 * veinte ventanas -casi treinta segundos- sigue en 843,6, sin caer.
 *
 * La segunda, que s_wfm_agc_peak SOLO LO ESCRIBE agc_bloque(), o sea la
 * rama no-MANUAL. Con el perfil en MANUAL se llama a agc_manual() y el
 * pico se queda congelado en lo ultimo que dejo el automatico, asi que ahi
 * la bandera depende de un numero que ya no se actualiza.
 *
 * La tercera, de fondo: medir el audio por el pico de un lazo CON MEMORIA
 * para contestar una pregunta sobre ESTE bloque.
 *
 * Lo que de verdad se quiere saber es si LA FASE DE LA PORTADORA HA
 * BARRIDO dentro del bloque, porque es lo unico que distingue las dos
 * cosas que esta rama confunde: una emisora limpia sin continua -donde
 * tirar el suelo es lo correcto- de una emisora CALLADA -donde tirarlo es
 * perder la medida justo antes de necesitarla-.
 *
 * Y eso ya esta medido, gratis, con dos numeros que el bloque calcula de
 * todas formas: el promedio complejo y la media del modulo al cuadrado.
 * Con la fase barriendo, el promedio se queda en el residuo J0 de la
 * portadora y pesa muy poco contra P; con la portadora quieta, el promedio
 * ES la portadora y pesa P entero.
 *
 *     |promedio|^2 / P  =  J0(beta)^2   con la fase barriendo
 *     |promedio|^2 / P  =  1            con la portadora quieta
 *
 * La mitad separa las dos con holgura: J0(2)^2 = 0,05 y J0(1,5)^2 = 0,26
 * quedan dentro, y la portadora quieta se queda fuera por un factor dos.
 * En desviacion la raya cae sobre +-1,5 kHz de pico con audio de 1 kHz,
 * que es un pasaje practicamente mudo - o sea mas generoso que los 8 kHz
 * del umbral viejo, y por tanto la caida corre mas a menudo, que es la
 * direccion buena.
 *
 * Cuesta dos multiplicaciones y una comparacion POR BLOQUE, y no mira el
 * perfil del AGC, asi que en MANUAL hace exactamente lo mismo. Medido en
 * el mismo guion de arriba, las dos columnas iguales:
 *
 *     desviacion de vuelta   a las 2 ventanas   a las 6   a las 20
 *         +-300 Hz               843,6           843,6     843,6
 *         +-1,5 kHz              210,9             0,8       0,0
 *         +-5 kHz                210,9             0,8       0,0
 *
 * La fila de +-300 Hz es la correcta: beta 0,3 es una portadora
 * practicamente quieta, y ahi NO hay que tirar la medida.
 */
#define WFM_AUDIO_BARRE 0.5f
#define WFM_FUGA_VENTANA 512U   /* la misma constante que WFM_DC_ALFA */

/*
 * WFM's OWN buffers/state, at its OWN 512-sample/192kHz block size -
 * added 05/08/2026 when WFM got its own separate processing path
 * (demod_wfm_process_raw()), independent of AM/SSB/NFM's 128-sample/
 * 48kHz s_i_buf/s_q_buf/s_env/s_audio_out/s_dcb_x1/y1/s_agc_peak
 * above (see sdr_rx.h's SDR_RX_BLOCK_SAMPLES_MAX comment for why this
 * project went with fully separate buffers per rate rather than
 * making every shared buffer size-aware - the separate-path
 * decision). s_wfm_alpf_inst/state and s_fm_i_prev/q_prev and
 * s_wfm_deemph_y1 just above are REUSED as-is, not duplicated here -
 * CMSIS biquad DF1 state is always 4 floats/stage regardless of block
 * size, and the FM discriminator/de-emphasis states are single
 * scalars either way, so none of those needed a WFM-specific twin.
 */
/*
 * ======================================================================
 * LOS DOS CAMINOS COMPARTEN LOS BUFFERS - 10/10/2026
 * ======================================================================
 *
 * Eran ocho arrays: cuatro para WFM a 192 kHz (8.192 bytes) y cuatro para
 * AM/SSB/NFM a 96 kHz (4.096). El comentario de arriba explicaba por que
 * estaban separados -la ruta separada- y era una decision de claridad,
 * no de necesidad: cuesta 4.096 bytes de los 196.608 que tiene la radio.
 *
 * Y NO PUEDEN ESTAR VIVOS A LA VEZ. No es una suposicion:
 *
 *   - cada juego lo usa UNA sola funcion, y nada mas en todo el fichero:
 *     los de WFM solo demod_wfm_process_raw(), los otros solo
 *     demod_am_process_raw(). Comprobado con grep y vigilado en cada
 *     compilacion por tools/via_audio_check.py, que es lo que hace que
 *     esto siga siendo verdad el dia que alguien añada un getter;
 *   - y las dos funciones son EL MISMO GANCHO: main.c pone una o la otra
 *     con sdr_rx_set_block_hook() (ver "PRIMERO ARMAR, DESPUES ENGANCHAR"
 *     en main.c), que es UNA escritura de puntero. La interrupcion llama a
 *     la que haya, nunca a las dos.
 *
 * EL UNICO HUECO, y se cierra solo: si la interrupcion esta a mitad de un
 * bloque cuando main.c cambia el gancho, ese bloque acaba escribiendo en
 * bytes que el otro camino va a usar. Son 256 muestras de audio -5 ms- en
 * un cambio de modo que YA silencia 200 bloques a proposito
 * (WFM_SETTLE_MUTE_BLOCKS). O sea que cae dentro del silencio que ya habia.
 *
 * Medido: 190.991 -> 186.895 bytes de .bss. 4.096 exactos.
 *
 * LO QUE FALTA, Y SE DICE: demod_am.c es el unico fichero grande del arbol
 * que NINGUN banco compila -tiene 37 cabeceras propias- asi que esto no
 * esta probado en marcha, solo comprobado estaticamente. Es la deuda que
 * deja este cambio.
 */
static union {
    struct {
        float32_t i_buf[SDR_RX_BLOCK_SAMPLES_WFM];
        float32_t q_buf[SDR_RX_BLOCK_SAMPLES_WFM];
        float32_t env[SDR_RX_BLOCK_SAMPLES_WFM];
        int16_t   audio_out[SDR_RX_BLOCK_SAMPLES_WFM * 2U];
    } wfm;
    struct {
        /*
         * I y Q A LO ANCHO DEL BLOQUE CRUDO Y NO DEL DIEZMADO - 23/10/2026.
         *
         * Eran SDR_RX_BLOCK_SAMPLES (256) y ahora son 512, que es lo que
         * entrega el DMA cuando la radiofrecuencia va a 192 kHz (ver
         * s_rf_doble y User/semibanda.h). Las muestras crudas viven aqui
         * desde que se desentrelazan hasta que el diezmador de medio
         * banda las deja en 256; de ahi en adelante solo se usan las 256
         * primeras, y `env` y `audio_out` se quedan como estaban porque
         * son de despues.
         *
         * NO CUESTA RAM: la union ya medía lo que mide el juego de la FM
         * ancha, y este sigue por debajo. Lo vigila el aserto de abajo.
         */
        float32_t i_buf[SDR_RX_BLOCK_SAMPLES_WFM];
        float32_t q_buf[SDR_RX_BLOCK_SAMPLES_WFM];
        float32_t env[SDR_RX_BLOCK_SAMPLES];
        /*
         * Y EL AUDIO TAMBIEN AL ANCHO DEL BLOQUE CRUDO - 24/10/2026, y
         * esto es el arreglo de la entrega de ayer.
         *
         * El convertidor de entrada y el de salida cuelgan del MISMO
         * reloj. Poniendo la entrada a 192 kHz, el DAC pide 512 tramas
         * por bloque; el demodulador produce 256, porque detras del
         * diezmador todo va a 96. Con este array a 256 tramas,
         * gd32_i2s_stream_write_half() copiaba 512 de un sitio donde hay
         * 256: media pantalla de audio era memoria de mas alla del final.
         *
         * Ahora el audio vuelve a subir a 192 kHz antes de entregarlo
         * -ver semibanda_interpola()- y esto tiene sitio para las 512.
         */
        int16_t   audio_out[SDR_RX_BLOCK_SAMPLES_WFM * 2U];
    } est;                      /* estrecho: AM, SSB, NFM */
} s_via;

#define s_wfm_i_buf      (s_via.wfm.i_buf)
#define s_wfm_q_buf      (s_via.wfm.q_buf)
#define s_wfm_env        (s_via.wfm.env)
#define s_wfm_audio_out  (s_via.wfm.audio_out)

/* Que el juego de WFM siga siendo el mayor: si algun dia el estrecho
 * creciera por encima, la union crecería y los 4.096 se perderian sin que
 * nadie se entere. */
_Static_assert(sizeof s_via.est <= sizeof s_via.wfm,
               "el camino estrecho se ha hecho mas grande que el de WFM: la union ya no sale gratis");
static float s_wfm_dcb_x1;
static float s_wfm_dcb_y1;
static float s_wfm_agc_peak = WFM_AGC_PEAK_MIN;
static volatile uint32_t s_wfm_last_cycles; /* mirrors demod_am_get_last_cycles() for WFM's own path */

/* Diagnostic-only: logs min/max at 3 checkpoints (raw discriminator
 * output, post-filter-chain pre-AGC, final int16 output) for the
 * first several demod_wfm_process_raw() calls after each WFM entry -
 * added 05/08/2026 to chase the "first WFM entry after boot is
 * silent, second one works" report, once the write_half()/DMA-
 * position theory (gd32_i2s.c) and the PLL-settling-time theory
 * (aic3204_set_rate_power_up()) were BOTH ruled out by real hardware
 * A/B logs - this checks whether the actual DEMODULATED AUDIO differs
 * between a failing and a working entry, to tell an RF/discriminator/
 * AGC problem apart from a TX/DMA problem the other diagnostics
 * didn't catch. Reset by demod_wfm_reset_diag() - see its own comment
 * for why main.c calls it right when switching INTO WFM. */
static uint32_t s_wfm_diag_count;

/*
 * *** 05/08/2026, APAGADO: devuelve siempre 0 ***. Este registro bloque
 * a bloque -valores del discriminador en crudo, despues del filtro, del
 * pico del automatico de ganancia y de la salida, mas el volcado de I/Q
 * en crudo condicionado a s_wfm_diag_count == 1- hizo su trabajo: es lo
 * que identifico como convergia el automatico de ganancia y, por el
 * volcado de I/Q, el fallo de sincronismo de trama del I2S que ya
 * arregla la logica de reintento de rx_lock en main.c.
 *
 * Pero despues los registros de la placa enseñaron que el problema era
 * el propio registro: con el arreglo de rx_lock garantizando una
 * captura limpia, el usuario seguia oyendo el WFM muy distorsionado y a
 * trompicones, y el diagnostico de write_half() de gd32_i2s.c -que
 * tambien se quito, ver su propia historia- enseñaba "LA MISMA MITAD
 * ESCRITA DOS VECES" disparandose en rachas apretadas justo despues de
 * cada uno de los bloques que ESTA funcion registraba. debug_print() y
 * debug_print_dec() salen por un puerto serie lento y bloqueante, y los
 * puntos de control de esta funcion sueltan varios por bloque
 * registrado, de forma sincrona dentro de la cadena de interrupcion de
 * audio, cada 2,67 ms. Apilando bastantes seguidos se come ese
 * presupuesto y desincroniza el propio buffer de ping-pong que se esta
 * reproduciendo, que se oye exactamente como el entrecortado que se
 * estaba persiguiendo. Resumiendo: el instrumento estaba midiendo su
 * propia huella.
 *
 * s_wfm_diag_count sigue incrementandose en quien llama -se deja como
 * contador libre de bloques por si algo lo necesita mas adelante-; lo
 * unico que se ha apagado aqui es la salida por el puerto serie. Si
 * algun dia hay que volver a esta clase de fallo, se cambia el
 * `return 0U;` de abajo por la comprobacion de rango original -esta en
 * el historico- y se interpretan los resultados con esta misma
 * advertencia delante.
 */
static uint8_t wfm_should_log_diag(void)
{
    (void)s_wfm_diag_count;
    return 0U;
}

/*
 * AM/SSB/NFM's own diagnostic counter, added 05/08/2026 after the
 * project owner's report that AM/SSB/NFM can ALSO come back broken
 * (no demodulation at all, very loud noise) specifically right after
 * a WFM session, even though the panadapter's own RF spectrum looks
 * correct at the same moment - pointing at the TX/audio-output side
 * rather than the RX/RF side. WFM's own equivalent diagnostic
 * (wfm_should_log_diag() above) already showed WFM's own AGC/filter
 * chain converging correctly, so this adds the SAME visibility to
 * demod_am_process_raw()'s side of a rate-switch transition. Reset by
 * demod_am_reset_diag() - called from main.c's apply_demod_mode()
 * whenever switching OUT of WFM (into AM/USB/LSB/NFM), mirroring
 * demod_wfm_reset_diag()'s own call on the way in. Sparse logging
 * pattern identical to wfm_should_log_diag() - see its comment - but
 * over a shorter span (100 blocks = ~267ms @ 128 samples/48kHz) since
 * AM/SSB/NFM doesn't have anything like WFM's long settle-mute window
 * to span past.
 */
static uint32_t s_am_diag_count;

/*
 * *** 05/08/2026, DISABLED (always returns 0) *** - same reasoning
 * and same fix as wfm_should_log_diag() above: this logging did its
 * job (confirmed AM/SSB/NFM's own AGC converges correctly across a
 * switch) but real-time UART output from inside the audio ISR chain
 * risks causing the exact choppiness it would be used to diagnose.
 * See wfm_should_log_diag()'s comment for the full story.
 */
__attribute__((noinline))
static uint8_t am_should_log_diag(void)
{
    (void)s_am_diag_count;
    return 0U;
}

/*
 * AM/SSB/NFM's own settle-mute, added 05/08/2026 alongside the
 * s_mode race fix in main.c's apply_demod_mode() - fixing the race
 * (s_mode reading back as WFM/4 for the first 20-30 blocks) turned
 * out not to be the whole story: logs taken AFTER that fix still
 * showed s_agc_peak starting well above its normal steady-state range
 * right after a WFM->AM switch (e.g. 24227, vs a typical 8000-15000
 * once settled) - the SAME "transient poisons the slowly-decaying AGC
 * peak" mechanism WFM_SETTLE_MUTE_BLOCKS already exists to protect
 * against on the way INTO WFM, just never mirrored on the way OUT.
 * Same fix, same reasoning: let s_agc_peak/s_dcb_x1/y1 keep adapting
 * normally to whatever's actually arriving, only force the AUDIBLE
 * OUTPUT to silence for the first AM_SETTLE_MUTE_BLOCKS blocks. 50
 * blocks = ~133ms @ 128 samples/48kHz - shorter than WFM's 200-block
 * window since these logs show AM settling faster (steady-state
 * reached by roughly block 20-30 even without muting), but easy to
 * extend if a future log shows it's still not enough.
 */
#define AM_SETTLE_MUTE_BLOCKS 50U
static uint32_t s_am_mute_remaining;

void demod_am_reset_diag(void)
{
    s_am_diag_count = 0U;
    s_am_mute_remaining = AM_SETTLE_MUTE_BLOCKS;
}

/*
 * EL SILENCIO DE ASENTAMIENTO. Añadido el 05/08/2026 despues de que los
 * registros de la placa enseñaran que el I/Q de radiofrecuencia en
 * crudo que se captura para el panadaptador esta de verdad SATURADO
 * -clavado cerca de +/-32768- durante una ventana corta justo despues
 * de entrar en WFM en vivo, mientras que una entrada posterior -la
 * segunda de la misma sesion- captura I/Q limpio. Es un transitorio que
 * el codec y el DMA se arreglan solos en unas decenas de milesimas, y
 * que este proyecto no ha conseguido quitar del todo a nivel de
 * hardware ni de registros pese a todo lo ya intentado; esa historia
 * esta en los comentarios de aic3204_set_rate_registers() y de
 * sdr_rx_resync_spi().
 *
 * *** EL PRIMER BORRADOR ESTABA MAL, arreglado el 05/08/2026, el mismo
 * dia ***. Se saltaba la cadena ENTERA -discriminador, bloqueador de
 * continua, desenfasis, paso bajo y automatico de ganancia- durante la
 * ventana de silencio, con la teoria de que asi se protegia a
 * s_wfm_agc_peak de envenenarse con el transitorio. Los registros de la
 * placa demostraron que salia el tiro por la culata: saltarse TODO el
 * proceso significa tambien que s_wfm_agc_peak no tiene ocasion de
 * ADAPTARSE durante esa ventana, asi que seguia en su valor de arranque
 * en frio, WFM_AGC_PEAK_MIN, en el instante en que el silencio
 * terminaba. O sea que solo retrasaba exactamente la misma distorsion
 * de subida WFM_SETTLE_MUTE_BLOCKS bloques, en vez de arreglarla. El
 * motivo entero de que una SEGUNDA entrada en WFM suene limpia es que
 * s_wfm_agc_peak llega ya adaptado del final de la primera sesion: o
 * sea que adaptarse durante el rato en que no se oye es exactamente lo
 * que tiene que pasar, no lo que hay que impedir.
 *
 * LA VERSION ARREGLADA: correr la cadena ENTERA con normalidad en cada
 * bloque, para que s_wfm_agc_peak -y el estado del bloqueador de
 * continua, el desenfasis y el paso bajo- sigan adaptandose a lo que de
 * verdad esta llegando. Lo unico que se fuerza a silencio durante la
 * ventana es el ultimisimo paso, lo que se manda a
 * gd32_i2s_stream_write_half(). Para cuando se oye audio de verdad, el
 * automatico ya ha tenido WFM_SETTLE_MUTE_BLOCKS bloques para
 * converger, igual que los habria tenido de todas formas en la segunda
 * entrada.
 *
 * Lo reinicia demod_wfm_reset_diag() junto con el contador de
 * diagnostico, porque los dos tienen que volver a empezar en cada
 * entrada en WFM. Quince bloques son unos 40 ms con 512 muestras a 192
 * kHz: una suposicion de margen seguro, que convendria acortar en
 * cuanto se confirme cuanto dura de verdad el transitorio -el registro
 * de diagnostico que ya hay lo enseñaria, ahora que refleja bloques que
 * SI se estaban adaptando-.
 *
 * *** 05/08/2026: subido de 15 a 200 bloques ***. El PRIMER intento con
 * este numero -15 bloques, unos 40 ms- resulto quedarse cortisimo: un
 * registro posterior enseño el I/Q en crudo del panadaptador todavia
 * clavado y saturado en +/-32768 en la impresion de sdr_tick que sale
 * DESPUES de la ventana de silencio mas los ocho primeros bloques de
 * diagnostico, o sea unos 61 ms en total. Asi que sea lo que sea este
 * transitorio, dura mas de 61 ms, no digamos ya mas de los 40 que se
 * supusieron. Doscientos bloques son unos 520 ms: un margen mucho mas
 * generoso, pensado para quedar con seguridad por detras del
 * transitorio dure lo que dure, a costa de un silencio mas largo antes
 * de que empiece el audio de WFM -aceptable, porque un cambio de modo
 * ya trae algo de silencio de todas formas; ver el comentario de
 * apply_demod_mode() en main.c-. El registro de diagnostico de aqui
 * abajo se reparte ahora por la ventana entera -ver su propio
 * comentario- justamente para que el PROXIMO registro pueda enseñar
 * cuando acaba de verdad el transitorio, en vez de cubrir solo los
 * primeros ocho bloques como hacia antes; con eso, este numero podra
 * bajar a lo que de verdad haga falta.
 */
#define WFM_SETTLE_MUTE_BLOCKS 200U
static uint32_t s_wfm_mute_remaining;

/*
 * EL MISMO OLVIDO, PERO CON UN SILENCIO CORTO - 26/10/2026, revision a
 * fondo de WFM.
 *
 * demod_wfm_reset_diag() arma WFM_SETTLE_MUTE_BLOCKS, que son 200 bloques
 * = 533 ms. Eso esta bien para ENTRAR en el modo, que es cuando el codec
 * cambia de tasa y los filtros arrancan de cero.
 *
 * Pero a esta funcion la llama tambien el escalonado automatico del AGC de
 * radiofrecuencia, y ahi 533 ms son cuatro veces lo que se silencia en los
 * demas modos (AM_SETTLE_MUTE_BLOCKS son 50 bloques = 133 ms). Y en FM
 * ancha es donde mas se dispara, porque al entrar en el modo el firmware
 * pone el PGA al tope y entonces el convertidor recorta con cualquier
 * emisora local: con el automatico encendido salia un ciclo de silencios
 * de medio segundo.
 *
 * Lo que SI hace falta en un escalon de ganancia es volver a medir la
 * fuga de continua, porque la fuga cambia con la ganancia. Asi que se
 * olvida igual y lo unico que se acorta es el silencio.
 */
static void wfm_olvida_continua(void);

/*
 * EL SILENCIO CORTO, A SECAS - 26/10/2026, revision a fondo de WFM.
 *
 * Lo de arriba son DOS cosas pegadas: un silencio corto y un olvido de la
 * continua. El olvido solo tiene sentido si la ganancia ha cambiado. Hay un
 * sitio que necesita el silencio y NO el olvido -una orden de modo
 * redundante estando ya en FM ancha, que suelta el gancho unos bloques para
 * barrer las colas de la cadena- y olvidar alli costaria los 130 ms de
 * volver a converger que mide sim/wfm_calienta.c, a cambio de nada.
 *
 * Y NO ACORTA UN SILENCIO YA ARMADO. Esto lo llama el escalonado del
 * automatico de radiofrecuencia, que ataca cada 50 ms; si justo acabas de
 * entrar en el modo y hay 200 bloques puestos, una asignacion a secas los
 * dejaria en 50 y destaparia el transitorio de entrada que esos 200 estan
 * ahi para tapar. Se queda el mayor de los dos.
 */
#if defined(__arm__)
#define WFMDC_CIERRA()  uint32_t wfmdc_pm_ = __get_PRIMASK(); __disable_irq(); \
                        __asm volatile("" ::: "memory")
#define WFMDC_ABRE()    do { __asm volatile("" ::: "memory"); \
                             __set_PRIMASK(wfmdc_pm_); } while (0)
#else
/* En el simulador todo corre en un hilo: no hay interrupcion contra la que
 * competir, asi que esto no simula la seccion critica, simplemente no hace
 * falta. */
#define WFMDC_CIERRA()  do { } while (0)
#define WFMDC_ABRE()    do { } while (0)
#endif

/*
 * Y CON LA INTERRUPCION CERRADA, POR LO MISMO QUE demod_wfm_dc_escala() -
 * 26/10/2026, duodecima vuelta de la revision a fondo. El razonamiento
 * entero esta delante de esa funcion; aqui va el caso concreto.
 *
 * Esto de abajo es cargar, comparar y guardar, y quien decrementa
 * s_wfm_mute_remaining es demod_wfm_process_raw(), que corre en la
 * interrupcion del DMA. Si la interrupcion cae entre la carga y el
 * guardado, su decremento se pierde... o peor, al reves: la interrupcion
 * carga 1, el bucle principal guarda 50, la interrupcion guarda 0, y el
 * silencio de 133 ms RECIEN ARMADO desaparece. Entonces el escalon de
 * ganancia -o el salto de fase de meter y sacar los dos biquads del filtro
 * de FI, que el discriminador convierte en un pico de frecuencia- sale
 * entero por el altavoz, y ademas envenena el detector de pico del
 * automatico, que es justo lo que esos 133 ms existen para evitar.
 *
 * Y con el gancho PUESTO, que son dos sitios: rf_agc_mute_for_transition()
 * -> demod_wfm_mute_tras_ganancia(), que lo llama el escalonado del
 * automatico de radiofrecuencia cada 50 ms, y menu_tile_ifbw_callback().
 *
 * La ventana son tres instrucciones contra 2,67 ms de bloque, o sea del
 * orden de 1 entre 100.000 por evento: no se va a ver. Se cierra porque el
 * remedio son veinte ciclos y porque este fichero ya tiene la regla escrita
 * y aplicada a dos metros de aqui.
 */
void demod_wfm_mute_corto(void)
{
    WFMDC_CIERRA();
    if ((uint32_t)AM_SETTLE_MUTE_BLOCKS > s_wfm_mute_remaining) {
        s_wfm_mute_remaining = AM_SETTLE_MUTE_BLOCKS;
    }
    WFMDC_ABRE();
}

void demod_wfm_mute_tras_ganancia(void)
{
    s_wfm_diag_count = 0U;
    demod_wfm_mute_corto();
    wfm_olvida_continua();
}

static void wfm_olvida_continua(void)
{
    /*
     * CON LA INTERRUPCION CERRADA, por lo mismo que demod_wfm_mute_corto()
     * y demod_wfm_dc_escala() - 26/10/2026, decimotercera vuelta de la
     * revision a fondo. Era la unica de las cuatro de esta familia que
     * quedaba abierta.
     *
     * Aqui se llega CON EL GANCHO PUESTO: demod_wfm_mute_tras_ganancia()
     * la llama desde el escalonado del automatico de radiofrecuencia, que
     * ataca cada 50 ms. Y de lo que se escribe aqui, dos son contadores que
     * la interrupcion INCREMENTA -s_wfm_dc_n y s_wfm_fuga_vent-, o sea
     * lectura-modificacion-escritura por el otro lado. Si la interrupcion
     * cae entre la carga y el guardado de su "++", el cero que se escribe
     * aqui se pierde: el estimador se queda con alfa = 1/512 -1,4 s- en vez
     * de la media corriente, justo despues de un escalon de ganancia, que
     * es cuando la fuga acaba de cambiar. Son del orden de 900 ms de audio
     * con la continua a medio quitar.
     */
    WFMDC_CIERRA();
    s_wfm_dc_n = 0U;
    s_wfm_dc_i = 0.0f;
    s_wfm_dc_q = 0.0f;
    s_wfm_dc_crudo_i = 0.0f;
    s_wfm_dc_crudo_q = 0.0f;
    /*
     * Y LA BUSQUEDA DE LA FUGA VUELVE A EMPEZAR - 26/10/2026.
     *
     * Aqui se llega cuando la ganancia de entrada ha cambiado, o al entrar
     * en el modo. En los dos casos la fuga de verdad es otra: el valor
     * medido se conserva -lo escala demod_wfm_dc_escala() con el salto de
     * ganancia- pero deja de ser un minimo intocable, y la ventana empieza
     * de cero para que pueda volver a subir si toca.
     */
    s_wfm_fuga_cand = 3.4e38f;
    s_wfm_fuga_vent = 0U;
    s_rf_fuga_n = 0U;
    /*
     * Y EL PICO, que lo escriben LAS DOS cadenas. Al entrar en FM ancha
     * trae el nivel del modo anterior, y es un seguidor con caida lenta:
     * tarda del orden de cinco segundos en bajar al de aqui, con el
     * medidor de S enseñando mientras tanto una emisora que no es esta.
     * Ponerlo a cero no pierde nada, porque el bucle del medidor se queda
     * con el maximo del bloque y en UN bloque -2,67 ms- vuelve a valer lo
     * que vale.
     */
    s_sig_peak = 0.0f;
    WFMDC_ABRE();
}

void demod_wfm_reset_diag(void)
{
    s_wfm_diag_count = 0U;
    s_wfm_mute_remaining = WFM_SETTLE_MUTE_BLOCKS;
    /*
     * Y QUE EL QUITADOR DE CONTINUA VUELVA A CALENTAR DEPRISA - 26/10/2026,
     * revision a fondo de WFM.
     *
     * s_wfm_dc_n es el que hace que los primeros 512 bloques el estimador
     * sea una MEDIA CORRIENTE (alfa = 1/n, la convergencia mas rapida que
     * hay sin sesgo) en vez del seguimiento lento de WFM_DC_ALFA, que son
     * 1,4 s. Lo ponia a cero demod_am_init() y nadie mas, o sea UNA VEZ POR
     * ARRANQUE.
     *
     * Entonces la segunda entrada en FM ancha, y todas las siguientes,
     * convergen con alfa = 1/512: 1,4 s. Y el silencio de entrada dura 200
     * bloques, 533 ms. Quedan unos 900 ms de audio audible con la fuga a
     * medio quitar, en cada entrada en WFM menos la primera - y la fuga
     * cambia, porque al entrar en WFM el firmware pone el PGA al tope.
     *
     * La cadena de AM/banda lateral ya se olvidaba al apagarse el
     * mezclador, con su razon escrita. Esta no tenia el equivalente.
     */
    wfm_olvida_continua();
}

/* Local signed-decimal print helper - main.c has its own
 * debug_print_dec_signed(), but it's static there (not exported via
 * debug_uart.h), so this file needs its own copy for the diagnostics
 * below. Simplest form: print a '-' then the magnitude via the
 * shared debug_print_dec(), which only takes uint32_t. */
static void debug_print_dec_signed_local(const char *label, int32_t val)
{
    if (val < 0) {
        debug_print(label);
        debug_print(" = -");
        debug_print_dec("", (uint32_t)(-val));
    } else {
        debug_print_dec(label, (uint32_t)val);
    }
}

/* SSB decimated-chain instances + state (see the PIPELINE comment
 * above DECIM_COEFFS_96K). CMSIS state sizes:
 *   decimate:    numTaps + blockSize(INPUT, 256) - 1
 *   plain FIR:   numTaps + blockSize(decimated) - 1
 *   interpolate: (numTaps/L) + blockSize(decimated) - 1
 * I and Q each need their own decimator state (same coefficients,
 * independent signals - same pattern as the channel filter pair).
 *
 * *** 01/09/2026: sized to the LARGER of the 96K/48K requirements,
 * not just the 96K one *** - see DEC_BLOCK_SAMPLES_MAX's own comment
 * for why the two rates need genuinely different amounts here this
 * time (unlike every previous Fs move). DECIM_STATE_SIZE_MAX happens
 * to land on the 96K case (more taps there, 96 vs 41, outweighs its
 * smaller decimated block size) - HILBERT_STATE_SIZE_MAX and
 * INTERP_STATE_SIZE_MAX both land on the 48K case instead (same or
 * fewer taps, but a decimated block that's TWICE as big at 48K -
 * DEC_BLOCK_SAMPLES_48K=64 vs DEC_BLOCK_SAMPLES_96K=32 - dominates).
 * Verified by direct computation, not assumed: 96K decim-state=351 vs
 * 48K's 296 (96K wins); 96K hilbert-state=94 vs 48K's 126 (48K wins);
 * 96K interp-state=43 vs 48K's 73 (48K wins).
 */
#define DECIM_STATE_SIZE_MAX (DECIM_COEFFS_96K_TAPS + SDR_RX_BLOCK_SAMPLES - 1U) /* 351 */
#define HILBERT_STATE_SIZE_MAX (HILBERT_COEFFS_TAPS + DEC_BLOCK_SAMPLES_MAX - 1U) /* 126 */
#define INTERP_STATE_SIZE_MAX ((INTERP_COEFFS_48K_TAPS / DECIM_FACTOR_48K) + DEC_BLOCK_SAMPLES_MAX - 1U) /* 73 */
static arm_fir_decimate_instance_f32 s_decim_i_inst;
static arm_fir_decimate_instance_f32 s_decim_q_inst;
static arm_fir_instance_f32          s_hilbert_inst;
static arm_fir_interpolate_instance_f32 s_interp_inst;
/* *** 01/09/2026: mudados a la RAM del nucleo (TCM) ***. Son los
 * buffers de ESTADO de los FIR de CMSIS -diezmado, interpolado y
 * Hilbert-, y el DMA no los toca nunca: solo los leen y escriben
 * arm_fir_decimate_f32(), arm_fir_interpolate_f32() y arm_fir_f32(),
 * que son llamadas normales de CPU desde el codigo de esta misma
 * interrupcion. El por que entero esta en el comentario mas largo
 * sobre el TCM de fft.c: hacia falta soltar RAM principal para
 * ensanchar el panel de la cascada. */
#define TCMRAM_BSS __attribute__((section(".tcmram")))
static float32_t s_decim_i_state[DECIM_STATE_SIZE_MAX] TCMRAM_BSS;
static float32_t s_decim_q_state[DECIM_STATE_SIZE_MAX] TCMRAM_BSS;
static float32_t s_hilbert_state[HILBERT_STATE_SIZE_MAX] TCMRAM_BSS;
static float32_t s_interp_state[INTERP_STATE_SIZE_MAX] TCMRAM_BSS;

/* Decimated-rate (12kHz) working buffers - sized to
 * DEC_BLOCK_SAMPLES_MAX(64, the 48K case) now, not a single fixed
 * DEC_BLOCK_SAMPLES the way every previous Fs move left this - only
 * the first s_dec_block_samples (32 or 64, whichever rate is
 * currently active - see demod_am_set_active_rate()) entries of each
 * are actually used/valid in any given block. */
static float32_t s_i_dec[DEC_BLOCK_SAMPLES_MAX];         /* decimated I */
static float32_t s_q_dec[DEC_BLOCK_SAMPLES_MAX];         /* decimated Q */
static float32_t s_q_hilbert_out[DEC_BLOCK_SAMPLES_MAX]; /* Hilbert(Q), 90deg-shifted, @ 12kHz */
static float32_t s_ssb_dec[DEC_BLOCK_SAMPLES_MAX];       /* combined SSB audio @ 12kHz */

/*
 * --- NR INTEGRATION (Spectral Subtraction, 03/08/2026, revised 04/08/2026) ---
 *
 * AM/USB/LSB, mainly SSB - per the project owner, explicitly NOT
 * WFM/NFM. This decimator/interpolator pair is used for AM ONLY as of
 * 04/08/2026 - USB/LSB instead run NR inline on s_ssb_dec, the SSB
 * chain's OWN already-12kHz buffer (see step 2d's comment in
 * demod_am_process_raw()), which avoids interpolating SSB's audio up
 * to 192kHz only to immediately decimate it back down again just for
 * NR - a wasted round trip that was pushing SSB+NR up against the
 * ISR's cycle budget - the project owner reported SSB with NR already
 * running up against the controller's limit. AM has no
 * equivalent already-decimated buffer (its envelope only ever exists
 * at the full s_env[]), so it still needs this dedicated pair. Same
 * coefficients as the SSB chain above either way (passed by pointer,
 * not duplicated - CMSIS's init functions don't copy the coefficient
 * array), just this is a MONO signal (s_env[], not I/Q), hence its own
 * instances rather than sharing the SSB chain's I/Q pair. This is also
 * what gets nr_ss.c's Nstfft down to 128 instead of the 2048 a naive
 * full-192kHz-rate port would have needed - see nr_ss.c's header
 * comment for the full reasoning.
 *
 * Gated on nr_ss_get_enabled() (a genuine on/off switch, the bottom
 * bar's NR button - see nr_ss_set_enabled()'s comment in nr_ss.h) -
 * skipped ENTIRELY while off, not just a transparent bypass: zero
 * extra ISR cycles spent, for both the AM path here and USB/LSB's
 * inline path in step 2d. */
static arm_fir_decimate_instance_f32    s_nr_decim_inst;
static arm_fir_interpolate_instance_f32 s_nr_interp_inst;
static float32_t s_nr_decim_state[DECIM_STATE_SIZE_MAX] TCMRAM_BSS;
static float32_t s_nr_interp_state[INTERP_STATE_SIZE_MAX] TCMRAM_BSS;
static float32_t s_nr_buf[DEC_BLOCK_SAMPLES_MAX]; /* decimated audio (AM only), in place through nr_ss_process() */

/* nr_ss.h fixes its own block size independently (see its comment on
 * NR_SS_BLOCK_SAMPLES) - previously guaranteed via a compile-time
 * assert that it never silently drifted from demod_am.c's actual
 * decimated rate/block size, instead of failing subtly (wrong-length
 * overlap-add) at runtime.
 *
 * *** 01/09/2026: assert REMOVED, real bug avoided *** - with the
 * 48kHz rate option, DEC_BLOCK_SAMPLES_48K(64) genuinely differs from
 * NR_SS_BLOCK_SAMPLES(32), so a single compile-time equality no longer
 * holds for both rates - and nr_ss.h's own contract is strict about
 * this ("n must equal NR_SS_BLOCK_SAMPLES every call"), so simply
 * passing the (now variable) decimated block size straight through,
 * the way both call sites used to, would have silently fed nr_ss_
 * process() 64 samples at 48kHz when it can only correctly digest 32
 * per call - not a crash, a quiet loss of NR on half the block's
 * audio (and probably wrong-length overlap-add reconstruction on the
 * other half too). Fixed properly: nr_ss_process_chunks() below loops
 * calling nr_ss_process() exactly NR_SS_BLOCK_SAMPLES at a time,
 * however many chunks the active rate's decimated block actually
 * contains - 1 chunk at 96kHz (unchanged behavior), 2 at 48kHz. Both
 * call sites use it now instead of calling nr_ss_process() directly.
 */
static void nr_ss_process_chunks(float32_t *buf, uint32_t n)
{
    uint32_t off;
    for (off = 0U; off + NR_SS_BLOCK_SAMPLES <= n; off += NR_SS_BLOCK_SAMPLES) {
        nr_ss_process(buf + off, NR_SS_BLOCK_SAMPLES);
    }
}

/*
 * rtty_process_chunks() - added 01/09/2026, per the project owner:
 * RTTY decode showed no output at all with the 48kHz rate option
 * selected. Root cause: exactly the same class of bug nr_ss_process_
 * chunks() above already fixed - rtty.h's RTTY_BLOCK_SAMPLES(32) is a
 * fixed contract ("n must equal RTTY_BLOCK_SAMPLES every call"), and
 * rtty_process() itself enforces it at runtime (rtty.c: "if (n !=
 * RTTY_BLOCK_SAMPLES) { return; }") - silently doing NOTHING rather
 * than crashing or reading out of bounds. At 48kHz, s_dec_block_
 * samples is 64, not 32 - every single call was hitting that guard
 * and bailing out immediately, hence "no output at all" rather than
 * degraded/partial output. Same fix as NR: loop calling rtty_process()
 * exactly RTTY_BLOCK_SAMPLES at a time - 1 chunk at 96kHz (unchanged
 * behavior, byte-for-byte the same as before this function existed),
 * 2 at 48kHz. (rtty_scope_feed(), used right alongside this at the
 * same call site, did NOT need this treatment - it already loops
 * against a bounds check rather than requiring an exact n, genuinely
 * tolerant of either 32 or 64 as-is.)
 */
/*
 * Lo mismo que rtty_process_chunks() justo debajo, y por el mismo
 * motivo: cw_process() tiene el mismo contrato estricto de bloque
 * exacto, y si se le da otra cosa no hace nada en vez de decodificar
 * medio bloque. Son dos funciones casi identicas a proposito: cada una
 * respeta el contrato de SU modulo, y el dia que uno cambie de tamano de
 * bloque no se lleva al otro por delante.
 */
static void cw_process_chunks(const float32_t *buf, uint32_t n)
{
    uint32_t off;

    for (off = 0U; off + CW_BLOCK_SAMPLES <= n; off += CW_BLOCK_SAMPLES) {
        cw_process(buf + off, CW_BLOCK_SAMPLES);
    }
}

static void rtty_process_chunks(const float32_t *buf, uint32_t n)
{
    uint32_t off;
    for (off = 0U; off + RTTY_BLOCK_SAMPLES <= n; off += RTTY_BLOCK_SAMPLES) {
        rtty_process(buf + off, RTTY_BLOCK_SAMPLES);
    }
}

/* Delay-matching for decimated I: same technique as before (linear-
 * phase FIR group delay = (numTaps-1)/2, history carried across
 * blocks), just at the 12kHz rate now - so the history is only 31
 * samples of the 32-sample decimated block. */
static float32_t s_i_delay_hist[HILBERT_GROUP_DELAY_DEC];
static float32_t s_i_delayed[HILBERT_GROUP_DELAY_DEC + DEC_BLOCK_SAMPLES_MAX];

/* El modo de demodulacion; ver demod_am.h. Un uint8_t pelado, sin
 * seccion critica: main.c lo escribe desde el bucle principal y la
 * interrupcion lo lee una vez por bloque. Lo peor que puede pasar es que
 * un cambio de modo llegue un bloque tarde, que no se oye y no merece
 * parar la interrupcion. */
static uint8_t s_mode = (uint8_t)CONFIG_START_MODE; /* see config.h - was DEMOD_MODE_WFM - changed
                                    * 05/08/2026: harmless before WFM got its own
                                    * separate 192kHz path (demod_wfm_process_raw()),
                                    * since demod_am_process_raw() used to handle WFM
                                    * too - now that it doesn't, defaulting to WFM here
                                    * while main.c's boot sequence registers
                                    * demod_am_process_raw() as the hook (matching the
                                    * codec/DMA, which always boot at 48kHz - see
                                    * aic3204_phase2_init()) would boot into a genuine
                                    * mismatch: UI shows WFM selected, audio runs
                                    * through the 48kHz AM/SSB/NFM path regardless. If
                                    * WFM as the boot default is wanted back, it needs
                                    * to go through apply_demod_mode() in main.c
                                    * AFTER the normal 48kHz boot sequence completes,
                                    * not just this static initializer - see that
                                    * function's comment for why (it drives a real
                                    * codec/DMA reconfiguration, not just a UI label). */

void demod_am_set_mode(demod_mode_t mode)
{
    s_mode = (uint8_t)mode;
    /* Cada familia recuerda sus dos cortes, asi que cambiar de modo puede
     * cambiar de filtro. Se reconstruye AQUI y no en la interrupcion: ahi
     * costaria un diseño entero -senos, cosenos y divisiones- dentro del
     * camino de audio, y ademas solo hace falta cuando algo cambia. */
    if (demod_am_filtro_familia() != s_fil_fam_puesta) {
        fil_construye(demod_am_filtro_familia());
    }
}

demod_mode_t demod_am_get_mode(void)
{
    return (demod_mode_t)s_mode;
}

/* SAM carrier-frequency-offset state (21/08/2026) - file scope (not a
 * static local inside demod_am_process_raw()'s DEMOD_MODE_SAM branch
 * anymore) specifically so demod_am_get_sam_carrier_hz() below can
 * expose the live reading to main.c's own UI code, for the MS5351 PPM
 * calibration on-screen readout. */
static sam_t s_sam;
static uint8_t s_sam_init_done = 0u;

float32_t demod_am_get_sam_carrier_hz(void)
{
    return s_sam.carrier_hz;
}

/*
 * SI ESE NUMERO SIGNIFICA ALGO - 05/10/2026.
 *
 * El error de PLL se enseñaba siempre, hubiera portadora o no, y un numero
 * en una pantalla se cree. 269 PPM son 7 kHz de error en un cristal de 26
 * MHz: eso no es un cristal desviado, es un lazo que no esta cogido a nada.
 * Esto es lo que permite decirlo en vez de enseñar el numero igual.
 *
 * Ver sam_enganche() para de donde sale. No es un invento de aqui: es la
 * media de cuanto se mueve el detector de fase, que es exactamente la
 * diferencia entre haber enganchado y no.
 */
uint8_t demod_am_sam_enganchado(void)
{
    return sam_enganchado(&s_sam);
}

/*
 * Y hacia donde se ha quedado clavado el lazo, si lo esta. Ver sam_tope()
 * en sam.h: es lo que separa "no hay portadora" de "la hay y no llego", y
 * el signo dice hacia donde hay que girar el mando.
 */
int8_t demod_am_sam_tope(void)
{
    return sam_tope(&s_sam);
}

float32_t demod_am_sam_enganche(void)
{
    return sam_enganche(&s_sam);
}

/* AM/SSB audio filter width - see demod_am_set_audio_bw()'s comment in
 * demod_am.h. Same "plain uint8_t-sized enum, no critical section"
 * reasoning as s_mode above. Default AUDIO_BW_4K0 (the widest of the
 * three - see ALPF_4K0_COEFFS' comment). */
static audio_bw_t s_audio_bw = AUDIO_BW_4K0;

void demod_am_set_audio_bw(audio_bw_t bw)
{
    /*
     * Y SE BARRE EL ESTADO DEL FILTRO QUE ENTRA - 26/10/2026, decimotercera
     * vuelta de la revision a fondo. Es el mismo fallo, y el mismo remedio,
     * que demod_am_set_wfm_ifbw() ya tiene unas lineas mas abajo.
     *
     * En FM ancha este selector elige entre TRES biquads con TRES estados
     * separados (s_wfm_alpf_wide/norm/narrow_state). El que entra arrancaba
     * con las x[n-1..2] e y[n-1..2] de la ultima vez que corrio, que puede
     * ser de otra emisora, de otro nivel y de hace minutos. Y esto era una
     * asignacion a secas.
     *
     * Medido: emisora de 30.000 cuentas con el composite entero en ANCHO,
     * se pasa a NORMAL, la emisora se hace floja (1.500 cuentas, +-3 kHz),
     * cinco segundos, y se vuelve a ANCHO:
     *
     *     NORMAL con la emisora floja   pico  3.064   salto   101
     *     -> primer bloque en ANCHO     pico 18.000   salto 3.478
     *        en regimen                 pico  1.499   salto    55
     *
     * O sea un golpe seco con DOCE VECES el pico de regimen, que es el
     * residuo de la emisora fuerte de hace cinco segundos saliendo por el
     * altavoz. Por el prefiltro de FI, que si barre, las mismas casillas
     * dan 3.057 contra 3.057.
     *
     * Importa ahora mas que nunca porque este ajuste acaba de recuperar sus
     * tres mandos en la duodecima vuelta (la chapa, la celda de Ajustes y
     * el mando enganchado); ver wfm_alpf_khz() en main.c. Antes casi no se
     * podia disparar.
     *
     * Se barren los TRES y no solo el que entra: son 96 bytes, esto se
     * llama cuando lo pide un dedo, y asi el que se queda detras tampoco
     * guarda nada rancio para la proxima.
     */
    if (bw != s_audio_bw) {
        memset(s_wfm_alpf_wide_state,   0, sizeof s_wfm_alpf_wide_state);
        memset(s_wfm_alpf_norm_state,   0, sizeof s_wfm_alpf_norm_state);
        memset(s_wfm_alpf_narrow_state, 0, sizeof s_wfm_alpf_narrow_state);
    }
    s_audio_bw = bw;
}

/* La familia del modo que hay puesto. CW no es una familia: tiene su
 * propio paso banda, que manda sobre esto (ver el paso 3 del proceso). */
uint8_t demod_am_filtro_familia(void)
{
    switch ((demod_mode_t)s_mode) {
    case DEMOD_MODE_AM:  return (uint8_t)FIL_FAM_AM;
    case DEMOD_MODE_SAM: return (uint8_t)FIL_FAM_SAM;
    case DEMOD_MODE_NFM: return (uint8_t)FIL_FAM_NFM;
    default:             return (uint8_t)FIL_FAM_SSB;
    }
}

/*
 * CUAL DE LOS DOS JUEGOS ESTA PUESTO, Y QUIEN LO DECIDE - 10/12/2026.
 *
 * El estado es UN solo array por canal, asi que cambiar de juego es
 * reinicializar: no hay dos que alternar como en fil_construye(). Por eso
 * la decision se toma y se aplica en el MISMO sitio -el principio del
 * bloque, donde no hay nadie filtrando-, igual que la nota de
 * demod_am_chf_ancho() para el de FM estrecha.
 *
 * Y se decide alli, y no al cambiar el mando, porque las tres cosas que
 * mandan cambian por tres puertas distintas -el corte del audio, el modo,
 * y que arranque o pare una emisora horaria- y una de las tres se queda
 * sin avisar el dia menos pensado. Preguntarlo una vez por bloque son dos
 * comparaciones y una llamada; lo que cuesta de verdad -volver a montar
 * el filtro- solo pasa cuando la respuesta cambia.
 */
static uint8_t s_chf_ancho;      /* 1 = el de 12 kHz esta en servicio */

static uint8_t chf_ancho_toca(void)
{
    if (s_mode != (uint8_t)DEMOD_MODE_AM)                  { return 0U; }
    if (dcf77_activo())                                    { return 0U; }
    return (uint8_t)(s_fil_hi[FIL_FAM_AM] > CHF_ANCHO_CORTE_HZ);
}

static void chf_carga(uint8_t es_48k)
{
    const float32_t *c;

    if (s_chf_ancho) { c = es_48k ? CHF_ANCHO_48K_COEFFS : CHF_ANCHO_96K_COEFFS; }
    else             { c = es_48k ? CHF_48K_COEFFS       : CHF_96K_COEFFS; }

    arm_biquad_cascade_df1_init_f32(&s_chf_i_inst, CHF_STAGES, c, s_chf_i_state);
    arm_biquad_cascade_df1_init_f32(&s_chf_q_inst, CHF_STAGES, c, s_chf_q_state);
}

/*
 * Construye el filtro de la familia `fam` en el juego que NO se esta
 * usando y lo pone en servicio. Ver el comentario de s_fil_coef.
 */
static void fil_construye(uint8_t fam)
{
    uint8_t otro = (uint8_t)(s_fil_act ^ 1U);
    float fs = s_active_rate_is_48k ? 48000.0f : 96000.0f;
    float lo, hi;

    if (fam >= (uint8_t)FIL_FAM_N) { return; }

    audiofil_disena((float)s_fil_lo[fam], (float)s_fil_hi[fam], fs,
                    s_fil_coef[otro], &lo, &hi);
    /* Los cortes que de verdad han salido se guardan de vuelta, para que
     * la pantalla enseñe lo que HAY y no lo que se pidio. */
    s_fil_lo[fam] = (uint16_t)(lo + 0.5f);
    s_fil_hi[fam] = (uint16_t)(hi + 0.5f);

    arm_biquad_cascade_df1_init_f32(&s_fil_inst[otro], AUDIOFIL_ETAPAS,
                                    s_fil_coef[otro], s_fil_state[otro]);
    s_fil_act = otro;
    s_fil_fam_puesta = fam;
}

void demod_am_set_filtro(uint8_t fam, uint16_t lo, uint16_t hi)
{
    if (fam >= (uint8_t)FIL_FAM_N) { return; }
    s_fil_lo[fam] = lo;
    s_fil_hi[fam] = hi;
    /* Solo se reconstruye si es la que esta sonando; las demas se
     * construyen solas al cambiar de modo. */
    if (fam == demod_am_filtro_familia()) { fil_construye(fam); }
    else {
        /* Aun asi hay que recortarlo ahora, no cuando se use: si no, la
         * pantalla enseñaria un valor imposible hasta que alguien
         * cambiase de modo. */
        float l, h;
        float fs = s_active_rate_is_48k ? 48000.0f : 96000.0f;
        float tmp[AUDIOFIL_COEFS];
        audiofil_disena((float)lo, (float)hi, fs, tmp, &l, &h);
        s_fil_lo[fam] = (uint16_t)(l + 0.5f);
        s_fil_hi[fam] = (uint16_t)(h + 0.5f);
    }
}

void demod_am_get_filtro(uint8_t fam, uint16_t *lo, uint16_t *hi)
{
    if (fam >= (uint8_t)FIL_FAM_N) { return; }
    if (lo) { *lo = s_fil_lo[fam]; }
    if (hi) { *hi = s_fil_hi[fam]; }
}

audio_bw_t demod_am_get_audio_bw(void)
{
    return s_audio_bw;
}

/* WFM pre-discriminator channel filter selector - see WFM_IFBW_NARROW_
 * COEFFS' comment above for what this actually does (filters the raw
 * I/Q ahead of fm_discriminate(), NOT the demodulated audio - that's
 * s_audio_bw/WFM_ALPF_*, a completely separate control). Same "plain
 * uint8_t-sized enum, no critical section" reasoning as s_mode/
 * s_audio_bw. Default WFM_IFBW_WIDE (no filter) - matches this
 * project's usual "the new control's default is the old, already-
 * validated behavior" rule (see agc_profile_cycle()'s MANUAL note,
 * the ATT tile's comment, etc.) - nobody who never touches this tile
 * gets a different signal path than before 01/09/2026. */
static wfm_ifbw_t s_wfm_ifbw = WFM_IFBW_WIDE;

/*
 * LA BANDA DE SAM: las dos, solo la de arriba o solo la de abajo.
 *
 * Por omision AMBAS, que es lo que SAM ha hecho siempre: un ajuste nuevo
 * no puede cambiarle el sonido a nadie que no lo toque.
 *
 * Es un AJUSTE y no dos modos nuevos, y eso es deliberado. Meter modos
 * obliga a tocar la tabla de modos, las chapas, las familias de filtro y
 * las listas de panel - que es la trampa de "una lista escrita a mano en
 * N sitios" con la que este fichero y main.c llevan tropezando todo el
 * proyecto (cuatro veces en un solo dia, el 02/10). El precedente bueno
 * es el ancho de canal de WFM, aqui arriba: un ajuste del modo.
 */
static uint8_t s_sam_banda = (uint8_t)SAM_BANDA_AMBAS;

/*
 * CUANTO DE LO QUE SUENA ES DEMODULACION SINCRONA Y CUANTO ENVOLVENTE.
 * 1 = sincrona del todo, 0 = AM de toda la vida. Ver el comentario largo
 * en la rama de SAM de demod_am_process_raw().
 */
static float32_t s_sam_mezcla;


void demod_am_set_sam_banda(sam_banda_t b)
{
    s_sam_banda = (uint8_t)b;
}

sam_banda_t demod_am_get_sam_banda(void)
{
    return (sam_banda_t)s_sam_banda;
}

/*
 * QUE LADO DE LA PORTADORA SE ESTA OYENDO - 15/10/2026.
 *
 * Y era cierto. La banda sombreada del espectro se decidia con una cadena
 * de if sobre el MODO, escrita en main.c cuando SAM solo tenia una forma:
 *
 *     if (modo == USB)  ... a la derecha
 *     else if (modo == LSB) ... a la izquierda
 *     else  ...  simetrica        <- "AM y SAM: doble banda lateral"
 *
 * SAM-U y SAM-L son un AJUSTE de SAM, no modos propios (ver s_sam_banda
 * aqui arriba y por que se hizo asi), asi que los dos caian en ese `else`
 * y se pintaban a dos bandas mientras la radio demodulaba una. Es
 * exactamente el mismo fallo que ya se arreglo cuatro comentarios mas
 * arriba con el ancho del filtro: la pantalla enseñando una cosa y la
 * radio haciendo otra. Quien mira la banda sombreada para saber que esta
 * oyendo, se la cree.
 *
 * LA REGLA VIVE AQUI Y NO EN main.c, y eso es la mitad del arreglo. En
 * main.c no hay banco que la mire -el simulador no enlaza main.c- y por
 * eso el fallo ha durado desde que existen SAM-U y SAM-L. Aqui se compila
 * en sim/demodtest.c y se mide.
 *
 * Devuelve +1 si solo se oye por encima de la portadora, -1 si solo por
 * debajo, y 0 si las dos.
 */
int8_t demod_am_banda_lado(void)
{
    switch (s_mode) {
    case DEMOD_MODE_USB: return  1;
    case DEMOD_MODE_LSB: return -1;
    case DEMOD_MODE_SAM:
        if (s_sam_banda == (uint8_t)SAM_BANDA_USB) { return  1; }
        if (s_sam_banda == (uint8_t)SAM_BANDA_LSB) { return -1; }
        return 0;
    default:             return 0;   /* AM, NFM, WFM: simetricos */
    }
}

/*
 * EL MARGEN DE ENGANCHE - 12/10/2026. Ver sam.h y demod_am.h.
 *
 * `volatile` y una segunda copia con lo ULTIMO APLICADO: esto lo escribe la
 * pantalla y lo lee la interrupcion, y quien tiene que tocar el sam_t es la
 * interrupcion, no la pantalla. Un uint16_t se escribe de una pieza en este
 * Cortex-M4, asi que no hace falta nada mas que las dos variables.
 */
const uint16_t k_sam_margen_hz[SAM_MARGEN_OPCIONES] = { 100U, 250U, 500U, 4000U };

static volatile uint16_t s_sam_margen_hz = SAM_MARGEN_DEF_HZ;
static uint16_t s_sam_margen_puesto;     /* el ultimo que ha visto el lazo */

void demod_am_sam_margen_set(uint16_t hz)
{
    uint8_t i;
    /* Solo uno de los cuatro: lo que llegue de un CONFIG.CSV editado a mano
     * no puede meter un margen de 50 kHz. */
    for (i = 0U; i < (uint8_t)SAM_MARGEN_OPCIONES; i++) {
        if (hz == k_sam_margen_hz[i]) { s_sam_margen_hz = hz; return; }
    }
    s_sam_margen_hz = (uint16_t)SAM_MARGEN_DEF_HZ;
}

uint16_t demod_am_sam_margen_get(void)
{
    return s_sam_margen_hz;
}

uint8_t demod_am_sam_margen_idx(void)
{
    uint8_t i;
    for (i = 0U; i < (uint8_t)SAM_MARGEN_OPCIONES; i++) {
        if (s_sam_margen_hz <= k_sam_margen_hz[i]) { return i; }
    }
    return (uint8_t)(SAM_MARGEN_OPCIONES - 1U);
}

/*
 * Y CON EL ESTADO DEL FILTRO BARRIDO - 26/10/2026, segunda vuelta de la
 * revision a fondo de FM ancha.
 *
 * s_wfm_ifbw_i_state/q_state se ponian a cero UNA sola vez, en
 * demod_am_init(). No los tocaba el cambio de modo, ni el de tasa, ni
 * cadena_olvida(). Asi que al volver a ESTRECHO el biquad arrancaba con
 * x[n-1..2] e y[n-1..2] de la ultima vez que estuvo en estrecho -otra
 * emisora, otra ganancia de entrada, a lo mejor de hace diez minutos-.
 *
 * Y aqui pesa mas que en el filtro de audio, porque esto va sobre la I/Q
 * ANTES del discriminador: lo que sale de un estado rancio no es un
 * escalon de amplitud, es un salto de FASE, y el discriminador lo
 * convierte en un pico de frecuencia instantanea.
 *
 * Son 32 bytes de memset. Lo llama un dedo, no la interrupcion.
 */
void demod_am_set_wfm_ifbw(wfm_ifbw_t bw)
{
    if (bw != s_wfm_ifbw) {
        memset(s_wfm_ifbw_i_state, 0, sizeof s_wfm_ifbw_i_state);
        memset(s_wfm_ifbw_q_state, 0, sizeof s_wfm_ifbw_q_state);
    }
    s_wfm_ifbw = bw;
}

wfm_ifbw_t demod_am_get_wfm_ifbw(void)
{
    return s_wfm_ifbw;
}

/*
 * s_agc_profile/s_agc_release: same "plain aligned variable, no
 * critical section" reasoning as s_mode above - main.c writes,
 * the ISR reads once per block. s_agc_release is the ALREADY-RESOLVED
 * coefficient (not re-switched on s_agc_profile every block) so the
 * hot loop in demod_am_process_raw() is just "peak *= s_agc_release",
 * same cost as before profiles existed - the switch only happens here,
 * in demod_am_set_agc_profile(), on the rare event of the user
 * actually changing it.
 */
/*
 * s_active_rate_is_48k: which of the two AM/USB/LSB/NFM coefficient
 * sets (96kHz default, or 48kHz) is currently configured on every
 * rate-dependent CMSIS instance in this file - see demod_am_set_
 * active_rate()'s comment (declared further down, near the CMSIS
 * instances it actually reconfigures) for the full mechanism. Declared
 * here, ahead of that function, because demod_am_set_agc_profile()
 * right below also needs to consult it (AGC release coefficients are
 * rate-dependent too, independent of which CMSIS filter instances are
 * active).
 */
/* Definicion (la declaracion esta arriba, junto al filtro de dos cortes). */
static uint8_t s_active_rate_is_48k = 0U;

/*
 * LA RADIOFRECUENCIA AL DOBLE - 23/10/2026, pedido por el usuario: ver el
 * doble de espectro.
 *
 * Con esto a 1 el bloque que entra son 512 muestras a 192 kHz en vez de
 * 256 a 96. Lo que cambia AQUI DENTRO es poco a proposito: se
 * desentrelaza el doble, el quitapulsos ve el doble -mejor para el, un
 * pulso dura mas muestras- y justo despues el diezmador de medio banda
 * (User/semibanda.h) lo deja en 256 a 96 kHz. De la bajada en frecuencia
 * en adelante NADA se entera: mismas constantes, mismos filtros, misma
 * cadena diezmada, mismos decodificadores.
 *
 * Y por eso s_active_rate_is_48k sigue valiendo 0 con esto puesto: la
 * tasa que ve esta cadena son 96 kHz, los de siempre. Las dos variables
 * dicen cosas distintas -una, a que velocidad entra; la otra, a que
 * velocidad trabaja- y confundirlas seria volver a tener una sola tasa.
 */
static uint8_t s_rf_doble = 0U;

/*
 * Rediseña el filtro de CW centrado en `centre_hz`. Se llama al cambiar
 * el tono, al cambiar de frecuencia de muestreo y al arrancar.
 *
 * Las dos secciones son identicas: en cascada dan un paso banda de
 * cuarto orden. Ojo con el convenio de CMSIS, que espera a1 y a2 con el
 * SIGNO CAMBIADO respecto a la formula habitual - es el mismo convenio
 * que siguen las tablas de coeficientes de arriba.
 */
/*
 * Monta el filtro de CW: un paso banda centrado en el tono, del ancho
 * pedido, en ALPF_CW_STAGES etapas iguales.
 *
 * LA Q SALE DE UNA MEDIDA, NO DE UNA FORMULA DE LIBRO. La Q de UNA etapa no
 * es f0/ancho cuando hay varias en serie: cada una estrecha a la siguiente.
 * sim/cwbw.c calcula la respuesta exacta de la cascada y busca la Q que da
 * el ancho pedido; el resultado es que
 *
 *     Q = 0,434 * f0 / ancho
 *
 * con cuatro etapas, y esa constante sale igual (0,4339 a 0,4347) para
 * anchos de 150 a 1000 Hz y tonos de 400 a 1000 Hz. Por eso aqui hay una
 * multiplicacion y no una tabla. Si algun dia se cambia ALPF_CW_STAGES hay
 * que volver a medirla: para dos etapas valia 0,643.
 */
#define ALPF_CW_Q_K 0.434f

static void alpf_cw_build(void)
{
    float fs = s_active_rate_is_48k ? 48000.0f : 96000.0f;
    float Q  = ALPF_CW_Q_K * (s_alpf_cw_hz / s_alpf_cw_bw);
    float w0, alpha, a0, b0n, a1n, a2n;
    uint32_t k;
    /* El juego que NO esta sonando - revision a fondo del 08/10/2026, ver
     * el comentario de s_alpf_cw_coeffs. Antes se escribia encima del que
     * usaba la interrupcion y una cascada a medio cambiar es inestable. */
    uint8_t otro = (uint8_t)(s_alpf_cw_act ^ 1U);

    if (Q < 0.20f)  { Q = 0.20f; }
    if (Q > 20.0f)  { Q = 20.0f; }

    w0    = 2.0f * 3.14159265358979f * (s_alpf_cw_hz / fs);
    alpha = sinf(w0) / (2.0f * Q);
    a0    = 1.0f + alpha;
    b0n   =  alpha / a0;
    a1n   =  (2.0f * cosf(w0)) / a0;   /* signo ya cambiado, convenio CMSIS */
    a2n   = -(1.0f - alpha) / a0;

    for (k = 0U; k < ALPF_CW_STAGES; k++) {
        s_alpf_cw_coeffs[otro][k * 5U + 0U] =  b0n;
        s_alpf_cw_coeffs[otro][k * 5U + 1U] =  0.0f;
        s_alpf_cw_coeffs[otro][k * 5U + 2U] = -b0n;
        s_alpf_cw_coeffs[otro][k * 5U + 3U] =  a1n;
        s_alpf_cw_coeffs[otro][k * 5U + 4U] =  a2n;
    }
    arm_biquad_cascade_df1_init_f32(&s_alpf_cw_inst[otro], ALPF_CW_STAGES,
                                    s_alpf_cw_coeffs[otro], s_alpf_cw_state[otro]);
    /* Y SOLO AHORA se pone en servicio: una escritura de una palabra, con
     * el juego nuevo ya entero. Igual que fil_construye(). */
    s_alpf_cw_act = otro;
}

void demod_am_set_cw_filter_hz(float centre_hz)
{
    if (centre_hz < 200.0f)  { centre_hz = 200.0f; }
    if (centre_hz > 2000.0f) { centre_hz = 2000.0f; }
    s_alpf_cw_hz = centre_hz;
    alpf_cw_build();
}

/*
 * Ancho a -3 dB. Los tres que ofrece la radio son 1000, 500 y 250 Hz; el
 * limite de abajo no es un capricho: por debajo de unos 150 Hz el filtro
 * empieza a alargar los puntos y el decodificador lo nota antes que el oido.
 */
void demod_am_set_cw_bw_hz(float bw_hz)
{
    if (bw_hz < 150.0f)  { bw_hz = 150.0f; }
    if (bw_hz > 2000.0f) { bw_hz = 2000.0f; }
    s_alpf_cw_bw = bw_hz;
    alpf_cw_build();
}

float demod_am_get_cw_bw_hz(void) { return s_alpf_cw_bw; }

float demod_am_get_cw_filter_hz(void) { return s_alpf_cw_hz; }


static agc_profile_t s_agc_profile = AGC_PROFILE_MEDIUM;
static float s_agc_release = AGC_RELEASE_MEDIUM_96K;
/* El coeficiente de soltada ya resuelto, PROPIO del WFM, con los valores
 * de 192 kHz de WFM_AGC_RELEASE_*. Añadido el 05/08/2026 junto con
 * demod_wfm_process_raw(). Va de la mano de s_agc_release de arriba y
 * sale de la MISMA eleccion de perfil -un solo ajuste de perfil del
 * automatico de ganancia, del que se resuelven dos numeros, uno para
 * cada velocidad de muestreo- y no de un segundo ajuste independiente:
 * el operador elige "como de rapido reacciona el automatico", no "como
 * de rapido reacciona en cada modo". */
static float s_wfm_agc_release = WFM_AGC_RELEASE_MEDIUM;

void demod_am_set_agc_profile(agc_profile_t profile)
{
    s_agc_profile = profile;
    switch (profile) {
    case AGC_PROFILE_SLOW:
        s_agc_release = s_active_rate_is_48k ? AGC_RELEASE_SLOW_48K : AGC_RELEASE_SLOW_96K;
        s_wfm_agc_release = WFM_AGC_RELEASE_SLOW;
        break;
    case AGC_PROFILE_FAST:
        s_agc_release = s_active_rate_is_48k ? AGC_RELEASE_FAST_48K : AGC_RELEASE_FAST_96K;
        s_wfm_agc_release = WFM_AGC_RELEASE_FAST;
        break;
    case AGC_PROFILE_MANUAL: break; /* unused in MANUAL - see the AGC loop */
    case AGC_PROFILE_MEDIUM:
    default:
        s_agc_release = s_active_rate_is_48k ? AGC_RELEASE_MEDIUM_48K : AGC_RELEASE_MEDIUM_96K;
        s_wfm_agc_release = WFM_AGC_RELEASE_MEDIUM;
        break;
    }
}

agc_profile_t demod_am_get_agc_profile(void)
{
    return s_agc_profile;
}

/*
 * El estado del silenciador (AM y NFM), con el mismo razonamiento de
 * "variables peladas y alineadas, sin seccion critica" que s_mode y
 * s_agc_profile de arriba. demod_am_process_raw() LEE s_squelch_open en
 * cada bloque -para decidir si callar s_env[]- y tambien lo ESCRIBE,
 * porque ahi es donde se toma la decision de la histeresis. main.c no lo
 * toca nunca directamente: como mucho lo lee por el accesor para un
 * indicador en pantalla, si lo quiere.
 */
static float s_squelch_threshold_db = 0.0f; /* effectively OFF - see demod_am.h */
static float s_squelch_level_db = -100.0f;
static uint8_t s_squelch_open = 1U; /* start OPEN - matches "OFF by default" above */
/*
 * El suelo de ruido del canal que el silenciador va midiendo, en la misma
 * media de |I+jQ| en cuentas que la metrica -LINEAL, no en dB: la correccion
 * es una multiplicacion antes del logaritmo, ver el bloque de
 * SQL_SUELO_REF_MAG-. Arranca EN la referencia, o sea sin correccion, que es
 * el arranque seguro: mientras no haya visto el canal vacio ni una vez, el
 * silenciador se porta exactamente como se portaba antes de todo esto.
 *
 * s_sql_forma es la razon (media|z|)^2 / media(|z|^2) suavizada, que es
 * quien decide si el bloque es ruido -y entonces el suelo aprende- o señal
 * -y entonces el suelo se congela-. Arranca en 1,0, que es "esto no es
 * ruido": tambien el lado seguro, porque hasta que la media exponencial no
 * se asienta no se aprende nada.
 *
 * s_sql_ref_db son los dB que lee el suelo YA corregido, que por
 * construccion es siempre la referencia. Es constante y lo calcula
 * demod_am_init() con el unico logaritmo que hace falta, para que
 * SQL_SUELO_REF_MAG viva en UN SOLO SITIO y no haya dos numeros que un dia
 * digan cosas distintas -el fallo que ya costo un barrido parado, ver
 * SQUELCH_DB_FLOOR en main.c-.
 */
static float s_sql_suelo  = SQL_SUELO_REF_MAG;
static float s_sql_forma  = 1.0f;
static float s_sql_ref_db;

void demod_am_set_squelch_db(float threshold_db)
{
    s_squelch_threshold_db = threshold_db;
}

float demod_am_get_squelch_db(void)
{
    return s_squelch_threshold_db;
}

float demod_am_get_squelch_level_db(void)
{
    return s_squelch_level_db;
}

/*
 * EL SUELO DE RUIDO MEDIDO Y LA FORMA DEL CANAL, QUE SON LOS DOS APARATOS
 * DE MEDIDA DE LAS DOS CONSTANTES QUE HAY QUE AJUSTAR - 07/12/2026.
 *
 * No los usa la radio para nada: estan para poder MEDIR en la placa lo que
 * aqui se razona, igual que demod_am_get_squelch_level_db() existe para
 * poder poner el umbral con criterio. El suelo va en los mismos dB que la
 * lectura de nivel -mismo logaritmo, mismo "+1"- para que los dos numeros
 * se puedan restar de cabeza. Ver el bloque de SQL_SUELO_REF_MAG.
 */
float demod_am_get_sql_suelo_db(void)
{
    return 20.0f * log10f(s_sql_suelo + 1.0f);
}

float demod_am_get_sql_forma(void)
{
    return s_sql_forma;
}

uint8_t demod_am_get_squelch_open(void)
{
    return s_squelch_open;
}

/*
 * EL INSTRUMENTO QUE MIDE LO QUE TARDA LA INTERRUPCION. Del 30/07/2026,
 * añadido despues de un informe de que el sistema entero se colgaba al
 * pasar a USB o LSB; ver el comentario sobre el numero de tomas que hay
 * encima de HILBERT_COEFFS. Es barato a proposito: dos lecturas del
 * CYCCNT del DWT y una resta por bloque, y aqui no se toca el puerto
 * serie. debug_print() escribe caracter a caracter por un puerto serie
 * bloqueante y por sondeo -ver debug_uart.c-, y llamarlo desde esta
 * interrupcion, que va con prioridad 6 en el NVIC, se comeria un trozo
 * del presupuesto de 2,67 ms de cada bloque cada vez que saltara: el
 * instrumento pasaria a ser parte del problema en vez de diagnosticarlo.
 * En su lugar, el bucle principal de main.c lee
 * demod_am_get_last_cycles() de vez en cuando e imprime ALLI, donde un
 * puerto serie bloqueante sale barato porque no hay nada mas con prisa a
 * ese nivel de prioridad. Hace falta que el CYCCNT del DWT ya este
 * corriendo: main.c lo enciende una sola vez, antes de la primera
 * llamada a esta interrupcion, en la inicializacion de
 * sdr_spectrum_waterfall_tick(). */
static volatile uint32_t s_last_cycles = 0U;

uint32_t demod_am_get_last_cycles(void)
{
    return s_last_cycles;
}

/*
 * El lector de tiempos de la interrupcion, PROPIO del WFM (05/08/2026).
 * Es el espejo exacto de demod_am_get_last_cycles(), con el mismo
 * razonamiento: capturar barato el CYCCNT del DWT dentro de la
 * interrupcion y leerlo e imprimirlo desde el bucle principal de main.c,
 * donde un puerto serie bloqueante se puede pagar. s_wfm_last_cycles ya
 * se capturaba en cada bloque dentro de demod_wfm_process_raw(), pero
 * hasta ahora NO tenia lector publico, asi que la comprobacion periodica
 * de tiempos de main.c -que llamaba siempre a
 * demod_am_get_last_cycles(), sin condiciones, incluso con el WFM
 * activo- no tenia forma de sacarlo: el presupuesto de tiempo real del
 * WFM no se habia comprobado nunca de verdad. Ver en el bucle principal
 * de main.c el arreglo correspondiente, que por fin lee esto. */
uint32_t demod_wfm_get_last_cycles(void)
{
    return s_wfm_last_cycles;
}

/*
 * Resta que no da la vuelta - 02/10/2026.
 *
 * Las cuatro etapas del desglose se calculan restando: "lo que llevo menos
 * lo que ya conte". Con la cuenta bien hecha eso nunca es negativo, pero
 * son uint32_t, asi que SI la cuenta se tuerce el resultado no es un
 * numero pequeño ni cero: son cuatro mil millones de ciclos, que en la
 * pantalla salen como el tope. O sea que un error de un par de ciclos y un
 * error de bulto se ven exactamente igual, y los dos se ven enormes.
 *
 * Saturando a cero, un descuadre sale como una etapa a cero y entonces las
 * cinco NO suman el total de la fila de arriba. Esa suma es la
 * comprobacion, y asi se puede hacer de un vistazo en la radio.
 */
static uint32_t resta0(uint32_t a, uint32_t b)
{
    return (a > b) ? (a - b) : 0U;
}

/* El reparto por etapas; ver el comentario de
 * demod_am_get_last_cycles_breakdown() en demod_am.h. Son palabras
 * volatile de 32 bits peladas, con el mismo razonamiento de "no merece
 * una seccion critica" que s_mode: lo peor que puede pasar es que el
 * bucle principal lea una etapa del bloque actual y otra del anterior, y
 * para una lectura de diagnostico eso da igual. */
static volatile uint32_t s_last_cycles_frontend = 0U;
static volatile uint32_t s_last_cycles_extract  = 0U;
static volatile uint32_t s_last_cycles_audio    = 0U;
static volatile uint32_t s_last_cycles_nr       = 0U;
static volatile uint32_t s_last_cycles_agc_out  = 0U;

demod_am_cycles_breakdown_t demod_am_get_last_cycles_breakdown(void)
{
    demod_am_cycles_breakdown_t b;
    b.frontend = s_last_cycles_frontend;
    b.extract  = s_last_cycles_extract;
    b.audio    = s_last_cycles_audio;
    b.nr       = s_last_cycles_nr;
    b.agc_out  = s_last_cycles_agc_out;
    return b;
}


/* DC blocker + AGC state (scalar stages, unchanged from before). */
static float s_dcb_x1, s_dcb_y1;
static float s_agc_peak;

/* La fuerza de señal para el medidor de S de la interfaz. Añadida el
 * 05/09/2026, sustituyendo al apaño de "reaprovechar s_agc_peak"; el por
 * que entero esta en el bloque de comentario que hay justo encima de
 * donde se actualiza, dentro de demod_am_process_raw(). En resumen:
 * s_agc_peak es el pico de s_env[] DESPUES de que el bloqueador de
 * continua se haya llevado ya el nivel de portadora -el paso 2, el que
 * "quita el nivel de portadora en AM"-, asi que lo que seguia era la
 * energia de AUDIO y de modulacion que quedaba, no la señal de
 * radiofrecuencia. Una portadora fuerte y quieta, con poca modulacion,
 * leia BAJO ahi -no queda nada cuando se va la continua- mientras que el
 * ruido de banda, que si tiene contenido alterno de sobra, leia parecido
 * o mas. O sea que el medidor parecia estar siguiendo al suelo de ruido
 * en vez de a la señal sintonizada, que es exactamente lo que estaba
 * haciendo.
 *
 * s_sig_peak lo arregla siguiendo el pico del modulo |I+jQ| EN CRUDO de
 * s_i_buf y s_q_buf: la señal compleja ya bajada en frecuencia y
 * filtrada de canal, ANTES de que el bloqueador de continua toque nada.
 * Es el mismo punto de la cadena del que ya lee la medida de nivel de
 * radiofrecuencia del silenciador de AM y NFM, solo que por pico en vez
 * de por media; ver el comentario del bloque del silenciador. Asi
 * responde al nivel real de radiofrecuencia pase lo que pase con la
 * modulacion, igual que un medidor de S de verdad. Los tiempos son los
 * mismos que antes -ataque instantaneo y s_agc_release para la soltada,
 * unos 180 ms en MEDIO, que es lo que dice el selector de perfil-, solo
 * que tomados del punto correcto. Se actualiza en todos los modos que
 * pasan por demod_am_process_raw(): AM, USB, LSB y NFM. El WFM tiene su
 * propio camino de medidor (s_wfm_agc_peak), al que esto no toca. Va en
 * unidades de fondo de escala tipo entero de 16 bits, igual que antes; la
 * interfaz lo pasa a dB o a unidades S ella misma, FUERA de la
 * interrupcion.
 *
 * *** 22/09/2026: WFM TAMBIEN lo escribe *** - demod_wfm_process_raw()
 * rellena este mismo pico desde su propia I/Q filtrada de canal, en el mismo
 * punto de la cadena y con las mismas unidades. Hasta entonces WFM no lo
 * tocaba y el medidor marcaba S0 permanentemente. Ver el bloque S-METER EN
 * WFM en esa funcion. */
static float s_sig_peak;

float demod_am_get_signal_peak(void)
{
    return s_sig_peak;
}

/*
 * La deteccion de recorte en la entrada de radiofrecuencia; el por que
 * entero esta en el comentario de su lector en demod_am.h.
 * s_rf_clip_flag solo se PONE desde dentro de una interrupcion
 * -rf_clip_scan(), a la que llaman tanto demod_am_process_raw() como
 * demod_wfm_process_raw()- y solo se BORRA desde el bucle principal, en
 * el lector de aqui abajo. Es una bandera de un solo sentido, no un
 * contador, asi que no hay riesgo de perder una actualizacion que
 * merezca mas proteccion.
 *
 * El razonamiento del umbral y la cuenta: RF_CLIP_THRESHOLD (32000) cae
 * cerca del fondo de escala real del convertidor (+/-32768) sin exigir
 * el valor clavado del tope. Una onda recortada de verdad se queda plana
 * en el tope, o muy cerca, durante VARIAS muestras seguidas, no una
 * sola. Exigir RF_CLIP_MIN_COUNT (3) muestras por encima de ese umbral
 * dentro del mismo bloque -de entre 256 y 512- descarta un unico pico
 * legitimo cerca del fondo de escala, porque una señal fuerte que NO
 * esta recortando puede perfectamente tocar valores altos en una
 * muestra, y aun asi caza el recorte de verdad rapido: una entrada
 * genuinamente saturada tendra MUCHAS mas de tres muestras pegadas al
 * tope por bloque. O sea que este umbral peca de dispararse facil antes
 * que de no ver un recorte real.
 */
#define RF_CLIP_THRESHOLD  CONFIG_RF_CLIP_THRESHOLD /* see config.h */
#define RF_CLIP_MIN_COUNT  CONFIG_RF_CLIP_MIN_COUNT /* see config.h */
static volatile uint8_t s_rf_clip_flag = 0U;

/* La suma de |I+jQ| del bloque, que en NFM necesita el silenciador. La deja
 * hecha el bucle del medidor de señal, que ya calcula I²+Q² para cada
 * muestra. Ver su comentario. */
static float s_sq_sum_mag;
/* Y la suma de I²+Q² del MISMO bloque, que es el otro momento que hace falta
 * para la razon de forma del silenciador -ver el bloque de SQL_SUELO_REF_MAG-.
 * Esta la deja hecha el mismo bucle y no cuesta ninguna raiz: m2 ya esta
 * calculado, es una suma mas por muestra. En AM tambien, porque alli la
 * media de |z| sale de s_env[] pero la de I²+Q² no la tiene nadie. */
static float s_sq_sum_m2;
/*
 * LA POTENCIA DEL CANAL, EN dB - 26/10/2026, para el barrido de memorias.
 *
 * Existe en TODOS los modos que pasan por el mezclador -AM, banda lateral,
 * CW y FM estrecha-, que es lo que la distingue de la metrica del
 * silenciador: esa solo se calcula en AM y en FM estrecha. Ver donde se
 * acumula, en el bucle del medidor de señal.
 *
 * El suavizado es el mismo de aquella: 0,9 por bloque a 375 bloques por
 * segundo son unos 24 ms de constante de tiempo, o sea rapido para un
 * barrido que mira un segundo y lento para que un bloque suelto no mande.
 */
#define NIVEL_ALPHA  0.9f
static float   s_nivel_db;
/*
 * *** Y SOLO SE MIDE MIENTRAS EL BARRIDO ESTA ANDANDO - 26/10/2026. ***
 *
 * Lo vio el usuario en la radio: con una señal de STANAG enganchada se
 * ralentizaba todo. Y era esto. La medida de abajo son 256 multiplicaciones
 * y sumas mas un log10f por bloque, 375 bloques por segundo -unas 96.000
 * multiplicaciones y 375 logaritmos cada segundo-, y estaba corriendo
 * SIEMPRE, en todos los modos, barriendo o sin barrer.
 *
 * Por si sola no es mucha cuenta. El problema es DONDE cae: los
 * decodificadores pesados -STANAG el primero, y solo cuando de verdad
 * esta enganchado a una señal, que es cuando el usuario lo noto- van ya
 * justos dentro del mismo bloque, asi que lo que sobra no se reparte: se
 * come el margen que les quedaba y empiezan a llegar tarde.
 *
 * Y no hacia ninguna falta: esto solo lo lee el barrido de memorias, que
 * mira un segundo cada 1,25 s y el resto del tiempo no existe. Asi que se
 * enciende al arrancar el barrido y se apaga al pararlo -ver
 * mem_scan_conmuta() y mem_scan_para() en main.c-, y fuera de ahi no
 * cuesta ni una instruccion mas que la comprobacion de la bandera.
 */
static uint8_t s_nivel_on;

void demod_am_set_nivel_medir(uint8_t on)
{
    if (on && !s_nivel_on) {
        /* Se arranca de cero: el valor de la vez anterior es de otra
         * frecuencia y de otra hora. Con 0,9 por bloque converge en unos
         * 24 ms, y el barrido espera 250 antes de preguntar. */
        s_nivel_db = 0.0f;
    }
    s_nivel_on = (uint8_t)(on ? 1U : 0U);
}

float demod_am_get_nivel_db(void)
{
    return s_nivel_db;
}

/*
 * ======================================================================
 * *** EL NOTCH AUTOMATICO NO VA EN CW NI EN LOS DIGITALES - 27/10/2026,
 * cuarta pasada de la revision de espejos y armonicos. ***
 * ======================================================================
 *
 * anotch.h dice "en AM, SAM y banda lateral; en FM no", y eso es todo lo
 * que miraba. Pero CW, RTTY, PSK31, NAVTEX, DSC, FT8, SSTV, WEFAX y los
 * demas SE RECIBEN DENTRO DE USB/LSB, asi que el notch les caia encima.
 *
 * Y un notch automatico hace exactamente su trabajo con ellos: busca un
 * tono sostenido y lo mata. Medido con un tono de 2.000 sobre ruido de
 * 200, a 12 kHz:
 *
 *     tono continuo -portadora, raya larga, marca de RTTY o PSK-:
 *         queda a -81,1 / -74,9 / -75,1 / -77,1 dB (fuerzas 0 a 3)
 *     CW de verdad, con sus silencios:
 *         la energia de la marca queda a -12,1 / -12,5 / -12,7 / -12,6 dB
 *         a 20 ppm, y a -12,8 / -13,3 / -13,6 / -13,6 a 12 ppm
 *
 * Y lo que lo hace peor de lo que ya es: los decodificadores comen del
 * audio ANTES de este punto, asi que con el notch puesto en CW LA
 * PANTALLA SIGUE DECODIFICANDO MIENTRAS EL ALTAVOZ YA NO TIENE SEÑAL. Es
 * el peor sitio donde dejar a quien escucha: todo dice que la señal esta
 * ahi menos lo unico que el oye.
 *
 * Bastaba con dejar el notch encendido en una sesion de voz y pasar a CW.
 * No habia ningun aviso, y la celda seguia enseñando la fuerza elegida.
 *
 * SE PREGUNTA A LOS DECODIFICADORES Y NO A UNA BANDERA NUEVA. Sus
 * cabeceras ya estan incluidas aqui arriba, asi que esto no puede
 * quedarse atras el dia que se añada un modo: lo que no se pregunte sera
 * porque no existe. Y el ajuste del usuario NO se toca -solo se deja de
 * aplicar-, asi que al volver a la voz el notch sigue como lo dejo.
 */
static uint8_t notch_permitido(void)
{
    /* LAS DOS POSICIONES DE CW, no solo la del decodificador: el notch se
     * come el tono que uno esta intentando oir, y eso pasa igual sin
     * decodificador. Por eso cw_get_mode() y no cw_get_enabled(). */
    if (cw_get_mode() || rtty_get_enabled())           { return 0U; }
    if (navtex_activo() || psk31_activo())             { return 0U; }
    if (hell_activo()   || dsc_activo())               { return 0U; }
    if (sstv_activo()   || wefax_activo())             { return 0U; }
    if (ft8_modo_activo()   || wspr_modo_activo())     { return 0U; }
    if (ais_modo_activo()   || ale_modo_activo())      { return 0U; }
    if (jtty_modo_activo()  || stanag_modo_activo())   { return 0U; }
    if (hfdl_modo_activo()  || ident_modo_activo())    { return 0U; }
    if (ax25_activo())                                 { return 0U; }
    return 1U;
}

/*
 * ======================================================================
 * ¿HACE FALTA CALCULAR LA METRICA DEL SILENCIADOR? - 27/10/2026, revision
 * a fondo de espejos y armonicos.
 * ======================================================================
 *
 * En FM estrecha, la metrica cuesta 256 RAICES CUADRADAS y 256 sumas por
 * bloque -unos 3.840 ciclos, el 0,72 % del presupuesto- y se pagaban
 * SIEMPRE, tambien con el silenciador en su suelo, que es como viene de
 * fabrica. Es el mismo defecto que el camino de FM ancha se quito el
 * 26/10; alli esta escrito que "el de AM tiene el mismo defecto y es
 * anterior", y aqui esta.
 *
 * Y "apagado" se puede demostrar, no hay que elegir un numero: la metrica
 * es 20*log10(media|z| + 1), que NUNCA es menor que cero, y el
 * silenciador cierra cuando queda por debajo de umbral - 1,5. Con el
 * umbral en cero o por debajo, ese limite es como mucho -1,5 y no se
 * puede alcanzar: el silenciador no puede cerrar jamas. Asi que con
 * umbral <= 0 no hay nada que calcular.
 *
 * LA EXCEPCION es el barrido de memorias: en AM y en FM estrecha decide
 * con esta misma lectura -ver scan_lee() en main.c, que explica por que
 * alli no vale el audio-. Asi que mientras el barrido anda se calcula
 * aunque el silenciador este apagado, y para eso vale la bandera que ya
 * existe, s_nivel_on.
 *
 * ----------------------------------------------------------------------
 * Y LA DEMOSTRACION SIGUE EN PIE CON EL SUELO RELATIVO - 07/12/2026.
 * ----------------------------------------------------------------------
 *
 * Desde hoy lo que se compara no es la metrica pelada sino la metrica MAS
 * una correccion por suelo de ruido (ver el bloque de SQL_SUELO_REF_MAG).
 * Eso no toca nada de lo de arriba, y precisamente porque la correccion
 * esta recortada a cero por abajo: lo que se compara es >= la metrica, que
 * a su vez es >= 0. O sea que sigue sin poder bajar de -1,5 y el
 * silenciador sigue sin poder cerrar con el umbral en cero o por debajo.
 * Si algun dia la correccion pudiera ser NEGATIVA -y no hay ningun motivo
 * para que lo sea-, esta puerta habria que rehacerla.
 *
 * Y LO QUE SE DEJA DE MEDIR MIENTRAS ESTA APAGADO ES TAMBIEN EL SUELO, que
 * es la otra consecuencia y conviene decirla: al subir el mando, el suelo
 * vale lo ultimo que se midio -o la referencia, si no se ha medido nunca-
 * y tarda unas decimas en ponerse al dia. Tarda hacia el lado bueno: sin
 * medida no hay correccion, o sea que se porta como se portaba antes.
 */
static uint8_t sql_hace_falta(void)
{
    return (uint8_t)((s_squelch_threshold_db > 0.0f) || s_nivel_on);
}


/*
 * *** ESTE BUCLE CORRIA FUERA DE LA VENTANA QUE MIDE CICLOS - 10/10/2026. ***
 *
 * rf_clip_scan() se llamaba en la linea 2913 y `cyc_start = DWT->CYCCNT` esta
 * en la 2918. O sea que su coste NO aparecia en s_last_cycles ni en ninguna
 * de las cinco etapas del desglose: llevaba desde que existe siendo
 * invisible para la propia instrumentacion del fichero. Quien mirara el
 * desglose para decidir donde optimizar, no podia verlo.
 *
 * Y no era poco: 512 enteros en AM/SSB/NFM y 1.024 en WFM, recorridos
 * ENTEROS en el caso normal -el `break` solo salta cuando hay recorte, que
 * es justo lo que no pasa casi nunca-, para poner una bandera que enciende
 * un indicador en pantalla.
 *
 * Ahora la comparacion va dentro del bucle que YA carga esas mismas muestras
 * para pasarlas a float (el deinterleave de la etapa 0a, y su gemelo en
 * WFM). Es la misma comparacion sobre las mismas muestras con el mismo
 * umbral -bit a bit el mismo resultado- pero sin una pasada entera de mas
 * sobre el buffer crudo.
 *
 * Esto es lo que queda de la funcion: el veredicto, que sigue siendo suyo
 * para que el umbral y el minimo vivan en un solo sitio.
 */
static void rf_clip_veredicto(uint32_t hits)
{
    if (hits >= RF_CLIP_MIN_COUNT) { s_rf_clip_flag = 1U; }
}

/* 1 si esta muestra esta pegada al tope del conversor. En linea: se llama
 * dos veces por muestra dentro del bucle de deinterleave. */
static inline uint8_t rf_clip_una(int16_t v)
{
    return (uint8_t)(v >= RF_CLIP_THRESHOLD || v <= -RF_CLIP_THRESHOLD);
}

uint8_t demod_am_get_and_clear_rf_clip_flag(void)
{
    uint8_t v = s_rf_clip_flag;
    s_rf_clip_flag = 0U;
    return v;
}

/* El si/no de la bajada en frecuencia, que mantiene de acuerdo con el
 * oscilador local de verdad quien sintoniza -ver demod_am.h-. El mismo
 * patron de seguridad que en el intento anterior de Fs/8: por defecto
 * APAGADO, para que demod_am_init(), que corre antes de la primera
 * sintonia -que sigue siendo la repeticion byte a byte de lo capturado,
 * sin desplazamiento; ver main.c-, no se desincronice nunca con el
 * oscilador. Solo tune_encoder_poll() lo enciende, y solo una vez que ha
 * programado de verdad el oscilador con el desplazamiento. */
/*
 * El desplazamiento digital, en hercios y con signo. Ver el bloque grande de
 * demod_am.h: es UN dato, no un si/no mas unos hercios.
 */
static float s_mix_hz = 0.0f;

/* Lo derivado, que se recalcula solo cuando cambia alguna de sus dos
 * entradas (los hercios pedidos y la Fs que esta corriendo). La comprobacion
 * va en el bucle de bloque, no en los setters: hay DOS entradas y dos
 * setters, y recalcular en cada setter es la forma clasica de que un dia
 * alguien anada un tercer camino y se olvide. Cuesta dos comparaciones por
 * bloque de 256 muestras. */
static nco_t   s_mix_nco;
static float   s_mix_hz_puesto = 1e30f;   /* imposible: fuerza el primer calculo */
static float   s_mix_fs_puesto = 0.0f;
static uint8_t s_mix_rapido = 0U;         /* 1 = es Fs/4 exacto */

/*
 * ======================================================================
 * EL DESPLAZAMIENTO EN DOS TROZOS, PARA QUE EL NCO LLEGUE A TODA LA
 * PANTALLA A 192 kHz - 24/10/2026, avisado por el usuario.
 * ======================================================================
 *
 * EL FALLO. A 192 kHz el panadaptador enseña 192 kHz, pero la mezcla corre
 * DETRAS del diezmador de medio banda, o sea a 96. Y el diezmador esta
 * plano hasta 40 kHz: mas alla, la señal se sale por el corte. Por eso
 * NCO_OFF_MAX valia 40.000 y por eso, al sintonizar mas alla de 40 kHz del
 * oscilador, habia que REAPARCAR el oscilador - y al moverse el oscilador
 * se mueve la pantalla entera.
 *
 * O sea que el NCO cubria 40 de los 96 kHz de cada lado. Lo que se espera
 * de un NCO es justo lo contrario: recorrer lo que se ve sin que la imagen
 * se mueva.
 *
 * LA SOLUCION, Y POR QUE NO CUESTA UNA MULTIPLICACION. El desplazamiento se
 * parte en dos:
 *
 *   EL GRUESO, en saltos de Fs/4 de la tasa CRUDA -48 kHz a 192-, aplicado
 *   ANTES del diezmador. Girar un multiplo de Fs/4 es cambiar de signo e
 *   intercambiar I con Q: (1, -j, -1, +j). NI UNA MULTIPLICACION, igual
 *   que el giro de siempre a 96 kHz.
 *
 *   EL FINO, lo que queda -nunca mas de 24 kHz-, lo hace el NCO donde
 *   siempre, a 96 kHz y detras del diezmador.
 *
 * Con eso la señal llega al diezmador SIEMPRE dentro de +/-24 kHz, bien
 * dentro de su banda plana, venga de donde venga dentro de los +/-96 kHz
 * que captura el conversor. Y el NCO alcanza la pantalla entera.
 *
 * SOLO SE PARTE SI HACE FALTA: con el desplazamiento dentro de los 40 kHz
 * de siempre, el grueso vale cero y todo esto se comporta exactamente como
 * antes, bit a bit. Lo que no hace falta no se arriesga.
 *
 * Y EL GETTER SIGUE DEVOLVIENDO EL TOTAL, que es lo que main.c le dio y lo
 * que la pantalla necesita para pintar el marcador: el reparto es cosa de
 * aqui dentro y nadie mas tiene que saberlo.
 */
#define MIX_GRUESO_HZ   48000.0f   /* Fs/4 de la tasa cruda a 192 kHz */
#define MIX_FINO_MAX_HZ 40000.0f   /* mientras quepa aqui, no se parte */

/*
 * ======================================================================
 * LA CONTINUA DE LA I Y LA Q, O SEA LA FUGA DEL OSCILADOR - 25/10/2026.
 * ======================================================================
 *
 * Reportado: "se oyen artefactos en los pasos de sintonia pegados a la
 * frecuencia intermedia cero".
 *
 * Y se oian, por una cuenta que estaba escrita mal en main.c desde que
 * nacio el NCO. El comentario de NCO_OFF_MIN_HZ dice, palabra por palabra,
 * que "el filtro de canal es de +-4 kHz, asi que a 6 kHz la fuga ya esta
 * fuera con holgura". Eso era cierto para AM y banda lateral el dia que se
 * escribio. MEDIDO HOY sobre los coeficientes que hay en este fichero, con
 * el desplazamiento en su minimo de 6 kHz:
 *
 *      CHF (AM y banda lateral, -3 dB a 4 kHz)    la fuga a  -14,5 dB
 *      NFM_CHF (-3 dB a 6,25 kHz)                 la fuga a   -2,3 dB
 *      AIS_CHF (-3 dB a 9 kHz)                    la fuga a   -0,1 dB
 *
 * O sea que en NFM el filtro de canal NO HACE NADA con la fuga, y en AIS
 * ni eso. La holgura del comentario se la comieron los dos filtros anchos
 * que llegaron despues, y nadie volvio a mirar el numero.
 *
 * LA FUGA ES CONTINUA, ASI QUE SE QUITA COMO UNA CONTINUA. No hace falta
 * ensanchar el agujero del NCO hasta donde el filtro la mate: se le resta
 * a la I y a la Q ANTES de la bajada en frecuencia, que es donde vive, y
 * entonces deja de existir para todo lo que viene detras. La cadena de WFM
 * ya lo hacia desde el 11/10/2026 (ver fm_discriminate()); esta no, y es
 * la que lo tenia mas facil:
 *
 *   - En WFM la portadora VIVE en continua, asi que quitar continua puede
 *     ser quitar la emisora: por eso alli la correccion lleva tope.
 *   - Aqui hay mezclador. La señal buena esta SIEMPRE a 6 kHz o mas de la
 *     continua -eso es lo que garantiza NCO_OFF_MIN_HZ- asi que lo que hay
 *     en continua no es nunca la emisora. No hace falta tope ninguno.
 *
 * Y se hace en el bucle del desentrelazado, que ya recorre estas mismas
 * muestras: dos restas y dos sumas por muestra, sin pasada aparte.
 *
 * LA CONSTANTE DE TIEMPO: alfa = 1/64 sobre la media del bloque, o sea
 * unos 170 ms con bloques de 2,667 ms. Lo bastante lento para que el rizado
 * no module nada y lo bastante rapido para que un cambio de ganancia de
 * radiofrecuencia no deje la fuga puesta medio segundo. Arranca como media
 * corriente -alfa = 1/n- durante los primeros 64 bloques, igual que la de
 * WFM, para que no cueste un segundo de buzz al encender.
 */
#define RF_DC_ALFA_N  64U
static float   s_rf_dc_i;
static float   s_rf_dc_q;
static uint8_t s_rf_dc_n;

/*
 * LA FUGA DE ESTA RADIO, EN CUENTAS, PARA QUE LA USE LA FM ANCHA.
 * 26/10/2026, segunda vuelta de la revision a fondo.
 *
 * Lo lee el recorte del quitador de continua de WFM como SUELO: ver el
 * comentario largo de ahi, que cuenta por que ese suelo tiene que ser un
 * numero medido y no uno inventado.
 *
 * Y lo MIDE la propia cadena de FM ancha, no esta: ver el final del
 * bloqueador de continua de demod_wfm_process_raw(). Esta de aqui tambien
 * podria -aqui hay mezclador y la emisora nunca esta en continua- y se
 * probo, pero no sirve: quien enciende la radio en FM ancha no pasa por
 * esta cadena nunca, y ademas la fuga de un detector por conmutacion no
 * tiene por que ser la misma con el oscilador en onda corta que en VHF.
 * Vive aqui arriba porque aqui estan los demas numeros de la entrada.
 *
 * Lo escribe la interrupcion y lo lee la interrupcion: no hay carrera. El
 * bucle principal solo lo escala, con la interrupcion cerrada, desde
 * demod_wfm_dc_escala().
 */
static float    s_rf_fuga;
static uint16_t s_rf_fuga_n;   /* cuantas medidas buenas lleva, topado */

static int8_t s_mix_grueso;   /* cuartos de vuelta por muestra, -2..2 */
static float  s_mix_fino;     /* lo que queda, para el NCO de 96 kHz */

/*
 * ======================================================================
 * Y SE DERIVA EN EL BLOQUE, NO EN EL SETTER - 24/10/2026, revision de los
 * 192 kHz.
 * ======================================================================
 *
 * La primera version repartia dentro de demod_am_set_mix_hz(), o sea EN
 * EL BUCLE PRINCIPAL, y dejaba DOS valores -el grueso y el fino- que lee
 * la INTERRUPCION. Dos escrituras que no son atomicas juntas: un bloque
 * podia cogerse el grueso nuevo con el fino viejo y demodular 48 kHz mas
 * alla durante 2,67 ms. Un chasquido fuerte al cruzar la frontera, raro y
 * por tanto de los peores de encontrar.
 *
 * Y el fichero YA LO DECIA tres pantallas mas arriba, encima de
 * s_mix_nco: "la comprobacion va en el bucle de bloque, no en los
 * setters: hay DOS entradas y dos setters, y recalcular en cada setter es
 * la forma clasica de que un dia alguien anada un tercer camino y se
 * olvide". Me lo salte el mismo dia que lo lei.
 *
 * Ahora esto lo llama process_raw() al entrar, con s_mix_hz -que SI es
 * una escritura atomica de 32 bits- como unica entrada. Cuesta una
 * comparacion por bloque, y una division solo cuando el dial se mueve
 * fuera de la ventana fina.
 */
static void mix_reparte(void)
{
    float off = s_mix_hz;

    s_mix_grueso = 0;
    s_mix_fino   = off;

    /*
     * El reparto SOLO en 192 kHz y SOLO si no cabe entero en el fino. A
     * 96 y a 48 el diezmador no existe y no hay nada que partir.
     */
    if (!s_rf_doble) { return; }
    if (off <= MIX_FINO_MAX_HZ && off >= -MIX_FINO_MAX_HZ) { return; }

    {
        /* El multiplo de 48 kHz mas cercano. Con |off| <= 96 kHz esto da
         * -2..2, y el resto nunca pasa de 24 kHz. */
        int k = (int)((off >= 0.0f) ? (off / MIX_GRUESO_HZ + 0.5f)
                                    : (off / MIX_GRUESO_HZ - 0.5f));

        if (k >  2) { k =  2; }
        if (k < -2) { k = -2; }
        s_mix_grueso = (int8_t)k;
        s_mix_fino   = off - (float)k * MIX_GRUESO_HZ;
    }
}

void demod_am_set_mix_hz(float hz)
{
    /* UNA sola escritura, y de 32 bits: el reparto lo hace la
     * interrupcion al entrar en el bloque. Ver mix_reparte(). */
    s_mix_hz = hz;
}

float demod_am_get_mix_hz(void)
{
    return s_mix_hz;
}

/*
 * Per-block scratch buffers. Static - this runs in ISR context, keep
 * it off the stack. See demod_am.h for the RAM budget.
 */
/* Comparten sitio con los de WFM: ver la union s_via, mas arriba. */
#define s_i_buf  (s_via.est.i_buf)       /* I rail, deinterleaved */
#define s_q_buf  (s_via.est.q_buf)       /* Q rail, deinterleaved */
/* El buffer entrelazado para arm_cmplx_mag_f32() ya no existe: la magnitud
 * se calcula leyendo s_i_buf/s_q_buf donde estan. Ver el paso 1 de AM.
 * Eran 2 kB de TCM y 192.000 accesos a memoria por segundo. */
#define s_env  (s_via.est.env)           /* |I+jQ|, then DC-blocked, then audio-LPF'd */

/* Output assembly buffer: one TX half (stereo interleaved). Static -
 * this runs in ISR context, keep it off the stack. */
#define s_audio_out  (s_via.est.audio_out)

void demod_am_init(void)
{
    rcu_periph_clock_enable(RCU_GPIOB);
    gpio_mode_set(SPK_EN_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, SPK_EN_PIN);
    gpio_output_options_set(SPK_EN_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_2MHZ, SPK_EN_PIN);
    gpio_bit_set(SPK_EN_PORT, SPK_EN_PIN); /* speaker amp ON */

    arm_biquad_cascade_df1_init_f32(&s_wfm_ifbw_i_inst, WFM_IFBW_STAGES, WFM_IFBW_NARROW_COEFFS, s_wfm_ifbw_i_state);
    arm_biquad_cascade_df1_init_f32(&s_wfm_ifbw_q_inst, WFM_IFBW_STAGES, WFM_IFBW_NARROW_COEFFS, s_wfm_ifbw_q_state);
    arm_biquad_cascade_df1_init_f32(&s_wfm_alpf_wide_inst, WFM_ALPF_STAGES, WFM_ALPF_WIDE_COEFFS, s_wfm_alpf_wide_state);
    arm_biquad_cascade_df1_init_f32(&s_wfm_alpf_norm_inst, WFM_ALPF_STAGES, WFM_ALPF_NORM_COEFFS, s_wfm_alpf_norm_state);
    arm_biquad_cascade_df1_init_f32(&s_wfm_alpf_narrow_inst, WFM_ALPF_STAGES, WFM_ALPF_NARROW_COEFFS, s_wfm_alpf_narrow_state);

    /* WFM discriminator/de-emphasis state - see the field comments
     * above. A stale s_fm_i_prev/s_fm_q_prev only matters for the
     * very first sample after boot or after switching INTO WFM mode
     * (one glitched sample from a bogus delta), same tradeoff the SSB
     * delay-match history below makes; not worth guarding with a
     * mode-switch reset. */
    s_fm_i_prev = 0.0f;
    s_fm_q_prev = 0.0f;
    s_wfm_dc_i = 0.0f;
    s_wfm_dc_q = 0.0f;
    s_wfm_dc_n = 0U;
    s_rf_dc_i = 0.0f;
    s_rf_dc_q = 0.0f;
    s_rf_dc_n = 0U;
    s_rf_fuga = 0.0f;   /* sin medir todavia: el suelo de WFM arranca en cero */
    s_rf_fuga_n = 0U;
    s_wfm_deemph_y1 = 0.0f;
    /* Y el silenciador de FM ancha: el biquad del paso alto y su media.
     * Arranca ABIERTO, como el de AM, para que una entrada en el modo no
     * empiece muda si la media todavia no vale nada. */
    s_wfm_sql_x1 = 0.0f; s_wfm_sql_x2 = 0.0f;
    s_wfm_sql_y1 = 0.0f; s_wfm_sql_y2 = 0.0f;
    s_wfm_sql_db = 0.0f;
    s_wfm_sql_abierto = 1U;
    /* WFM's own DC blocker/AGC state (05/08/2026, separate processing
     * path - see demod_wfm_process_raw()'s comment) - same
     * "not worth a mode-switch reset" reasoning as above. */
    s_wfm_dcb_x1 = 0.0f;
    s_wfm_dcb_y1 = 0.0f;
    s_wfm_agc_peak = WFM_AGC_PEAK_MIN;

    /* AM/USB/LSB/NFM's own rate-dependent CMSIS instances (CHF/ALPF/
     * NFM_CHF biquads, SSB decimate/Hilbert/interpolate, NR's own
     * decimate/interpolate) - all handled by demod_am_set_active_
     * rate(), called here with the default (96kHz, is_48k=0) so cold
     * boot ends up in exactly the state this function always
     * initialized it to before 01/09/2026's 48kHz option existed. See
     * that function's own comment for the full mechanism. */
    demod_am_set_active_rate(0U);

    nr_ss_init();
    anotch_init(DEMOD_DEC_FS_HZ);   /* ver DEMOD_DEC_FS_HZ en demod_am.h */
    rtty_init();
    /* CW: aqui al lado del RTTY porque se alimenta del mismo sitio y en
     * el mismo momento. El tono y la siembra de velocidad salen de
     * config.h; nace apagado, como el RTTY, y lo enciende el modo CW del
     * selector de modos. */
    cw_init();
    cw_set_pitch_hz(CONFIG_CW_PITCH_HZ);
    cw_set_wpm_hint(CONFIG_CW_WPM_HINT);
    demod_am_set_cw_filter_hz(CONFIG_CW_PITCH_HZ);
    /* El filtro de dos cortes, construido por primera vez: sin esto, el
     * primer bloque de audio iria por una cascada de ceros. */
    s_fil_act = 0U;
    fil_construye(demod_am_filtro_familia());
    rtty_scope_init();
    {
        uint32_t k;
        for (k = 0; k < HILBERT_GROUP_DELAY_DEC; k++) {
            s_i_delay_hist[k] = 0.0f;
        }
    }

    s_dcb_x1 = 0.0f;
    s_dcb_y1 = 0.0f;
    s_agc_peak = AGC_TARGET; /* start at unity-ish gain, settles fast */
    s_sig_peak = 0.0f; /* S-meter's own peak, separate from s_agc_peak now -
                         * see demod_am_get_signal_peak()'s comment. Starts
                         * at 0 rather than AGC_TARGET: instant attack means
                         * it climbs to the real level within one block of
                         * an actual signal, no benefit to a warm-started
                         * guess the way the AGC's gain-control peak wants. */
    /* El nivel del barrido se apaga y se pone a cero al reiniciar la
     * cadena: encenderlo es cosa del barrido, y fuera de el no se mide.
     * Ver demod_am_set_nivel_medir(). */
    s_nivel_on = 0U;
    s_nivel_db = 0.0f;
    s_squelch_level_db = s_squelch_threshold_db; /* no false "signal detected" blip before the first real block */
    s_squelch_open = 1U; /* matches the OFF-by-default threshold - see demod_am.h */
    /* El suelo del silenciador arranca EN la referencia, o sea sin
     * correccion: hasta que no haya medido el canal vacio una vez, el
     * silenciador se porta exactamente como antes. Y aqui se calcula de una
     * vez lo que lee el suelo ya corregido, que es constante y es el unico
     * sitio donde SQL_SUELO_REF_MAG se pasa a dB. Ver su bloque. */
    s_sql_suelo  = SQL_SUELO_REF_MAG;
    s_sql_forma  = 1.0f;
    s_sql_ref_db = 20.0f * log10f(SQL_SUELO_REF_MAG + 1.0f);

    debug_print("demod_am: PB7 speaker enable high, CMSIS-DSP biquads + decimated "
                "SSB chain init, state reset\n");
}

/*
 * s_dec_block_samples/s_decim_factor: the ACTIVE rate's decimated-
 * domain block size and decimation factor - what demod_am_process_
 * raw() actually uses at runtime, instead of the old fixed DEC_BLOCK_
 * SAMPLES/DECIM_FACTOR #defines. s_dcb_r: same idea for the DC
 * blocker pole. All three are set by demod_am_set_active_rate() below,
 * never anywhere else - default values here just match demod_am_
 * init()'s own default rate (96kHz) so nothing's uninitialized before
 * the first real call.
 */
static uint32_t s_dec_block_samples = DEC_BLOCK_SAMPLES_96K;
static uint32_t s_decim_factor = DECIM_FACTOR_96K;
static float s_dcb_r = DCB_R_96K;

/*
 * demod_am_active_fs_hz() - the ACTUAL current AM/USB/LSB/NFM sample
 * rate in Hz, added 01/09/2026 alongside the 48kHz rate option. Used
 * anywhere a function genuinely needs Fs as a plain number rather
 * than a pre-derived coefficient (currently just sam_init()/sam_step()
 * below - everything else in this file works off coefficient tables
 * selected by s_active_rate_is_48k directly, never re-deriving them
 * from a raw Fs value at runtime).
 */
static float demod_am_active_fs_hz(void)
{
    return s_active_rate_is_48k ? 48000.0f : 96000.0f;
}

/* La misma, expuesta. La necesita el APRS, que se engancha al discriminador
 * de FM y por tanto trabaja a ESTA tasa y no a los 12 kHz del camino de banda
 * lateral. Se pregunta en vez de copiar el numero: el ajuste de tasa lo puede
 * cambiar en caliente. */
float demod_am_get_active_fs_hz(void)
{
    return demod_am_active_fs_hz();
}

/*
 * demod_am_set_active_rate(). El por que entero -la opcion de 48 kHz
 * para mejor relacion señal a ruido y mas holgura de procesador- esta en
 * el comentario donde se declara, en demod_am.h. La llaman
 * demod_am_init() -con is_48k = 0, lo normal- y apply_demod_mode() de
 * main.c siempre que cambia de verdad la velocidad del codec para AM,
 * USB, LSB o NFM: la casilla RATE, o un cambio de modo que conserva la
 * velocidad ya elegida.
 *
 * Reinicializa de verdad todas las instancias de CMSIS que dependen de
 * la velocidad, con la tabla de coeficientes, el numero de tomas y el
 * factor de diezmado que le tocan a la velocidad nueva. NO es un cambio
 * de puntero de coeficientes, porque el diezmador y el interpolador de
 * banda lateral, y los de la reduccion de ruido, se diferencian en
 * DECIM_FACTOR y en numero de tomas entre las dos velocidades. Los
 * biquads de CHF, ALPF y NFM_CHF solo se diferencian en los VALORES de
 * los coeficientes, con el mismo numero de ETAPAS en los dos casos, asi
 * que esos cuatro son reinicializaciones mas simples. Todos los buffers
 * de estado implicados -s_decim_i_state y s_decim_q_state,
 * s_hilbert_state, s_i_delay_hist, s_interp_state, s_nr_decim_state y
 * s_nr_interp_state- estan ya dimensionados a DECIM_STATE_SIZE_MAX,
 * HILBERT_STATE_SIZE_MAX e INTERP_STATE_SIZE_MAX -ver sus propios
 * comentarios-, o sea lo bastante grandes para lo que de verdad pide
 * CUALQUIERA de las dos velocidades. Asi que reinicializar aqui no puede
 * desbordarlos nunca: simplemente usa menos de un buffer que ya era
 * bastante grande cuando se elige el caso de 96 kHz, que necesita menos
 * estado que el de 48 para los buffers del dominio diezmado -ver el
 * comentario de DEC_BLOCK_SAMPLES_MAX-.
 *
 * Tambien vuelve a deducir s_agc_release para el perfil de automatico de
 * ganancia que haya puesto -los coeficientes de soltada tambien dependen
 * de la velocidad, cosa muy aparte de que instancias de filtro de CMSIS
 * estan activas-, y lo hace simplemente volviendo a llamar a
 * demod_am_set_agc_profile() con el perfil actual: sale barato y deja la
 * logica de "que tabla hay que leer" en un solo sitio, esa funcion, en
 * vez de duplicar aqui el mismo switch.
 *
 * NO toca nada del WFM: el WFM siempre ha corrido su propio camino
 * aparte a 192 kHz, diga lo que diga esta bandera; ver el comentario de
 * cabecera de esta funcion en demod_am.h.
 */
static void mix_reparte(void);


/*
 * LAS COLAS DE LOS DIEZMADORES, OLVIDADAS - 29/10/2026, revision a fondo
 * de HFDL.
 *
 * s_decim_i_state y s_decim_q_state son 95 muestras de historia cada uno
 * a 96 kHz, y hasta hoy SOLO se ponian a cero dentro de
 * demod_am_set_active_rate(), o sea cuando cambia la TASA. Entrar en HFDL
 * es un cambio de modo a banda lateral que normalmente NO cruza tasa, asi
 * que el diezmador que alimenta a hfdl_modo_mete() arrancaba con muestras
 * de la ultima sesion de banda lateral -que puede ser de hace minutos- y,
 * desde la V6.15, con OTRA GANANCIA: el PGA salta de 20,0 a 35,0 dB en esa
 * misma transicion. El primer bloque diezmado entrega unas doce de sus
 * treinta y dos muestras contaminadas por un escalon de nivel, 1 ms de
 * basura a 12 kHz metida justo en el AGC y el porton de HFDL. Y el
 * silencio de entrada de AM no protege de esto: solo acalla el ALTAVOZ, y
 * HFDL pincha mucho antes.
 *
 * Este mismo fichero ya lo arreglo tres veces en la revision de FM ancha
 * -s_wfm_alpf_*_state, s_wfm_ifbw_*_state y s_i_delay_hist-; el diezmador
 * de banda lateral, que es el que alimenta a HFDL, es el que se quedo
 * fuera de la lista.
 *
 * Se barre la cadena diezmada ENTERA y no solo los dos de banda lateral:
 * el Hilbert, el interpolador y el par del reductor de ruido arrastran lo
 * mismo por los mismos motivos, y una lista a mano con dos de seis es
 * como empezo esto.
 *
 * LA LLAMA apply_demod_mode() EN main.c, justo detras de cadena_olvida() y
 * NO dentro de ella. La primera version de esta tarde la metio dentro, y
 * eso la colaba ademas en tras_cambio_de_ganancia() -cada escalon del
 * atenuador y del PGA-, que corre a proposito CON EL GANCHO DEL BLOQUE
 * PUESTO: un escalon del automatico a mitad de una rafaga de HFDL borraba
 * esta historia con la interrupcion viva, o sea casi dos simbolos de basura
 * dentro de la trama, y sin ningun beneficio medido para ese caso.
 *
 * En apply_demod_mode() el gancho esta suelto, que es lo que hace falta
 * para barrer un buffer que lee la interrupcion.
 */
void demod_am_decim_olvida(void)
{
    memset(s_decim_i_state,   0, sizeof s_decim_i_state);
    memset(s_decim_q_state,   0, sizeof s_decim_q_state);
    memset(s_hilbert_state,   0, sizeof s_hilbert_state);
    memset(s_interp_state,    0, sizeof s_interp_state);
    memset(s_nr_decim_state,  0, sizeof s_nr_decim_state);
    memset(s_nr_interp_state, 0, sizeof s_nr_interp_state);
}

void demod_am_set_rf_doble(uint8_t doble)
{
    uint8_t nuevo = doble ? 1U : 0U;

    /*
     * SOLO SI DE VERDAD CAMBIA - 24/10/2026, revision de los 192 kHz.
     *
     * Esto se llama en CADA cambio de modo desde que el gancho salio del
     * `if` de la tasa (ver apply_demod_mode()), y antes vaciaba la cola
     * del diezmador siempre: un corte en la memoria del filtro con la
     * interrupcion viva, por nada, cada vez que se toca el selector de
     * modo. Lo tapaba el silenciado del cambio de modo, que es otra forma
     * de decir que nadie lo habria notado hasta que dejara de taparlo.
     */
    if (nuevo == s_rf_doble) { return; }

    s_rf_doble = nuevo;
    /* La cola del diezmador es de la señal de antes, y a otra tasa. */
    semibanda_reset();
}

uint8_t demod_am_get_rf_doble(void)
{
    return s_rf_doble;
}

void demod_am_set_active_rate(uint8_t is_48k)
{
    s_active_rate_is_48k = is_48k ? 1U : 0U;
    /* El filtro esta diseñado PARA una tasa: con otra, sus cortes caen en
     * otro sitio. Se rehace. */
    fil_construye(demod_am_filtro_familia());

    /* arm_biquad_cascade_df1_init_f32() zeroes the state buffer it's
     * given, so switching rates also gives every one of these a clean
     * transient-free restart - matches how a mode switch already
     * resets other state elsewhere in this file. */
    if (s_active_rate_is_48k) {
        chf_carga(1U);
        nfm_chf_carga(1U);
        s_dcb_r = DCB_R_48K;
        s_decim_factor = DECIM_FACTOR_48K;
        s_dec_block_samples = DEC_BLOCK_SAMPLES_48K;
    } else {
        chf_carga(0U);
        nfm_chf_carga(0U);
        s_dcb_r = DCB_R_96K;
        s_decim_factor = DECIM_FACTOR_96K;
        s_dec_block_samples = DEC_BLOCK_SAMPLES_96K;
    }
    /* El de CW se calcula, no sale de tabla, asi que se rehace aqui con
     * la tasa nueva - si no, al cambiar de 96 a 48 kHz el filtro se
     * quedaria centrado al doble de frecuencia. */
    demod_am_set_cw_filter_hz(s_alpf_cw_hz);

    /* La cadena diezmada de banda lateral. Las inicializaciones del
     * diezmador y del interpolador COMPRUEBAN sus argumentos
     * -blockSize % M y numTaps % L- y devuelven un estado: hay que
     * mirarlo y gritar por el puerto serie si alguna vez falla, porque
     * una inicializacion fallida aqui deja la instancia inservible y el
     * camino de banda lateral reventaria o soltaria basura sin ninguna
     * otra pista. La inicializacion del FIR pelado no puede fallar
     * -devuelve void-. Las tres ponen a cero sus buffers de estado por
     * dentro. */
    if (s_active_rate_is_48k) {
        if (arm_fir_decimate_init_f32(&s_decim_i_inst, DECIM_COEFFS_48K_TAPS, s_decim_factor,
                                        DECIM_COEFFS_48K, s_decim_i_state,
                                        SDR_RX_BLOCK_SAMPLES) != ARM_MATH_SUCCESS) {
            debug_print("demod_am: *** decimator I init FAILED (48K, blockSize %% M != 0?) ***\n");
        }
        if (arm_fir_decimate_init_f32(&s_decim_q_inst, DECIM_COEFFS_48K_TAPS, s_decim_factor,
                                        DECIM_COEFFS_48K, s_decim_q_state,
                                        SDR_RX_BLOCK_SAMPLES) != ARM_MATH_SUCCESS) {
            debug_print("demod_am: *** decimator Q init FAILED (48K) ***\n");
        }
        arm_fir_init_f32(&s_hilbert_inst, HILBERT_COEFFS_TAPS, HILBERT_COEFFS,
                          s_hilbert_state, s_dec_block_samples);
        if (arm_fir_interpolate_init_f32(&s_interp_inst, s_decim_factor, INTERP_COEFFS_48K_TAPS,
                                           INTERP_COEFFS_48K, s_interp_state,
                                           s_dec_block_samples) != ARM_MATH_SUCCESS) {
            debug_print("demod_am: *** interpolator init FAILED (48K, numTaps %% L != 0?) ***\n");
        }
        if (arm_fir_decimate_init_f32(&s_nr_decim_inst, DECIM_COEFFS_48K_TAPS, s_decim_factor,
                                        DECIM_COEFFS_48K, s_nr_decim_state,
                                        SDR_RX_BLOCK_SAMPLES) != ARM_MATH_SUCCESS) {
            debug_print("demod_am: *** NR decimator init FAILED (48K, blockSize %% M != 0?) ***\n");
        }
        if (arm_fir_interpolate_init_f32(&s_nr_interp_inst, s_decim_factor, INTERP_COEFFS_48K_TAPS,
                                           INTERP_COEFFS_48K, s_nr_interp_state,
                                           s_dec_block_samples) != ARM_MATH_SUCCESS) {
            debug_print("demod_am: *** NR interpolator init FAILED (48K, numTaps %% L != 0?) ***\n");
        }
    } else {
        if (arm_fir_decimate_init_f32(&s_decim_i_inst, DECIM_COEFFS_96K_TAPS, s_decim_factor,
                                        DECIM_COEFFS_96K, s_decim_i_state,
                                        SDR_RX_BLOCK_SAMPLES) != ARM_MATH_SUCCESS) {
            debug_print("demod_am: *** decimator I init FAILED (96K, blockSize %% M != 0?) ***\n");
        }
        if (arm_fir_decimate_init_f32(&s_decim_q_inst, DECIM_COEFFS_96K_TAPS, s_decim_factor,
                                        DECIM_COEFFS_96K, s_decim_q_state,
                                        SDR_RX_BLOCK_SAMPLES) != ARM_MATH_SUCCESS) {
            debug_print("demod_am: *** decimator Q init FAILED (96K) ***\n");
        }
        arm_fir_init_f32(&s_hilbert_inst, HILBERT_COEFFS_TAPS, HILBERT_COEFFS,
                          s_hilbert_state, s_dec_block_samples);
        if (arm_fir_interpolate_init_f32(&s_interp_inst, s_decim_factor, INTERP_COEFFS_96K_TAPS,
                                           INTERP_COEFFS_96K, s_interp_state,
                                           s_dec_block_samples) != ARM_MATH_SUCCESS) {
            debug_print("demod_am: *** interpolator init FAILED (96K, numTaps %% L != 0?) ***\n");
        }
        if (arm_fir_decimate_init_f32(&s_nr_decim_inst, DECIM_COEFFS_96K_TAPS, s_decim_factor,
                                        DECIM_COEFFS_96K, s_nr_decim_state,
                                        SDR_RX_BLOCK_SAMPLES) != ARM_MATH_SUCCESS) {
            debug_print("demod_am: *** NR decimator init FAILED (96K, blockSize %% M != 0?) ***\n");
        }
        if (arm_fir_interpolate_init_f32(&s_nr_interp_inst, s_decim_factor, INTERP_COEFFS_96K_TAPS,
                                           INTERP_COEFFS_96K, s_nr_interp_state,
                                           s_dec_block_samples) != ARM_MATH_SUCCESS) {
            debug_print("demod_am: *** NR interpolator init FAILED (96K, numTaps %% L != 0?) ***\n");
        }
    }

    /*
     * ==================================================================
     * Y EL RETARDO DE LA I, QUE FALTABA - 27/10/2026, revision a fondo de
     * espejos y armonicos.
     * ==================================================================
     *
     * Este bloque rehace TODAS las instancias de CMSIS y su comentario de
     * cabecera enumera los buffers de estado que reinicia:
     * s_decim_i/q_state, s_hilbert_state, s_interp_state, s_nr_*. Pero
     * s_i_delay_hist NO estaba en la lista, y solo lo limpiaba
     * demod_am_init().
     *
     * Es el retardo de grupo que compensa la rama I para que case con la
     * salida del Hilbert: o sea, la otra mitad EXACTA de la cancelacion
     * de banda lateral. Al cruzar de 96 a 48 kHz, el Hilbert arranca con
     * estado cero mientras la I llega con treinta y una muestras de la
     * tasa ANTERIOR, y durante ese bloque la cancelacion no existe: sale
     * la banda contraria entera.
     *
     * Hoy no se oye porque apply_demod_mode() arma su silencio de entrada
     * para todo modo que no sea FM ancha. O sea que estaba TAPADO, no
     * arreglado, y la lista de arriba mentia por omision.
     */
    {
        uint32_t k;

        for (k = 0; k < HILBERT_GROUP_DELAY_DEC; k++) {
            s_i_delay_hist[k] = 0.0f;
        }
    }

    /* Re-derive s_agc_release for the CURRENTLY selected profile using
     * the newly-active rate's table - see this function's own header
     * comment for why this just re-calls demod_am_set_agc_profile()
     * rather than duplicating its switch. */
    demod_am_set_agc_profile(s_agc_profile);

    /* SAM's PLL bakes sample_rate_hz directly into its own loop-filter
     * state at init time (see sam_init()'s omega_min/omega_max) - and
     * s_sam_init_done normally gates a ONE-TIME-EVER init (SAM's PLL
     * state is meant to persist/keep tracking across ordinary AM
     * demod calls, not reset every block). A rate change invalidates
     * that baked-in state just as surely as a first-ever init would
     * need it, so force the next AM-mode call to redo sam_init() with
     * the newly correct demod_am_active_fs_hz(). */
    s_sam_init_done = 0u;

    debug_print(s_active_rate_is_48k ? "demod_am: active rate set to 48kHz\n"
                                       : "demod_am: active rate set to 96kHz\n");
}

uint8_t demod_am_get_active_rate_is_48k(void)
{
    return s_active_rate_is_48k;
}
/*
 * EL OSCILOSCOPIO DE TONO EN APRS - 30/09/2026.
 *
 * Y era cierto.: en APRS no habia NADA encima del panel de texto. No es que
 * el espectro se parase, es que no lo pintaba nadie.
 *
 * POR QUE. APRS es un modo digital, asi que digi_panel_active() dice que si
 * y el bucle principal pinta el osciloscopio de tono EN LUGAR del espectro
 * de radiofrecuencia. Pero a ese osciloscopio solo le llegaba audio desde
 * la rama de BANDA LATERAL (rtty_scope_feed() con s_ssb_dec), y APRS es el
 * unico modo digital que va en FM: su audio sale del discriminador. O sea
 * que el osciloscopio se quedaba sin una sola muestra y pintaba el hueco
 * vacio. En NFM a secas el espectro se mueve porque ahi digi_panel_active()
 * dice que no y no se cede el sitio - por eso el fallo solo salia en APRS.
 *
 * LA TASA. El osciloscopio tiene 12 kHz metidos en el hueso
 * (rtty_scope_hz_per_bin() = 12000/512), y el discriminador entrega a la
 * tasa de radiofrecuencia: 48 o 96 kHz segun el ajuste. Asi que aqui se
 * diezma por 4 u 8 antes de dar de comer. Promediando los N, no cogiendo
 * uno de cada N: el promedio es un filtro paso bajo de los pobres, y sin
 * el, todo lo que hay por encima de 6 kHz se dobla hacia abajo y aparece
 * como tonos que no existen justo en la zona que interesa mirar.
 *
 * Y lo que se ve al final son los dos tonos del AFSK -1.200 y 2.200 Hz-,
 * que es exactamente lo que sirve para saber si estas sintonizado.
 */
static void aprs_scope_feed(const float *x, uint32_t n)
{
    static float    s_suma;
    static uint16_t s_cuenta;
    float    lote[64];
    uint16_t m = 0U;
    uint32_t k;
    uint16_t dec = (uint16_t)(demod_am_active_fs_hz() / DEMOD_DEC_FS_HZ + 0.5f);
    float    inv_dec;

    if (dec < 1U) { dec = 1U; }

    /*
     * EL INVERSO, UNA VEZ Y NO TREINTA Y DOS - 10/10/2026.
     *
     * `dec` no cambia dentro del bloque, asi que la division tampoco. En el
     * Cortex-M4 una division en coma flotante son unos catorce ciclos y una
     * multiplicacion uno; con 256 muestras y dec = 8 salen 32 divisiones por
     * bloque, o sea unos 450 ciclos dentro de la interrupcion por una cuenta
     * que ya se sabia.
     *
     * Multiplicar por el inverso no da exactamente el mismo bit que dividir.
     * Esto alimenta el osciloscopio de sintonia -una imagen- y la diferencia
     * esta en el ultimo bit de un float; ahi no se ve.
     */
    inv_dec = 1.0f / (float)dec;

    for (k = 0U; k < n; k++) {
        s_suma += x[k];
        s_cuenta++;
        if (s_cuenta < dec) { continue; }
        lote[m] = s_suma * inv_dec;
        m++;
        s_suma = 0.0f;
        s_cuenta = 0U;
        if (m >= (uint16_t)(sizeof lote / sizeof lote[0])) {
            rtty_scope_feed(lote, m);
            m = 0U;
        }
    }
    if (m > 0U) { rtty_scope_feed(lote, m); }
}

/*
 * ======================================================================
 * LA CONTINUA SE QUITA DE LA I Y LA Q, NO DEL AUDIO - 11/10/2026
 * ======================================================================
 *
 * Esta cadena YA tenia un quitador de continua (s_dcb_x1/y1), pero esta en
 * el AUDIO, DETRAS del discriminador. Y ahi no sirve de nada contra esto,
 * porque lo que un offset en I/Q produce al otro lado NO es una continua
 * quitable: el discriminador saca arg(z[n] . conj(z[n-1])), y sumarle un
 * vector constante D a z no desplaza la salida, la TUERCE.
 *
 * LO QUE SE MIDIO (sim/wfm_dc.c, que mete muestras crudas por
 * demod_wfm_process_raw() igual que el codec). Offset fijo de 1.000
 * cuentas, bajando la portadora:
 *
 *   portadora  dc/portadora   tono recuperado   lo que no es el tono
 *     16000        6,2 %           25498              0,0 %
 *      2000       50,0 %           25536              0,0 %
 *      1000      100,0 %             187             98,8 %   <- se cae
 *       500      200,0 %             119             97,5 %
 *
 * Y con poca desviacion -un pasaje flojo- empieza a ensuciarse mucho
 * antes: al 50 % ya hay un 9,9 % de la salida que no es la senal.
 *
 * EL CORTE ESTA CLAVADO EN PORTADORA = OFFSET, y no es casualidad: cuando
 * |D| > |A|, el vector A.exp(j.fi) + D DEJA DE DAR LA VUELTA AL ORIGEN. Ya
 * no rota, solo se balancea, y el discriminador no tiene de donde sacar la
 * frecuencia. Es un umbral matematico duro, y el banco lo encontro solo.
 *
 * Traducido: una emisora cuya portadora quede por debajo del offset NO SE
 * PUEDE DEMODULAR. Que es exactamente lo que decia el aviso de la ganancia
 * del codec: subirla sube A y D se queda donde estaba.
 *
 * COMO SE QUITA. Una media MUY lenta de la I y de la Q, restada antes de
 * nada. Se acumula dentro del bucle del deinterleave, que ya recorre todas
 * las muestras, asi que son dos restas y dos sumas por muestra - nada al
 * lado del atan2 que esta cadena ya lleva por muestra.
 *
 * LA CONSTANTE DE TIEMPO ES LARGA A PROPOSITO: 1,4 segundos. El offset del
 * hardware es practicamente fijo, y la senal de FM tiene media cero en ese
 * plazo porque la portadora esta girando. Una constante corta se comeria
 * la portadora cuando la desviacion pasa por cero. Con 1,4 s haria falta
 * que una emisora se quedara sin modular ni piloto mas de un segundo para
 * que esto la tocara, y eso en radiodifusion no pasa.
 *
 * NO LLEVA INTERRUPTOR. Con offset cero resta cero: no hay nada que
 * apagar, y un interruptor seria un sitio mas donde quedarse en la
 * posicion mala.
 */
/*
 * Lo que este quitador esta restando ahora mismo, en cuentas del
 * convertidor. Publicado a proposito: si sale cero, esta radio no tiene
 * offset y todo lo de arriba no hace nada; si sale un numero, ese numero
 * ES el suelo de sensibilidad de WFM - ninguna emisora con menos portadora
 * que esto se puede demodular. Mejor un numero que una suposicion.
 */
void demod_wfm_get_dc(float *dc_i, float *dc_q)
{
    if (dc_i != (float *)0) { *dc_i = s_wfm_dc_i; }
    if (dc_q != (float *)0) { *dc_q = s_wfm_dc_q; }
}

/*
 * Y LA MISMA ESTIMACION SIN TOPAR - 26/10/2026.
 *
 * La de arriba sale recortada a WFM_DC_TOPE, asi que cuando el tope esta
 * actuando devuelve el tope pase lo que pase y no se distingue "la fuga son
 * 512 cuentas" de "la fuga es mayor y no se sabe cuanto". Esta devuelve lo
 * que el lazo mide. La diferencia entre las dos es el residuo que se queda
 * sin corregir, y ese residuo es lo que le tuerce el angulo al
 * discriminador muestra a muestra.
 */
/*
 * ESCALAR LA ESTIMACION DE CONTINUA CUANDO CAMBIA LA GANANCIA DE ENTRADA.
 * 26/10/2026, revision a fondo de WFM.
 *
 * La fuga del convertidor escala con la ganancia del PGA, y la estimacion
 * la sigue con una constante de 1,37 s. Un escalon de 2 dB la deja
 * equivocada un 26 % durante ese tiempo, y con el automatico de
 * radiofrecuencia encendido hay un escalon cada tres segundos.
 *
 * Multiplicarla por el mismo factor es exacto y no cuesta transitorio: lo
 * que la hace util es que NO hay que volver a converger. Olvidarla seria
 * peor -ver sim/wfm_calienta.c, 130 ms de movimiento por escalon-.
 *
 * Se escala tambien el acumulador sin topar, para que el instrumento siga
 * diciendo la verdad.
 */
/*
 * Y CON LA INTERRUPCION CERRADA, que esto SI es lectura-modificacion-
 * escritura - 26/10/2026, misma revision.
 *
 * El resto de los olvidos de esta cadena son escrituras sueltas, y en un
 * solo nucleo sin sistema operativo una escritura de 32 bits del bucle
 * principal es atomica frente a la interrupcion: no hace falta cerrar nada
 * (ver tras_cambio_de_ganancia() en main.c, que es donde esta escrito el
 * razonamiento entero). Estas CUATRO no: cada "*=" es cargar, multiplicar y
 * guardar, y quien escribe los mismos cuatro flotantes es
 * demod_wfm_process_raw(), que corre en la interrupcion del DMA. Si cae
 * entre la carga y el guardado, su actualizacion de ese bloque se pierde.
 *
 * Cuatro multiplicaciones en coma flotante de precision simple son unos
 * veinte ciclos a 200 MHz: 0,1 us, frente a los 2.667 us del bloque. No es
 * el remedio caro contra la enfermedad barata del que habla main.c; aqui la
 * carrera existe de verdad y el remedio no se nota.
 */
/* Las dos de arriba, definidas mucho antes en el fichero porque
 * demod_wfm_mute_corto() tambien las necesita. */

/*
 * EL SUELO DEL RECORTE, O SEA LA FUGA QUE ESTA CADENA HA MEDIDO.
 *
 * Publicado por lo mismo que demod_wfm_get_dc_crudo(): con esto, lo que
 * resta el quitador deja de ser una suposicion. Si sale cero, este aparato
 * no tiene fuga de continua en VHF y el suelo no esta haciendo nada; si
 * sale un numero, ese numero es lo que el suelo permite restar por encima
 * de la fraccion de la portadora.
 */
float demod_wfm_get_fuga(void)
{
    return s_rf_fuga;
}

void demod_wfm_dc_escala(float g)
{
    if (!(g > 0.0f) || !(g < 1000.0f)) { return; }   /* ni NaN ni disparates */
    /*
     * Los CUATRO acumuladores de WFM, solo en FM ancha: fuera de ella no
     * los lee nadie, y al volver a entrar en el modo wfm_olvida_continua()
     * los pone a cero de todas formas. Escalarlos mientras tanto es cerrar
     * la interrupcion para no hacer nada, y con el automatico atacando cada
     * 50 ms en onda corta eso son veinte secciones criticas por segundo
     * regaladas.
     *
     * LA FUGA MEDIDA, EN CAMBIO, ESCALA SIEMPRE. En FM ancha nadie la
     * vuelve a medir mientras no haya modulacion, asi que si no se
     * escalase, el suelo del recorte seguiria valiendo lo que valia a la
     * ganancia de onda corta mientras el PGA esta clavado en el tope: 20 dB
     * de diferencia, un factor diez.
     *
     * Y EN LOS MODOS CON MEZCLADOR NO LA MIDE NADIE, que es justo por lo
     * que hay que escalarla tambien alli: s_rf_fuga se escribe en un solo
     * sitio, el bloqueador de continua de demod_wfm_process_raw(). Una
     * sesion entera de onda corta con el automatico moviendo el PGA le iria
     * multiplicando escalones encima sin que nadie la volviera a medir, y
     * al entrar en FM ancha entraria con el numero de la ultima vez
     * escalado por todo lo que haya pasado. Escalar es lo que mantiene ese
     * numero valiendo lo mismo en cuentas del convertidor.
     */
    {
        WFMDC_CIERRA();
        s_rf_fuga *= g;
        if ((demod_mode_t)s_mode == DEMOD_MODE_WFM) {
            s_wfm_dc_i       *= g;
            s_wfm_dc_q       *= g;
            s_wfm_dc_crudo_i *= g;
            s_wfm_dc_crudo_q *= g;
        }
        WFMDC_ABRE();
    }
}

void demod_wfm_get_dc_crudo(float *dc_i, float *dc_q)
{
    if (dc_i != (float *)0) { *dc_i = s_wfm_dc_crudo_i; }
    if (dc_q != (float *)0) { *dc_q = s_wfm_dc_crudo_q; }
}

/*
 * Y LO MISMO PARA LA CADENA DE AM, BANDA LATERAL Y NFM - 25/10/2026. Lo
 * que esta restandole a la I y a la Q antes de la bajada en frecuencia, o
 * sea la fuga del oscilador medida por la propia radio. Publicado por el
 * mismo motivo que el de arriba: un numero se puede mirar, y lo mide
 * sim/rf_dc.c. Ver el comentario largo de s_rf_dc_i.
 */
void demod_am_get_rf_dc(float *dc_i, float *dc_q)
{
    if (dc_i != (float *)0) { *dc_i = s_rf_dc_i; }
    if (dc_q != (float *)0) { *dc_q = s_rf_dc_q; }
}

/*
 * El discriminador de FM compartido -retrasar, conjugar, multiplicar y
 * sacar el angulo con atan2f(); la deduccion entera esta en la nota del
 * WFM de demod_am.h-. Se saco a una funcion aparte el 31/07/2026, al
 * añadir el NFM, para que el WFM y el NFM no llevaran dos copias del
 * mismo bucle que solo se diferencian en que buffers de I/Q lo alimentan
 * y que ganancia escala la salida. Usa y actualiza el estado
 * COMPARTIDO s_fm_i_prev y s_fm_q_prev -ver su propio comentario; no da
 * problemas porque el WFM y el NFM nunca estan activos a la vez-.
 * `i_buf` y `q_buf` solo se leen; `env` se escribe, y puede solaparse
 * sin problema con la memoria de `i_buf` o `q_buf` en quien llama,
 * porque esto nunca lee env[n] despues de haberlo escrito -el mismo
 * razonamiento sobre solapamiento que las demas llamadas a filtros en el
 * sitio de este fichero-.
 */
static void fm_discriminate(const float32_t *i_buf, const float32_t *q_buf,
                             float32_t *env, float32_t gain, uint32_t n_samples)
{
    float32_t i_prev = s_fm_i_prev;
    float32_t q_prev = s_fm_q_prev;
    uint32_t n;

    for (n = 0; n < n_samples; n++) {
        float32_t i_now = i_buf[n];
        float32_t q_now = q_buf[n];
        /* z[n]*conj(z[n-1]): re = I.I'+Q.Q', im = Q.I'-I.Q' */
        float32_t re = i_now * i_prev + q_now * q_prev;
        float32_t im = q_now * i_prev - i_now * q_prev;

        /*
         * rapido_atan2() y no atan2f() - 04/10/2026.
         *
         * Esta era la segunda de las dos llamadas por muestra que habia en
         * la interrupcion (la otra estaba en sam.c). Aqui cuesta 96.000
         * llamadas por segundo en NFM y 192.000 en WFM -512 muestras por
         * bloque a 192 kHz-, o sea un 10% y un 19% del presupuesto del
         * bloque en una sola linea.
         *
         * El error de la aproximacion son seis decimas de grado sobre un
         * angulo que luego se multiplica por la ganancia del discriminador y
         * se va al altavoz: queda muy por debajo del ruido del canal, y por
         * debajo tambien del rizado del propio filtro de audio.
         */
        env[n] = rapido_atan2(im, re) * gain;

        i_prev = i_now;
        q_prev = q_now;
    }
    s_fm_i_prev = i_prev;
    s_fm_q_prev = q_prev;
}

/*
 * WFM's OWN, SEPARATE processing path - added 05/08/2026, per the
 * project owner's separate-path decision, when WFM was reactivated
 * at its native 192kHz/512-sample rate while AM/SSB/NFM stayed at
 * 48kHz/128 samples in demod_am_process_raw() above. Registered as
 * the sdr_rx block hook (sdr_rx_set_block_hook()) ONLY while WFM is
 * the active mode - main.c swaps the hook (and the codec's own clock
 * registers, and sdr_rx's/gd32_i2s's block-size configuration) on
 * every mode transition into or out of WFM. demod_am_process_raw()
 * above is NEVER called while WFM is selected, and this function is
 * NEVER called otherwise - the two do not interleave.
 *
 * Mirrors the WFM-specific steps demod_am_process_raw() used to
 * contain before this split (deinterleave -> discriminate -> de-
 * emphasis -> audio LPF -> DC blocker -> AGC -> output), at
 * SDR_RX_BLOCK_SAMPLES_WFM (512) instead of SDR_RX_BLOCK_SAMPLES
 * (128), using WFM's own dedicated buffers/state (s_wfm_*) and its
 * own 192kHz-tuned constants (WFM_DCB_R, WFM_AGC_RELEASE_*) instead of
 * the 48kHz ones AM/SSB/NFM use. No down-mix, no channel filter, no
 * squelch, no NR - see demod_am.h's WFM note for why WFM never used
 * the first two even before this split, and squelch/NR were never
 * wired up for WFM either (see their own comments).
 */
void demod_wfm_process_raw(const int16_t *raw_interleaved)
{
    uint32_t n;
    uint8_t muted;
    uint8_t do_log;

    /*
     * *** 05/08/2026: parche puesto despues de agotar la investigacion
     * practica de la causa; ver el comentario de
     * sdr_rx_last_block_corrupted() ***. Un bloque que llego con
     * SPI_STAT_FERR puesto puede traer las muestras mal repartidas entre
     * canales: se tira entero en vez de meterlo por este discriminador,
     * que es sensible a la fase. Se sale a proposito ANTES de tocar
     * ningun estado de aqui abajo -la cuenta atras del silencio, los
     * contadores de diagnostico, el automatico de ganancia- para que el
     * siguiente bloque bueno siga exactamente donde lo dejo el anterior
     * bueno. El hueco de este bloque en el buffer de ping-pong de
     * transmision se queda simplemente con lo que ya tenia de la vuelta
     * anterior -a gd32_i2s_stream_write_half() no se le llama para este
     * bloque-, lo que repite unos 2,67 ms de audio ya reproducido en
     * lugar de dejar pasar uno corrupto: eso no se oye como fallo, al
     * contrario que soltar la salida del discriminador en crudo.
     */
    if (sdr_rx_last_block_corrupted()) {
        return;
    }

    /* El recorte de radiofrecuencia se mide DENTRO del deinterleave de aqui
     * abajo, que ya carga estas mismas muestras. Ver rf_clip_veredicto().
     * Sigue siendo sobre el bloque CRUDO y despues de la guarda de bloque
     * corrupto, que es lo que importaba: las muestras de un bloque con FERR
     * pueden estar cambiadas de canal y no serian una lectura de recorte. */

    muted = (s_wfm_mute_remaining > 0U) ? 1U : 0U;
    do_log = wfm_should_log_diag(); /* decide BEFORE incrementing below */

    if (muted) {
        s_wfm_mute_remaining--;
    }
    if (do_log) {
        debug_print_dec("demod_wfm: block# (muted=1/0 follows)", s_wfm_diag_count);
        debug_print_dec("demod_wfm: muted", (uint32_t)muted);
    }
    s_wfm_diag_count++; /* unconditional - see wfm_should_log_diag()'s comment */

    /*
     * Raw sample dump - added 05/08/2026 after AGC data looked fully
     * converged/reasonable on both sides of a switch (WFM and AM)
     * while the project owner still heard the exact same loud noise
     * and whistle, with no recognizable voice, as before any of the
     * AGC/mute fixes - meaning those fixes aren't the issue. min/max
     * alone can't distinguish real signal from scrambled-but-
     * plausible-magnitude noise (e.g. an I2S word-select/frame
     * alignment glitch on re-enable would produce exactly that: bit-
     * shifted samples that still fall in a "normal" numeric range but
     * carry no real waveform). Dumping the actual sequential raw I/Q
     * values - only at block 0 of each entry, only when logging - is
     * the next thing needed to tell "genuinely bad samples" apart
     * from "fine samples, something else is wrong downstream".
     */
    if (do_log && s_wfm_diag_count == 1U) {
        for (n = 0; n < 8U; n++) {
            debug_print_dec_signed_local("demod_wfm: raw I", (int32_t)raw_interleaved[2U * n]);
            debug_print_dec_signed_local("demod_wfm: raw Q", (int32_t)raw_interleaved[2U * n + 1U]);
        }
    }

    {
    float dcb_x1 = s_wfm_dcb_x1;
    float dcb_y1 = s_wfm_dcb_y1;
    float peak = s_wfm_agc_peak;
    uint32_t cyc_start = DWT->CYCCNT;

    /* 0a. Deinterleave - same plain-cast, no-normalization convention
     * as demod_am_process_raw()'s own step 0a, y con el recorte dentro por
     * lo mismo: en WFM eran 1.024 enteros de pasada extra. */
    {
        uint32_t hits = 0U;
        /* La continua que se resta es la de ANTES de este bloque, y la
         * media que se acumula es la del bloque CRUDO. Separar las dos
         * cosas es lo que hace que esto sea una estimacion directa y no un
         * lazo realimentado: converge a la media de la entrada, y la media
         * de una portadora de FM que gira es cero. Ver WFM_DC_ALFA. */
        float32_t dci = s_wfm_dc_i;
        float32_t dcq = s_wfm_dc_q;
        float32_t sum_i = 0.0f;
        float32_t sum_q = 0.0f;
        float32_t s_m2  = 0.0f;
        float32_t s_mad = 0.0f;

        for (n = 0; n < SDR_RX_BLOCK_SAMPLES_WFM; n++) {
            int16_t vi = raw_interleaved[2U * n];
            int16_t vq = raw_interleaved[2U * n + 1U];
            float32_t fi = (float32_t)vi;
            float32_t fq = (float32_t)vq;
            hits += rf_clip_una(vi);
            hits += rf_clip_una(vq);
            /* El recorte se mide sobre la muestra CRUDA, arriba: el
             * recorte es del convertidor, y restarle la continua antes de
             * mirarlo seria medir el recorte de otra cosa. */
            sum_i += fi;
            sum_q += fq;
            {
                float32_t m2 = fi * fi + fq * fq;
                float32_t d  = m2 - s_wfm_p_ant;

                s_m2 += m2;
                /* fabsf() y no un ternario: GCC saca una sola vabs.f32, y el
                 * ternario saca vcmpe + vmrs APSR_nzcv + it + vnegmi, que son
                 * cuatro instrucciones POR MUESTRA y una de ellas para el
                 * cauce del Cortex-M4. Medido: 2.048 instrucciones de mas por
                 * bloque, el 2,5 % del presupuesto, por escribirlo mal. */
                s_mad += fabsf(d);
            }
            s_wfm_i_buf[n] = fi - dci;
            s_wfm_q_buf[n] = fq - dcq;
        }
        /*
         * ==============================================================
         * CUANTA CONTINUA HAY ENCIMA, SACADA DE LA ENVOLVENTE
         * 26/10/2026, sexta vuelta de la revision a fondo. Y esta vez el
         * numero sale de una medida que NO comparte raiz con lo que se va
         * a recortar, que era el fallo de las cinco anteriores.
         * ==============================================================
         *
         * La FM es de envolvente constante. Si encima de la portadora A
         * hay una continua D, el modulo al cuadrado vale
         *
         *     |v|^2  =  A^2 + D^2 + 2*A*D*cos(fase)
         *
         * y la fase barre toda la vuelta con cualquier modulacion. O sea
         * que de ESE renglon salen dos numeros:
         *
         *     P = media de |v|^2            = A^2 + D^2
         *     Q = A*D                       (de la desviacion del rizado)
         *
         * y con P y Q se despeja la PAREJA {A, D}: son las raices de
         * x^4 - P*x^2 + Q^2 = 0. Cual de las dos es la continua lo dice el
         * promedio complejo de la entrada, que vale D mas el residuo J0 de
         * la portadora: se elige la raiz que se le parezca.
         *
         * POR QUE LA DESVIACION ABSOLUTA Y NO LA VARIANZA: la varianza es
         * E[x^2] - E[x]^2, y aqui esas dos cantidades son casi iguales, asi
         * que en coma flotante de precision simple la resta se come todas
         * las cifras. La desviacion absoluta media no resta nada grande de
         * nada grande. Para un coseno vale 2*A*D*(2/pi), de ahi el pi/4.
         *
         * Y POR QUE ESTO Y NO EL MAXIMO MENOS EL MINIMO, que era la version
         * de la quinta vuelta: los extremos de 512 muestras los fija EL
         * RUIDO, que los separa unas 6,6 sigmas. Con un ruido del 0,8 % de
         * la portadora -recepcion normal con el PGA al tope- aquella puerta
         * se abria sola y el quitador se ponia a restar el residuo de la
         * propia emisora: medido, 8 a 21 % de distorsion. Una media sobre
         * 512 muestras no tiene ese problema: el ruido entra como 1,13
         * sigmas en vez de 6,6 y ademas entra EN EL NUMERO, no en la
         * decision, asi que lo peor que hace es dejar restar un pelo de mas.
         *
         * La puerta de Q/P es lo unico que queda de decision, y separa las
         * dos cosas que de verdad hay que separar: una portadora QUIETA sin
         * continua da Q/P del orden del ruido, y una continua de verdad
         * -aunque sea mayor que la portadora- da Q/P del orden de 0,3.
         */
        {
            float32_t P = s_m2  * (1.0f / (float32_t)SDR_RX_BLOCK_SAMPLES_WFM);
            float32_t Q = s_mad * (0.7853982f / (float32_t)SDR_RX_BLOCK_SAMPLES_WFM);
            /*
             * Y SOLO SI EL NIVEL NO ACABA DE CAMBIAR. La desviacion se mide
             * contra la media del bloque ANTERIOR, asi que en cuanto el
             * nivel da un salto -mover el dial de una local a una emisora
             * floja- esa desviacion es el salto y no el rizado, y el numero
             * que sale no significa nada. Un bloque de lenteja: en el
             * siguiente la referencia ya es la buena. Medido en
             * sim/wfm_silencio.c, que es donde se vio.
             */
            float32_t salto = P - s_wfm_p_ant;

            if (salto < 0.0f) { salto = -salto; }
            s_wfm_p_ant = P;
            s_wfm_dc_est = 0.0f;
            s_wfm_hay_dc = 0U;
            if ((P > 1.0f) && (Q > (WFM_DC_PUERTA * P))
                && (salto < (WFM_DC_SALTO * P))) {
                float32_t disc = P * P - 4.0f * Q * Q;
                float32_t r, ma, mb, mc;

                if (disc < 0.0f) { disc = 0.0f; }
                r  = sqrtf(disc);
                ma = sqrtf(0.5f * (P + r));    /* el mayor de los dos */
                mb = sqrtf(0.5f * (P - r));    /* y el menor */
                mc = sqrtf(s_wfm_dc_crudo_i * s_wfm_dc_crudo_i
                         + s_wfm_dc_crudo_q * s_wfm_dc_crudo_q);
                /*
                 * CUAL DE LAS DOS RAICES ES LA CONTINUA: LA QUE SE PARECE
                 * AL PROMEDIO COMPLEJO. Y SOLO ESO.
                 *
                 * AQUI HABIA UN ATAJO POR TAMAÑO, Y ERA UN FALLO GORDO -
                 * 26/10/2026, duodecima vuelta de la revision a fondo.
                 *
                 * Decia: "si una raiz es cuatro veces la otra, la grande es
                 * la portadora y la pequeña la continua". Eso solo es
                 * cierto cuando la portadora es la grande. Cuando la
                 * CONTINUA es la grande -que es justo el caso para el que
                 * nacio todo esto, una emisora floja encima de un
                 * desplazamiento- la regla se cumple al reves y devuelve LA
                 * AMPLITUD DE LA EMISORA como si fuera la fuga. Entonces el
                 * quitador le resta a la emisora su propia portadora y la
                 * emisora desaparece.
                 *
                 * Medido, continua de 1.600 cuentas, beta 10, tono de 1 kHz,
                 * mirando el audio que sale:
                 *
                 *     continua/portadora   tono    basura
                 *            4,0          12.518    0,55 %
                 *            5,0              20   99,91 %   <- acantilado
                 *            6,3              17   99,88 %
                 *
                 * No es una degradacion suave: entre 4 y 5 la emisora pasa
                 * de oirse bien a no oirse. Quitando el atajo, las mismas
                 * dos casillas dan 12.519 con 0,50 % y 12.518 con 0,46 %.
                 *
                 * Y lo que el atajo decia defender -una portadora casi sin
                 * modular, que tambien vive en continua y por tanto se
                 * parece al promedio complejo- ya no hace falta
                 * defenderlo: eso lo cierra la puerta de Q/P. Comprobado
                 * barriendo beta de 0,05 a 5 contra ruido del 0 al 10 % sin
                 * continua ninguna: con atajo y sin el, se resta 0,0 en las
                 * cuarenta y dos casillas. El atajo era de cuando la puerta
                 * estaba en 0,03, y se quedo aqui cuando subio a 0,15.
                 *
                 * NOTA DE ALCANCE. La puerta pide Q > 0,15*P, o sea
                 * A*D > 0,15*(A^2+D^2), que se cumple mientras las dos
                 * esten dentro de un factor 6,7. Fuera de ahi el estimador
                 * calla y no se resta nada, que es lo correcto: una emisora
                 * 16 dB por debajo del desplazamiento no se saca de ningun
                 * sitio.
                 */
                s_wfm_dc_est = (fabsf(ma - mc) < fabsf(mb - mc)) ? ma : mb;
                s_wfm_hay_dc = 1U;
            }
        }
        rf_clip_veredicto(hits);

        sum_i *= (1.0f / (float32_t)SDR_RX_BLOCK_SAMPLES_WFM);
        sum_q *= (1.0f / (float32_t)SDR_RX_BLOCK_SAMPLES_WFM);
        /* Si la fase ha barrido, este bloque cuenta como audio. Ver
         * WFM_AUDIO_BARRE, que es donde esta la cuenta. */
        if ((sum_i * sum_i + sum_q * sum_q)
            < (WFM_AUDIO_BARRE * s_m2 * (1.0f / (float32_t)SDR_RX_BLOCK_SAMPLES_WFM))) {
            s_wfm_hubo_audio = 1U;
        }
        {
            float32_t a = WFM_DC_ALFA;
            /*
             * Y SOLO SI LA PUERTA SE HA ABIERTO ESTE BLOQUE - 26/10/2026,
             * duodecima vuelta de la revision a fondo.
             *
             * El promedio complejo de la entrada vale D mas lo que la
             * portadora deje sin promediarse, o sea A*<e^{j fase}>. Ese
             * segundo termino solo es pequeño si la fase BARRE LA VUELTA
             * dentro del bloque. Cuando la emisora se calla -el hueco
             * entre canciones, la pausa del locutor, el identificativo- la
             * fase se queda quieta y el promedio deja de ser la continua:
             * pasa a ser la continua MAS LA PORTADORA ENTERA.
             *
             * Y como el acumulador tiene 1,37 s de constante, basta un
             * hueco de canción para que se vaya. Medido, portadora de
             * 2.000 cuentas con una continua de verdad de 600 en la I:
             *
             *     hueco    |crudo|   angulo    basura al volver
             *     0,00 s     139,8   -35,0        0,29 %
             *     0,80 s     592,5  +138,0        1,42 %
             *     1,49 s     957,9  +138,5        1,08 %
             *     5,87 s   1.487,1  +138,8        0,87 %
             *
             * La continua de verdad esta en 0 grados. Tras seis segundos
             * de hueco el vector que la radio cree que es la fuga apunta a
             * 139 grados de donde deberia y pesa el doble: lo que se resta
             * ya no es la fuga, es un trozo de la portadora girado.
             *
             * La puerta es justamente el certificado que falta, porque
             * Q = A*D solo sale grande si la envolvente riza, y la
             * envolvente solo riza si la fase barre. Con el acumulador
             * atado a ella, el hueco no mueve nada: las mismas seis
             * casillas dan 139,8 y -35,0 grados las seis, y la basura se
             * queda entre 0,20 y 0,29 %.
             *
             * DE PASO ARREGLA UNA RADIO SIN FUGA NINGUNA. Alimentandose de
             * todos los bloques, el acumulador acababa valiendo el residuo
             * J0 de la propia emisora: medido en sim/wfm_tope.c, con el
             * offset a CERO la radio decia restar 152 cuentas y la
             * distorsion salia 0,32 %. Atado a la puerta resta 0,0 y la
             * distorsion baja a 0,08 %.
             */
            /*
             * AQUI HABIA UN SEGUNDO ACUMULADOR, Y SOBRABA - 26/10/2026,
             * quinta vuelta de la revision a fondo.
             *
             * s_wfm_dc_i/q se alimentaban con el mismo paso que el crudo y
             * despues se recortaban, o sea que eran "el crudo, pero con
             * memoria de haber estado topado". Y esa memoria hacia daño:
             * mientras el tope valia cero -los primeros bloques, hasta que
             * la fuga esta medida- el acumulador se quedaba clavado en
             * cero, y cuando el tope se abria tenia que volver a converger
             * desde cero con la constante de 1,37 s. Medido en
             * sim/wfm_dc.c: la emisora debil contra el offset tardaba casi
             * cuatro segundos en limpiarse en vez de dos.
             *
             * Ahora lo que se resta se DERIVA del crudo en cada bloque,
             * recortandolo. Es lo mismo que habia pero sin la memoria del
             * recorte: el tope sigue acotando exactamente igual lo que se
             * resta, y en cuanto se abre, lo que se resta ya esta donde
             * tiene que estar.
             */
            /*
             * EL CRUDO LLEVA SU PROPIO ACUMULADOR, Y NO ES UN DETALLE.
             *
             * La primera version de esto copiaba aqui s_wfm_dc_i, que es
             * el estado PERSISTENTE y que el recorte de abajo pisa. O sea
             * que al entrar en el bloque siguiente ya venia topado, y el
             * "crudo" salia siendo tope mas un paso de alfa: con una fuga
             * de verdad de 10.000 cuentas el renglon decia "mide 2065,
             * quita 2049". El instrumento daba el veredicto AL REVES justo
             * en el caso para el que se hizo.
             *
             * Con acumulador propio -que se alimenta de si mismo y no se
             * recorta nunca- mide lo que hay.
             */
            if (s_wfm_hay_dc) {
                if (s_wfm_dc_n < 512U) {
                    s_wfm_dc_n++;
                    a = 1.0f / (float32_t)s_wfm_dc_n;  /* media corriente */
                }
                s_wfm_dc_crudo_i += a * (sum_i - s_wfm_dc_crudo_i);
                s_wfm_dc_crudo_q += a * (sum_q - s_wfm_dc_crudo_q);
            }
            /*
             * OJO AL ALCANCE DE LA GUARDA: envuelve el ACUMULADOR y nada
             * mas. El tope de aqui abajo tiene que seguir corriendo en
             * todos los bloques, porque lo que se resta se DERIVA del
             * crudo en cada uno (ver el comentario de la quinta vuelta un
             * poco mas arriba): si se parase tambien, volveria la memoria
             * del recorte que aquella vuelta quito, y con ella los casi
             * cuatro segundos que tardaba en limpiarse la emisora debil
             * contra el offset.
             */
            /*
             * LA ESTIMACION SIN TOPAR, QUE ES LO QUE NO SE PODIA VER -
             * 26/10/2026, revision a fondo de WFM.
             *
             * El tope de abajo hace su trabajo, pero tiene un efecto
             * secundario que deja ciego al unico instrumento que hay:
             * demod_wfm_get_dc() devolvia el valor YA TOPADO, o sea el tope
             * exactos tanto si la fuga son 600 cuentas como si son 8.000.
             * Y su propio comentario dice que ese numero "ES el suelo de
             * sensibilidad de WFM" - que es verdad justo mientras no este
             * saturado, y no habia forma de saber si lo estaba.
             *
             * Asi que se guarda aparte lo que el lazo cree de verdad,
             * ANTES de recortarlo. Si los dos coinciden, el tope no esta
             * tocando nada; si no, la diferencia es lo que esta cadena se
             * esta dejando sin corregir, que es exactamente el residuo que
             * le tuerce el angulo al discriminador.
             */
            /* EL TOPE, que es lo que hace que esto sea seguro. Ver su
             * comentario delante de fm_discriminate(). */
            {
                /*
                 * EL MENOR DE LOS DOS... PERO CON SUELO, Y EL SUELO HACE
                 * FALTA - 26/10/2026, al medirlo.
                 *
                 * Con el tope solo proporcional, una emisora MUY floja se
                 * queda sin correccion ninguna: con 120 cuentas de
                 * portadora el tope sale a 48 y la fuga de 300 no se puede
                 * quitar. Y ese es justo el caso para el que nacio todo
                 * esto el 11/10/2026 -"emisora debil contra un offset"-,
                 * asi que su banco se puso rojo en cuanto se quito el
                 * numero absoluto.
                 *
                 * O sea que hacen falta los tres: un SUELO, que es lo
                 * que de verdad hay que poder restar; un TECHO absoluto,
                 * que es lo mas que tiene sentido restarle a nada; y
                 * entre ellos LA FRACCION de la portadora, que es la que
                 * protege a las medianas sin atar a las fuertes.
                 *
                 * El suelo ya NO es un numero inventado: es s_rf_fuga,
                 * que esta cadena se mide sola mientras hay modulacion.
                 * Ver su comentario, que cuenta lo que costaba el 512 de
                 * antes, y el bloqueador de continua, que es donde se
                 * mide.
                 *
                 * Y UNA ADVERTENCIA PARA EL QUE VENGA A TOCAR LA
                 * FRACCION: s_sig_peak se mide DESPUES de haber restado
                 * la continua (ver el medidor de S, unas lineas mas
                 * abajo), asi que esto es un lazo cerrado. El punto fijo
                 * de t = F*(A - t) es t = A*F/(1+F), o sea que con F =
                 * 0,40 lo que se resta de verdad es el 28,6 % de la
                 * portadora, no el 40 %. Medido, clavado en 2/7, en
                 * sim/wfm_revision.c y en sim/wfm_silencio.c. La tabla de
                 * arriba -el 51 % y el 68 % se portan bien- se midio
                 * contra la portadora de verdad, asi que el margen real
                 * es todavia mayor que el que aquel razonamiento creia.
                 */
                /*
                 * ==========================================================
                 * SOLO SE QUITA LO QUE SE HA MEDIDO - 26/10/2026, quinta
                 * vuelta. Esto sustituye a la fraccion de la portadora, y
                 * hay que contar por que, porque la fraccion llevaba aqui
                 * desde el 11/10 y parecia lo prudente.
                 * ==========================================================
                 *
                 * El error de fondo era creer que el residuo de continua de
                 * una portadora de FM modulada es pequeño. Es el termino J0
                 * de Bessel, y J0 NO ES PEQUEÑO en el tramo de modulacion
                 * que mas suena: vale 0,40 en beta 3,8, 0,30 en beta 7 y
                 * 0,25 en beta 10, o sea desviaciones de 5 a 13 kHz con
                 * audio de 1 kHz, que es un pasaje tranquilo NORMAL. Solo
                 * es el 3,8 % con el composite entero, que es lo unico que
                 * median los dos barridos que fijaron la fraccion.
                 *
                 * Asi que una fraccion del 28,6 % de la portadora le da
                 * permiso al lazo para restar casi todo ese residuo. Y el
                 * residuo NO ES FUGA: es la emisora. Restarselo a la
                 * emisora es distorsionarla. Medido con el banco del propio
                 * arbol, sim/wfm_zumbido.c, fila de +-10 kHz:
                 *
                 *     tope  512   THD 0,57 %   H3 -66,3 dBc
                 *     tope 1024   THD 1,17 %   H3 -55,2 dBc
                 *     tope 2048   THD 2,43 %   H3 -46,8 dBc
                 *
                 * y con portadora de 12.000 y +-5 kHz, 7,66 %. La raya roja
                 * de ese banco es el 2 %. Aspereza permanente en voz floja
                 * y musica suave, EN CUALQUIER EMISORA Y SIN QUE LA RADIO
                 * TENGA FUGA NINGUNA.
                 *
                 * La regla nueva es la que deberia haber sido desde el
                 * principio: se resta LA FUGA MEDIDA y nada mas. En una
                 * radio sin fuga, s_rf_fuga vale cero y aqui no se resta
                 * nada -que es exactamente lo correcto: no hay nada que
                 * quitar-. En una radio con fuga vale la fuga. Y el techo
                 * absoluto sigue siendo el ultimo seguro.
                 *
                 * Ver s_rf_fuga: se mide como el MINIMO de lo que da el
                 * lazo sin topar, que es lo que separa la fuga -constante-
                 * del residuo de la emisora -que cambia con el programa y
                 * pasa por cero cada vez que beta cruza un cero de J0-.
                 */
                float32_t t = s_rf_fuga;

                float32_t m;

                if (t > (float32_t)WFM_DC_TOPE)  { t = (float32_t)WFM_DC_TOPE; }
                s_wfm_dc_i = s_wfm_dc_crudo_i;
                s_wfm_dc_q = s_wfm_dc_crudo_q;
                /*
                 * Y SE TOPA EL VECTOR, NO CADA EJE - 26/10/2026, tercera
                 * vuelta de la revision a fondo.
                 *
                 * Topar la I y la Q por separado deja pasar hasta t*raiz(2)
                 * en la diagonal, un 41 % mas de lo que el numero dice. Lo
                 * que se le resta a la portadora es el MODULO, no cada eje,
                 * asi que el tope tiene que ser del modulo o el numero no
                 * significa lo que dice su comentario. Medido en
                 * sim/wfm_calienta.c: con el tope por ejes, el primer bloque
                 * tras un olvido restaba 1.193 de una portadora de 2.000
                 * -el 60 %- cuando la fraccion decia 28,6 %.
                 *
                 * Una raiz y dos multiplicaciones por bloque, y solo cuando
                 * el tope muerde.
                 */
                m = sqrtf(s_wfm_dc_i * s_wfm_dc_i + s_wfm_dc_q * s_wfm_dc_q);
                if (m > t) {
                    float32_t k = t / m;
                    s_wfm_dc_i *= k;
                    s_wfm_dc_q *= k;
                }
            }
        }
    }

    /* 0b. Pre-discriminator channel filter (IFBW), NARROW only - see
     * WFM_IFBW_NARROW_COEFFS' comment. WIDE (default) skips this
     * entirely: zero extra ISR cycles, byte-for-byte the same signal
     * path as before this control existed. */
    if (s_wfm_ifbw == WFM_IFBW_NARROW) {
        arm_biquad_cascade_df1_f32(&s_wfm_ifbw_i_inst, s_wfm_i_buf, s_wfm_i_buf, SDR_RX_BLOCK_SAMPLES_WFM);
        arm_biquad_cascade_df1_f32(&s_wfm_ifbw_q_inst, s_wfm_q_buf, s_wfm_q_buf, SDR_RX_BLOCK_SAMPLES_WFM);
    }

    /*
     * S-METER EN WFM - 22/09/2026. En WFM marcaba S0 todo el rato.
     *
     * Porque no lo actualizaba NADIE. s_sig_peak solo se escribia en
     * demod_am_process_raw(), que es el camino de AM/USB/LSB/NFM; WFM tiene
     * su propio camino y nunca pasaba por ahi, asi que el medidor se quedaba
     * en el 0 del arranque para siempre. El comentario de
     * demod_am_get_signal_peak() ya lo decia ("WFM has its own separate
     * S-meter path") - pero ese otro camino, s_wfm_agc_peak, sigue el
     * AUDIO de salida del discriminador, que en FM no dice nada del nivel de
     * RF: la FM es de envolvente constante, una emisora fuerte y una debil
     * dan la misma amplitud de audio y lo que cambia es el ruido. Usar eso
     * de S-metro habria sido peor que no tener ninguno, porque marcaria
     * segun lo que se este emitiendo en ese momento.
     *
     * Asi que se mide donde toca y donde lo mide el resto de modos: el
     * modulo |I+jQ| de la senal compleja ya filtrada de canal, ANTES del
     * discriminador. Mismo punto de la cadena, mismas unidades (las dos
     * ramas parten del entero de 16 bits del ADC convertido a float sin
     * normalizar), asi que la calibracion del medidor vale igual en WFM que
     * en los demas.
     *
     * Se guarda el pico al CUADRADO y se hace UNA raiz por bloque en vez de
     * 512: el bloque de WFM es el doble de largo que el de AM y esto va
     * dentro de la ISR. Para que la caida siga siendo la misma en dB por
     * segundo, la constante de relajacion se eleva tambien al cuadrado
     * (pico *= r por muestra equivale a pico2 *= r*r), y se usa la de WFM,
     * que es la que esta ajustada a 192 kHz. Va antes del reparto por perfil
     * de AGC para que tambien funcione en MANUAL.
     */
    {
        float sp2 = s_sig_peak * s_sig_peak;
        float r2  = s_wfm_agc_release * s_wfm_agc_release;

        for (n = 0; n < SDR_RX_BLOCK_SAMPLES_WFM; n++) {
            float m2 = s_wfm_i_buf[n] * s_wfm_i_buf[n]
                     + s_wfm_q_buf[n] * s_wfm_q_buf[n];
            sp2 *= r2;
            if (m2 > sp2) { sp2 = m2; }
        }
        s_sig_peak = sqrtf(sp2);
    }

    /* 1. Discriminate - delay-and-conjugate-multiply, straight on the
     * RAW (unfiltered unless IFBW NARROW just applied above, un-down-
     * mixed) I/Q, at the full 192kHz rate - see demod_am.h's WFM note
     * for the full derivation and why atan2f() rather than
     * arm_atan2_f32() here. */
    fm_discriminate(s_wfm_i_buf, s_wfm_q_buf, s_wfm_env, WFM_DISC_GAIN, SDR_RX_BLOCK_SAMPLES_WFM);

    if (do_log) {
        float mn = s_wfm_env[0], mx = s_wfm_env[0];
        for (n = 1; n < SDR_RX_BLOCK_SAMPLES_WFM; n++) {
            if (s_wfm_env[n] < mn) { mn = s_wfm_env[n]; }
            if (s_wfm_env[n] > mx) { mx = s_wfm_env[n]; }
        }
        debug_print_dec_signed_local("demod_wfm: [1] raw discriminator min", (int32_t)mn);
        debug_print_dec_signed_local("demod_wfm: [1] raw discriminator max", (int32_t)mx);
    }

    /* 2. El bloqueador de continua, con estado propio -s_wfm_dcb_x1 e
     * y1- y coeficiente propio -WFM_DCB_R, ajustado para 192 kHz, ver su
     * comentario-. *** ARREGLO DEL 05/08/2026 ***: esto TIENE que correr
     * justo aqui, inmediatamente despues del discriminador y ANTES del
     * desenfasis y del paso bajo de audio de mas abajo. El primer
     * borrador de esta funcion lo tenia DESPUES de esas dos etapas, lo
     * que no coincide con la cadena de WFM original ya validada antes de
     * la migracion -discriminar, bloquear la continua, desenfasis, paso
     * bajo- y es el principal sospechoso del aviso de que la WFM sonaba
     * como una NFM, una vez que se confirmo que el reloj estaba
     * bien (BCLK = 6,144 MHz y WCLK = 192 kHz, medidos). El desenfasis
     * es el mismo un paso bajo, asi que correrlo antes del bloqueador de
     * continua deja que la desviacion de continua que saca el
     * discriminador se quede dentro de la señal -y se mezcle con el
     * estado interno de dos etapas mas de filtro- durante un bloque
     * entero de mas antes de que se quite, en vez de arrancarla de
     * inmediato como hace el diseño validado. */
    {
        for (n = 0; n < SDR_RX_BLOCK_SAMPLES_WFM; n++) {
            float y = s_wfm_env[n] - dcb_x1 + WFM_DCB_R * dcb_y1;
            dcb_x1 = s_wfm_env[n];
            dcb_y1 = y;
            s_wfm_env[n] = y;
        }
        /*
         * ==============================================================
         * Y DE AQUI SALE LA FUGA, MEDIDA EN FM ANCHA Y SIN AMBIGUEDAD
         * 26/10/2026, quinta vuelta de la revision a fondo. Van tres
         * intentos y los dos primeros estan contados abajo, porque los dos
         * parecian razonables.
         * ==============================================================
         *
         * El recorte de arriba resta EXACTAMENTE la fuga medida, asi que
         * de este numero depende todo. Y medirlo en FM ancha parece
         * imposible, porque aqui la portadora tambien vive en continua.
         *
         * Lo que lo hace posible son dos cosas:
         *
         *   1. EL RIZADO DE LA ENVOLVENTE dice si hay continua encima.
         *      La FM es de envolvente constante; sumarle una continua la
         *      pone a pasear. Ver s_wfm_hay_dc, que se calcula en el
         *      medidor de S de mas arriba. Si no hay rizado no hay nada
         *      que medir, y entonces no se mide: asi una emisora limpia
         *      -modulada o callada- no puede ensuciar el numero.
         *   2. EL MINIMO separa la fuga del residuo de la emisora. Lo que
         *      da el lazo sin topar es "fuga + J0(beta) * portadora", y el
         *      segundo termino CAMBIA con el programa: J0 pasa por cero
         *      cada vez que beta cruza 2,4, 5,5, 8,65... En esos instantes
         *      lo que mide el lazo ES la fuga, exacta. La fuga es lo unico
         *      constante, asi que es el minimo.
         *
         * LOS DOS INTENTOS DE ANTES, para que no se repitan:
         *
         *   - el primero guardaba la media de lo medido. Una emisora local
         *     dejaba el suelo en cientos de cuentas -su propio J0- y se lo
         *     comia a la emisora floja que sintonizaras detras: medido, el
         *     92 % de la portadora de una de 600 cuentas.
         *   - el segundo le descontaba un 10 % del pico, creyendo que J0
         *     valia como mucho un 3,8 %. J0 vale 0,40 en beta 3,8 y 0,25
         *     en beta 10, que son desviaciones de 5 a 13 kHz: un pasaje
         *     tranquilo normal. Con portadora de 12.000 el suelo se iba a
         *     2.730 en una radio SIN FUGA NINGUNA.
         *   - y la puerta de los dos era "hay modulacion", medida por la
         *     desviacion que sale del discriminador. Esa puerta se cierra
         *     justo cuando la continua es MAYOR que la portadora, porque
         *     entonces el vector no da la vuelta al origen y la
         *     desviacion que sale es pequeña. O sea que se cerraba en el
         *     unico caso para el que todo esto existe.
         */
        /*
         * OCHO BLOQUES, NO SESENTA Y CUATRO - 26/10/2026, quinta vuelta.
         * El acumulador de arriba arranca con media corriente (alfa = 1/n),
         * asi que ya vale algo desde el primer bloque; los 64 de la primera
         * version eran prudencia de mas y costaban caro. Mientras el suelo
         * no esta medido no se resta NADA, y con una continua del tamaño de
         * la portadora eso significa que el vector pasa por el origen y el
         * discriminador suelta picos enormes que le cargan el automatico de
         * audio. Medido en sim/wfm_dc.c: con 64 bloques de espera, el
         * automatico tardaba casi dos segundos en soltar lo que se tragaba
         * en los primeros 170 ms.
         */
        if (s_wfm_dc_n >= 8U) {
            float32_t f = s_wfm_dc_est;

            /*
             * MINIMO CON VENTANA: baja al instante y sube solo al cerrar
             * la ventana, con el menor de lo que haya habido en ella.
             *
             * Bajar deprisa es seguro -restar de menos nunca rompe nada- y
             * subir despacio es lo que impide que un transitorio, o un
             * beta que pase cerca de un maximo de J0, deje el suelo alto.
             * La ventana son WFM_FUGA_VENTANA bloques, la misma constante
             * de tiempo que el estimador: cuando el uno se ha enterado de
             * un cambio, el otro tambien.
             *
             * Y solo cuentan los bloques con rizado: ver s_wfm_hay_dc. Si
             * en toda la ventana no hubo ninguno -emisora limpia, o
             * callada- no se toca nada y se conserva lo ultimo medido.
             */
            if (s_wfm_hay_dc) {
                if (f < s_wfm_fuga_cand) { s_wfm_fuga_cand = f; }
                if ((s_rf_fuga_n == 0U) || (f < s_rf_fuga)) {
                    s_rf_fuga_n = 1U;
                    s_rf_fuga = f;
                }
            }
            s_wfm_fuga_vent++;
            if (s_wfm_fuga_vent >= WFM_FUGA_VENTANA) {
                s_wfm_fuga_vent = 0U;
                if (s_wfm_fuga_cand < 3.0e38f) {
                    s_rf_fuga = s_wfm_fuga_cand;
                    s_rf_fuga_n = 1U;
                } else if (s_wfm_hubo_audio) {
                    /*
                     * Y SI EN TODA LA VENTANA NO HUBO NADA QUE MEDIR, EL
                     * SUELO SE CAE - 26/10/2026, septima vuelta.
                     *
                     * Aqui no habia rama: el numero se conservaba. Y la
                     * puerta no se abre nunca en una emisora limpia, asi
                     * que lo medido en un canal ruidoso se quedaba clavado
                     * PARA SIEMPRE y se lo restaba despues a la emisora
                     * buena. Medido: pasar por un canal vacio con ruido y
                     * quedarse en una local dejaba la local al 7,9 % de
                     * distorsion indefinidamente.
                     *
                     * La puerta cerrada una ventana entera significa "aqui
                     * no hay continua que merezca la pena", y eso es una
                     * medida, no una falta de medida. A la CUARTA PARTE
                     * cada vez: en cuatro ventanas -cinco segundos y
                     * medio- no queda nada. (El comentario decia "a la
                     * mitad" y el codigo dice 0,25; corregido el
                     * 26/10/2026, duodecima vuelta, para que el siguiente
                     * que venga a ajustar la velocidad de caida lea lo
                     * mismo en los dos sitios.)
                     */
                    s_rf_fuga *= 0.25f;
                }
                /*
                 * PERO SOLO SI HUBO AUDIO EN LA VENTANA. Una emisora
                 * CALLADA no dice nada: su portadora quieta con una
                 * continua encima da un vector estatico, sin rizado, y eso
                 * se parece a "no hay continua" tanto como a "no se puede
                 * saber". Tirar el numero ahi seria perderlo en cada hueco
                 * de programa, que es justo cuando el residuo que quede sin
                 * quitar mas se nota al volver el audio.
                 *
                 * El aviso de que hay audio es que la fase de la
                 * portadora haya barrido, que se mide arriba con el
                 * promedio complejo contra P. Ver WFM_AUDIO_BARRE.
                 */
                s_wfm_hubo_audio = 0U;
                s_wfm_fuga_cand = 3.4e38f;
            }
        }
    }

    /*
     * 2b. EL RDS SE PINCHA AQUI, y el sitio es lo importante. Lo que hay en
     * s_wfm_env[] en este punto es la señal MULTIPLEX entera, tal y como sale
     * del discriminador: audio, piloto de 19 kHz, estereo y la subportadora
     * de datos a 57 kHz. Dos lineas mas abajo entra la deenfasis, que es un
     * paso bajo, y despues el filtro de audio de 15 kHz: cualquiera de los
     * dos deja los 57 kHz en nada. O se coge aqui o no se coge.
     *
     * Solo cuesta algo si el RDS esta encendido; apagado, esto es una
     * comparacion por bloque. Ver User/rds.h.
     */
    if (rds_activo()) {
        rds_feed(s_wfm_env, SDR_RX_BLOCK_SAMPLES_WFM);
    }

    /*
     * 2c. EL SILENCIADOR, que mide el ruido de ARRIBA del multiplex. Ver
     * WFM_SQL_B0 y los suyos, que es donde esta contado entero. Va aqui
     * por lo mismo que el RDS: dos lineas mas abajo la deenfasis se come
     * lo que hay que medir.
     */
    if (s_wfm_sql_umbral > WFM_SQL_UMBRAL_MIN) {
        float x1 = s_wfm_sql_x1, x2 = s_wfm_sql_x2;
        float y1 = s_wfm_sql_y1, y2 = s_wfm_sql_y2;
        float suma = 0.0f;
        float db;

        for (n = 0; n < SDR_RX_BLOCK_SAMPLES_WFM; n++) {
            float x = s_wfm_env[n];
            float y = WFM_SQL_B0 * x + WFM_SQL_B1 * x1 + WFM_SQL_B2 * x2
                      - WFM_SQL_A1 * y1 - WFM_SQL_A2 * y2;
            x2 = x1; x1 = x;
            y2 = y1; y1 = y;
            suma += fabsf(y);
        }
        s_wfm_sql_x1 = x1; s_wfm_sql_x2 = x2;
        s_wfm_sql_y1 = y1; s_wfm_sql_y2 = y2;

        /* El +1 antes del logaritmo: el silencio de verdad da 0 dB y no
         * menos infinito. Mismo apaño que el silenciador de AM. */
        db = 20.0f * log10f((suma * (1.0f / (float)SDR_RX_BLOCK_SAMPLES_WFM))
                            + 1.0f);
        s_wfm_sql_db = WFM_SQL_ALFA * s_wfm_sql_db
                       + (1.0f - WFM_SQL_ALFA) * db;

        /*
         * LA RAYA, y por que se resta. El mando del usuario es el mismo
         * que el de AM: desde su suelo -el "apagado" de toda la vida- hacia
         * arriba. Aqui arriba significa "silencia mas", o sea tolerar menos
         * ruido, o sea BAJAR la raya desde el canal vacio. Con el mando en
         * el suelo la raya queda por encima de lo que da un canal vacio y
         * esto no cierra jamas, que es exactamente lo que el suelo promete.
         */
        {
            float raya = WFM_SQL_REF_DB - s_wfm_sql_umbral;
            float media = WFM_SQL_HIST_DB * 0.5f;

            if (s_wfm_sql_abierto) {
                if (s_wfm_sql_db > raya + media) { s_wfm_sql_abierto = 0U; }
            } else {
                if (s_wfm_sql_db < raya - media) { s_wfm_sql_abierto = 1U; }
            }
        }

        if (!s_wfm_sql_abierto) {
            /* Callado: se borra el multiplex ANTES de la deenfasis, igual
             * que hace el de AM antes de su cadena. Las etapas de abajo
             * aguantan un bloque mudo sin enterarse -el automatico baja su
             * pico como con cualquier pasaje flojo- y asi no hay que pasar
             * una bandera por todas ellas. El RDS, que se pincha arriba, ya
             * ha visto el multiplex entero: callar el altavoz no tiene por
             * que callar el decodificador. */
            for (n = 0; n < SDR_RX_BLOCK_SAMPLES_WFM; n++) {
                s_wfm_env[n] = 0.0f;
            }
        }
    } else {
        /*
         * APAGADO ES APAGADO, Y NO SE PAGA - 26/10/2026, decimocuarta
         * vuelta. El bucle de arriba son 14 instrucciones por muestra, o
         * sea unos 7.000 ciclos por bloque, y con el mando en su suelo
         * -que es el valor de fabrica- no servian para nada. El de AM
         * tiene el mismo defecto y es anterior.
         *
         * Se deja el estado donde pueda arrancar limpio en cuanto se
         * encienda: el biquad converge en tres bloques y el silencio de
         * entrada del modo son doscientos.
         */
        s_wfm_sql_x1 = 0.0f; s_wfm_sql_x2 = 0.0f;
        s_wfm_sql_y1 = 0.0f; s_wfm_sql_y2 = 0.0f;
        s_wfm_sql_db = 0.0f;
        s_wfm_sql_abierto = 1U;
    }

    /* 3a. De-emphasis, single-pole LPF (see WFM_DEEMPH_ALPHA's
     * comment) - scalar, same reasoning as the DC blocker above for
     * not using a CMSIS block call. */
    {
        float y1 = s_wfm_deemph_y1;

        for (n = 0; n < SDR_RX_BLOCK_SAMPLES_WFM; n++) {
            y1 = WFM_DEEMPH_ALPHA * y1 + (1.0f - WFM_DEEMPH_ALPHA) * s_wfm_env[n];
            s_wfm_env[n] = y1;
        }
        s_wfm_deemph_y1 = y1;
    }

    /* 3b. WFM audio LPF, 4th-order Butterworth, width per s_audio_bw -
     * see WFM_ALPF_WIDE/NORM/NARROW_COEFFS' comment (01/09/2026: now
     * selectable, was unconditionally WIDE/15kHz before). Same
     * selector-pointer shape as AM/SSB's own BW switch in
     * demod_am_process_raw() just above. */
    {
        arm_biquad_casd_df1_inst_f32 *wfm_alpf;

        switch (s_audio_bw) {
        case AUDIO_BW_2K3: wfm_alpf = &s_wfm_alpf_norm_inst;   break; /* "NORM", 8kHz */
        case AUDIO_BW_1K8: wfm_alpf = &s_wfm_alpf_narrow_inst; break; /* "NARROW", 4kHz */
        case AUDIO_BW_4K0:
        default:            wfm_alpf = &s_wfm_alpf_wide_inst;   break; /* "WIDE", 15kHz - original/default */
        }
        arm_biquad_cascade_df1_f32(wfm_alpf, s_wfm_env, s_wfm_env, SDR_RX_BLOCK_SAMPLES_WFM);
    }

    if (do_log) {
        float mn = s_wfm_env[0], mx = s_wfm_env[0];
        for (n = 1; n < SDR_RX_BLOCK_SAMPLES_WFM; n++) {
            if (s_wfm_env[n] < mn) { mn = s_wfm_env[n]; }
            if (s_wfm_env[n] > mx) { mx = s_wfm_env[n]; }
        }
        debug_print_dec_signed_local("demod_wfm: [2] post-filter (pre-AGC) min", (int32_t)mn);
        debug_print_dec_signed_local("demod_wfm: [2] post-filter (pre-AGC) max", (int32_t)mx);
        debug_print_dec("demod_wfm: [2] s_wfm_agc_peak going in", (uint32_t)s_wfm_agc_peak);
        debug_print_dec("demod_wfm: [2] s_agc_profile (0=MAN,1=SLOW,2=MED,3=FAST)", (uint32_t)s_agc_profile);
    }

    /* 4. AGC (instant attack, slow release) + 5. clamp/duplicate to
     * L/R int16 - own state (s_wfm_agc_peak), own release coefficient
     * (s_wfm_agc_release, resolved from the SAME s_agc_profile
     * selector as AM/SSB/NFM's s_agc_release - see
     * demod_am_set_agc_profile()'s comment). Same MANUAL-bypass
     * structure as demod_am_process_raw()'s own step 4. */
    /*
     * LA DIVISION QUE SE QUEDO AQUI CUANDO SE QUITO DE LA OTRA - 09/10/2026.
     *
     * Este lazo era una copia a mano del de demod_am_process_raw(). El
     * 05/10/2026 a aquel se le saco la division de coma flotante de dentro
     * del bucle, y a este NO: seguia haciendo `AGC_TARGET / pk` por
     * muestra, o sea 192.000 divisiones por segundo -el doble que el otro,
     * porque la FM ancha va a 192 kHz- en el camino de interrupcion que
     * menos holgura tiene de todos, con un atan2f por muestra ya encima.
     * Son 7.168 ciclos por bloque de los 533.333 que hay: el 1,3%.
     *
     * No se arregla copiando otra vez la version buena: se arregla
     * borrando la copia. Los dos caminos llaman ahora a agc_bloque(), que
     * esta en agc.c y que tiene banco propio -`make agc`-. Ver agc.h.
     */
    if (s_agc_profile == AGC_PROFILE_MANUAL) {
        agc_manual(s_wfm_env, s_wfm_audio_out, SDR_RX_BLOCK_SAMPLES_WFM,
                   DEMOD_AM_GAIN);
    } else {
        s_wfm_agc_peak = agc_bloque(s_wfm_env, s_wfm_audio_out,
                                    SDR_RX_BLOCK_SAMPLES_WFM, peak,
                                    s_wfm_agc_release, WFM_AGC_PEAK_MIN,
                                    DEMOD_AM_GAIN);
    }

    s_wfm_dcb_x1 = dcb_x1;
    s_wfm_dcb_y1 = dcb_y1;

    if (do_log) {
        int16_t mn = s_wfm_audio_out[0], mx = s_wfm_audio_out[0];
        for (n = 1; n < SDR_RX_BLOCK_SAMPLES_WFM; n++) {
            if (s_wfm_audio_out[2U * n] < mn) { mn = s_wfm_audio_out[2U * n]; }
            if (s_wfm_audio_out[2U * n] > mx) { mx = s_wfm_audio_out[2U * n]; }
        }
        debug_print_dec_signed_local("demod_wfm: [3] final int16 output min", (int32_t)mn);
        debug_print_dec_signed_local("demod_wfm: [3] final int16 output max", (int32_t)mx);
    }

    if (muted) {
        /* Se calla SOLO LA SALIDA: todo lo de arriba -discriminador,
         * bloqueador de continua, desenfasis, paso bajo y automatico de
         * ganancia- ya ha corrido con normalidad sobre los datos de
         * verdad y ha actualizado su estado, exactamente igual que si no
         * hubiera silencio ninguno. Por que esa es justamente la gracia
         * esta en el comentario de WFM_SETTLE_MUTE_BLOCKS. Los valores
         * reales de s_wfm_audio_out, los de antes del silencio, ya los
         * ha capturado el bloque de diagnostico de justo encima, asi que
         * el registro sigue enseñando lo que el automatico de ganancia
         * calculo de verdad aunque esto ponga a cero lo que se oye. */
        for (n = 0; n < SDR_RX_BLOCK_SAMPLES_WFM; n++) {
            s_wfm_audio_out[2U * n]      = 0;
            s_wfm_audio_out[2U * n + 1U] = 0;
        }
    }

    /* Y el pitido de los avisos, LO ULTIMO: tapa el audio en vez de
     * mezclarse con el. Ver bip.h. Apagado no cuesta nada. */
    bip_mete(s_wfm_audio_out, (uint32_t)SDR_RX_BLOCK_SAMPLES_WFM,
             192000.0f);   /* la tasa de WFM, ver SDR_RX_BLOCK_SAMPLES_WFM */
    gd32_i2s_stream_write_half(s_wfm_audio_out, (uint32_t)SDR_RX_BLOCK_SAMPLES_WFM);

    s_wfm_last_cycles = DWT->CYCCNT - cyc_start;
    }
}

/*
 * ======================================================================
 * EL METODO DE FASES, EN UN SOLO SITIO - 11/10/2026
 * ======================================================================
 *
 * Esto estaba escrito en linea dentro de la rama de USB/LSB. Ahora lo usan
 * DOS: esa rama y la de SAM, que para elegir banda hace exactamente lo
 * mismo con la senal ya desrotada por la portadora que recupera su PLL
 * (ver sam_bloque_cuad() en sam.h).
 *
 * Se SACA a una funcion en vez de copiarse, y no es manía: este fichero
 * tiene documentados varios fallos de "la misma cuenta escrita en dos
 * sitios que acabaron diciendo cosas distintas". Aqui ademas hay un
 * retardo que cruza el limite de bloque y una guarda con una historia
 * propia -ver dentro-, o sea de lo que peor se copia.
 *
 * `i_dec`/`q_dec` vienen a 12 kHz y ya diezmados. `sign` elige la banda y
 * sale de SSB_USB_SIGN / SSB_LSB_SIGN, los mismos para los dos llamadores:
 * asi "superior" quiere decir lo mismo en SAM que en banda lateral, que es
 * lo unico que se puede pedir de un ajuste que se llama igual.
 */
static void fases_combina(const float32_t *i_dec, const float32_t *q_dec,
                          float32_t sign, float32_t *fuera)
{
    uint32_t k;

    /* 2a. Hilbert-shift the decimated Q (90 degrees across the
     * audio band, now with proper coverage down to ~300Hz - see
     * the design numbers above HILBERT_COEFFS). */
    arm_fir_f32(&s_hilbert_inst, q_dec, s_q_hilbert_out, s_dec_block_samples);

    /* 2b. Delay-match the decimated I by the Hilbert's group
     * delay: history (previous block's tail) followed by the
     * current block, so s_i_delayed[k] for k=0..DEC_BLOCK_SAMPLES-1
     * equals I_dec[k - HILBERT_GROUP_DELAY_DEC] across the block
     * boundary. */
    for (k = 0; k < HILBERT_GROUP_DELAY_DEC; k++) {
        s_i_delayed[k] = s_i_delay_hist[k];
    }
    for (k = 0; k < s_dec_block_samples; k++) {
        s_i_delayed[HILBERT_GROUP_DELAY_DEC + k] = i_dec[k];
    }
    /* GCC's -Warray-bounds flags the line below at -O2 (a false
     * positive, exhaustively checked: s_dec_block_samples only
     * ever takes two real values, DEC_BLOCK_SAMPLES_96K(32) or
     * DEC_BLOCK_SAMPLES_48K(64), set exclusively by demod_am_set_
     * active_rate() - for k=0..HILBERT_GROUP_DELAY_DEC-1(30), the
     * index range is [1..31] @ 32, or [33..63] @ 64, always inside
     * i_dec[DEC_BLOCK_SAMPLES_MAX=64]'s real bounds. GCC can't
     * track that invariant across the demod_am_set_active_rate()/
     * demod_am_process_raw() function boundary at this
     * optimization level - the local `base` here doesn't change
     * the actual computed indices at all, just gives the compiler
     * a narrower expression to range-analyze in one place instead
     * of inside the subscript itself, which happens to suppress
     * the warning in practice for this specific access pattern. */
    {
        uint32_t base = s_dec_block_samples - HILBERT_GROUP_DELAY_DEC;
        /*
         * LA RED SUJETABA UN TRAPECIO QUE NO ERA - revision a fondo del
         * 08/10/2026.
         *
         * Aqui ponia `if (base > DEC_BLOCK_SAMPLES_MAX)`, y el indice
         * mas alto que se lee tres lineas mas abajo NO es base: es
         * base + HILBERT_GROUP_DELAY_DEC - 1, porque el bucle suma k.
         * O sea que la comprobacion dejaba pasar justo los treinta
         * valores de base que se salen del array por el otro extremo:
         * con base = DEC_BLOCK_SAMPLES_MAX la guarda decia que si y la
         * ultima lectura caia 29 posiciones fuera.
         *
         * Hoy no se llega ahi -s_dec_block_samples solo vale 32 o 64,
         * ver el comentario de arriba-, asi que esto no arregla ningun
         * sintoma: arregla la red. Una guarda que comprueba otra cosa
         * de la que protege es peor que no tenerla, porque el que la
         * lee se queda tranquilo. Comprobando el indice de verdad, la
         * red sujeta lo que dice sujetar, y GCC sigue teniendo su cota
         * explicita para dejar de avisar.
         *
         * La condicion esta escrita restando y no sumando -o sea
         * `base > MAX - RETARDO` en vez de `base + RETARDO > MAX`-
         * porque base es sin signo y viene de una RESTA: si algun dia
         * s_dec_block_samples fuese menor que el retardo, base seria un
         * numero enorme y sumarle 30 daria la vuelta al contador,
         * colandose por la guarda justo en el caso que mas falta hace
         * atrapar. Restando no hay vuelta posible: los dos son
         * constantes de compilacion y MAX es mayor que el retardo.
         */
        if (base > DEC_BLOCK_SAMPLES_MAX - HILBERT_GROUP_DELAY_DEC) { base = 0U; } /* unreachable in practice (see
                                                             * comment above) - just gives
                                                             * GCC's range analysis an
                                                             * explicit upper bound so it
                                                             * stops flagging the access
                                                             * below as possibly underflowed */
        for (k = 0; k < HILBERT_GROUP_DELAY_DEC; k++) {
            s_i_delay_hist[k] = i_dec[base + k];
        }
    }

    /* 2c. Combine: one sideband adds, the other cancels. */
    for (k = 0; k < s_dec_block_samples; k++) {
        fuera[k] = s_i_delayed[k] + sign * s_q_hilbert_out[k];
    }
}

/*
 * LA CADENA DE UNA SOLA BANDA, con el destino elegible. Era el cuerpo del
 * else de la rama de SAM y sale aqui porque desde el 13/10/2026 se llama
 * desde DOS sitios -enganchado escribe en la salida de audio, sin
 * enganchar escribe aparte para poder mezclarla con la envolvente- y dos
 * copias de una cadena de cuatro filtros es como se consigue que un dia
 * solo una de las dos tenga el signo bueno.
 *
 * LOS BUFFERS ENTRAN POR ARGUMENTO Y NO POR NOMBRE, y no es manía: los
 * del camino estrecho comparten bytes con los de WFM (la union s_via), y
 * lo que hace correcto compartirlos es que se toquen SOLO dentro de
 * demod_am_process_raw(). tools/via_audio_check.py lo comprueba leyendo el
 * fichero, y se puso rojo en cuanto esta funcion los nombro. Era cierto:
 * nombrarlos aqui es exactamente el "mover un trozo de proceso a una
 * funcion auxiliar" contra el que avisa su cabecera.
 */
static void sam_banda_lateral(float32_t *ib, float32_t *qb, float32_t *salida,
                              float32_t mez)
{
    float32_t sign = (s_sam_banda == (uint8_t)SAM_BANDA_USB)
                   ? SSB_USB_SIGN : SSB_LSB_SIGN;

    /*
     * `mez` cruza entre el lazo y la senal sin desrotar; con 1 es lo de
     * siempre. Ver sam_bloque_cuad_mez() en sam.h: con 0 esto es banda
     * lateral de frecuencia fija, la misma cadena que USB/LSB.
     */
    sam_bloque_cuad_mez(&s_sam, ib, qb, ib, qb,
                        (uint32_t)SDR_RX_BLOCK_SAMPLES,
                        demod_am_active_fs_hz(), mez);
    arm_fir_decimate_f32(&s_decim_i_inst, ib, s_i_dec, SDR_RX_BLOCK_SAMPLES);
    arm_fir_decimate_f32(&s_decim_q_inst, qb, s_q_dec, SDR_RX_BLOCK_SAMPLES);
    fases_combina(s_i_dec, s_q_dec, sign, s_ssb_dec);
    arm_fir_interpolate_f32(&s_interp_inst, s_ssb_dec, salida,
                            s_dec_block_samples);
}

/*
 * Gira el bloque `k` cuartos de vuelta POR MUESTRA: multiplicar por
 * (-j)^(k*n), que para cualquier k entero sale de estos cuatro casos y no
 * lleva ni una multiplicacion. Ver mix_reparte().
 *
 * El patron se repite cada cuatro muestras, asi que se resuelve el indice
 * UNA vez para n%4 = 0..3 y el bucle va de cuatro en cuatro: dentro no
 * queda ni un resto ni una bifurcacion.
 */
static void mix_grueso_aplica(float32_t *i, float32_t *q, uint32_t n, int8_t k)
{
    uint8_t m[4];
    uint32_t t, j;

    for (t = 0U; t < 4U; t++) {
        int r = ((int)k * (int)t) & 3;

        if (r < 0) { r += 4; }
        m[t] = (uint8_t)r;
    }

    for (j = 0U; j + 3U < n; j += 4U) {
        for (t = 0U; t < 4U; t++) {
            float32_t vi = i[j + t];
            float32_t vq = q[j + t];

            switch (m[t]) {
            case 1:  i[j + t] =  vq; q[j + t] = -vi; break;  /* x -j */
            case 2:  i[j + t] = -vi; q[j + t] = -vq; break;  /* x -1 */
            case 3:  i[j + t] = -vq; q[j + t] =  vi; break;  /* x +j */
            default: break;                                  /* x +1 */
            }
        }
    }
}

void demod_am_process_raw(const int16_t *raw_interleaved)
{
    uint32_t n;
    float dcb_x1;
    float dcb_y1;
    float peak;
    uint32_t cyc_start;
    uint8_t do_log;
    uint8_t muted;
    uint32_t nr_ssb_cycles = 0U;

    /*
     * *** 05/08/2026, parche: ver la guarda identica de
     * demod_wfm_process_raw() y el comentario de
     * sdr_rx_last_block_corrupted() para el razonamiento entero ***. Se
     * tira un bloque que llego con SPI_STAT_FERR antes de tocar ningun
     * estado, con lo que el hueco del buffer de transmision se queda con
     * lo que ya tenia -una repeticion breve que no se oye- en vez de
     * reproducir muestras que podrian venir mal repartidas entre
     * canales.
     */
    if (sdr_rx_last_block_corrupted()) {
        return;
    }

    /* El recorte se mide dentro del deinterleave (etapa 0a), que ya carga
     * estas mismas muestras. Ver rf_clip_veredicto(). Sigue siendo sobre el
     * bloque crudo y despues de la guarda de bloque corrupto. */

    /* El reparto grueso/fino del desplazamiento, derivado AQUI y no en el
     * setter. Ver mix_reparte(). */
    mix_reparte();

    dcb_x1 = s_dcb_x1;
    dcb_y1 = s_dcb_y1;
    peak = s_agc_peak;
    cyc_start = DWT->CYCCNT;
    do_log = am_should_log_diag(); /* decide BEFORE incrementing below */
    muted = (s_am_mute_remaining > 0U) ? 1U : 0U; /* see AM_SETTLE_MUTE_BLOCKS' comment */
    /* NR cost when done INLINE on s_ssb_dec for USB/LSB (see step 1's
     * SSB branch, and the 3b. NR block's comment below for why SSB
     * doesn't go through the separate decimate/interpolate path AM
     * uses). Stays 0 for every other case (AM, WFM, NFM, or SSB with
     * NR off) - see the 3b. NR block for how it's actually used. */

    if (do_log) {
        debug_print_dec("demod_am: block# (mode 0=AM,1=USB,2=LSB,3=NFM follows)",
                         s_am_diag_count);
        debug_print_dec("demod_am: mode", (uint32_t)s_mode);
    }
    s_am_diag_count++; /* unconditional - see am_should_log_diag()'s comment */
    if (muted) {
        s_am_mute_remaining--;
    }

    /* Raw sample dump - see demod_wfm_process_raw()'s identical block
     * for the full reasoning (same suspicion, same test, both sides
     * of every switch). */
    if (do_log && s_am_diag_count == 1U) {
        for (n = 0; n < 8U; n++) {
            debug_print_dec_signed_local("demod_am: raw I", (int32_t)raw_interleaved[2U * n]);
            debug_print_dec_signed_local("demod_am: raw Q", (int32_t)raw_interleaved[2U * n + 1U]);
        }
    }

    /* 0a. Deinterleave raw int16 L/R (I/Q) into separate float rails.
     * Plain cast, same scale as before (no -1..1 normalization) so
     * the AGC's int16-scale targeting downstream doesn't change.
     *
     * Y DE PASO EL RECORTE DE RADIOFRECUENCIA, que hasta el 10/10/2026 era
     * una pasada entera aparte sobre este mismo buffer. Ver
     * rf_clip_veredicto(). */
    {
        uint32_t hits = 0U;
        /* Las que ha traido el DMA: 512 con la radiofrecuencia al doble,
         * 256 el resto del tiempo. Ver s_rf_doble. */
        uint32_t n_crudo = s_rf_doble ? (uint32_t)SDR_RX_BLOCK_SAMPLES_WFM
                                      : (uint32_t)SDR_RX_BLOCK_SAMPLES;

        /*
         * La continua que se resta es la de los bloques ANTERIORES, y lo que
         * se acumula es lo que queda DESPUES de restarla: un lazo cerrado
         * que converge a la fuga de verdad. Ver el comentario largo de
         * s_rf_dc_i.
         *
         * El recorte de radiofrecuencia se mide sobre la muestra CRUDA, antes
         * de tocarle nada: lo que satura es el convertidor, y restarle la
         * continua antes de contarlo seria contar otra cosa. Es la misma
         * regla que sigue la cadena de WFM.
         */
        float dci = s_rf_dc_i;
        float dcq = s_rf_dc_q;
        float sum_i = 0.0f;
        float sum_q = 0.0f;
        /*
         * ==============================================================
         * Y SOLO SI LA EMISORA ESTA LEJOS DEL CENTRO - 30/10/2026.
         * ==============================================================
         *
         * Aqui ponia "solo si hay mezclador", y se justificaba asi: "con
         * el oscilador aparcado el desplazamiento nunca es cero
         * (NCO_OFF_MIN_HZ), y sin NCO vale Fs/4". ESA PREMISA SE CAYO el
         * 30/10/2026, cuando nco_lo_aparcado() dejo de reaparcar en el
         * centro para que el panorama no pegue el salto de once
         * kilohercios que el usuario pidio quitar. Ahora el dial SI puede
         * pasar por encima del oscilador, y con `!= 0.0f` como unica
         * guarda este lazo mediria la emisora, la tomaria por fuga y se la
         * restaria: la señal buena desapareciendo justo donde mas se la
         * mira.
         *
         * Y EL TOPE NO ES "DISTINTO DE CERO" SINO NCO_CENTRO_HZ, porque lo
         * que rompe el lazo no es que el desplazamiento sea exactamente
         * cero: es que la emisora caiga dentro de lo que este promedio ve
         * como continua. El promedio es de un bloque -2,67 ms-, asi que
         * una señal a 200 Hz del centro tampoco promedia a cero.
         *
         * QUE SE HACE EN VEZ DE MEDIR: CONGELAR. No poner a cero. La fuga
         * sigue ahi mientras se cruza, y el mejor numero que hay de ella es
         * el que se midio hace dos detentes a seis kilohercios de
         * distancia. Ponerlo a cero seria destapar la fuga entera justo en
         * el sitio donde cae encima de la emisora, que es exactamente lo
         * contrario de lo que hace falta.
         */
        uint8_t mide_dc = (uint8_t)(s_mix_hz >= (float)NCO_CENTRO_HZ ||
                                    s_mix_hz <= -(float)NCO_CENTRO_HZ);

        for (n = 0; n < n_crudo; n++) {
            int16_t vi = raw_interleaved[2U * n];
            int16_t vq = raw_interleaved[2U * n + 1U];
            float   fi;
            float   fq;

            hits += rf_clip_una(vi);
            hits += rf_clip_una(vq);
            fi = (float32_t)vi - dci;
            fq = (float32_t)vq - dcq;
            sum_i += fi;
            sum_q += fq;
            s_i_buf[n] = fi;
            s_q_buf[n] = fq;
        }
        rf_clip_veredicto(hits);

        if (mide_dc && n_crudo != 0U) {
            /* Media corriente los primeros bloques -alfa = 1/n, la
             * convergencia mas rapida que hay sin sesgo- y seguimiento lento
             * despues. Igual que s_wfm_dc_n. */
            float inv = 1.0f / (float)n_crudo;
            float alfa;

            if (s_rf_dc_n < (uint8_t)RF_DC_ALFA_N) {
                s_rf_dc_n++;
                alfa = 1.0f / (float)s_rf_dc_n;
            } else {
                alfa = 1.0f / (float)RF_DC_ALFA_N;
            }
            s_rf_dc_i += alfa * (sum_i * inv);
            s_rf_dc_q += alfa * (sum_q * inv);
            /*
             * AQUI SE PENSO EN GUARDAR ESTE NUMERO PARA LA FM ANCHA, Y SE
             * QUITO EL MISMO DIA - 26/10/2026, tercera vuelta de la
             * revision a fondo. Queda escrito para que nadie lo reponga.
             *
             * La idea era: aqui hay mezclador, asi que la emisora nunca
             * esta en continua y este lazo converge a la fuga de verdad;
             * pasemosle ese numero al recorte de WFM, que alli no se puede
             * medir. Dos cosas la tumbaron:
             *
             *   - quien apaga la radio en FM ancha y la enciende no pasa
             *     por esta cadena NUNCA. El suelo se quedaba a cero toda
             *     la sesion, y eso ponia rojo a sim/wfm_dc.c.
             *   - y la fuga de un detector por conmutacion no tiene por
             *     que ser la misma con el oscilador en onda corta que en
             *     VHF. "El mismo convertidor" no es "la misma fuga".
             *
             * La FM ancha se la mide ella sola, en su banda y a su
             * ganancia, aprovechando que una portadora MODULADA casi no
             * deja continua. Ver el final del bloqueador de continua de
             * demod_wfm_process_raw().
             */
        }
        /*
         * Y AQUI HABIA UN `else` QUE PONIA LAS TRES A CERO, con el motivo
         * "sin mezclador no se corrige y ademas se olvida". Quitado el
         * 30/10/2026 y escrito para que nadie lo reponga: desde que el
         * dial puede cruzar el centro, "sin mezclador" ya no quiere decir
         * "esta cadena no esta en uso" sino "estamos pasando por encima
         * del oscilador", que es justo cuando hace mas falta seguir
         * restando. Se conserva lo medido y se vuelve a medir solo al
         * salir de la ventana, que es donde la medida significa algo.
         *
         * Lo que aquel olvido protegia -no arrastrar la fuga de hace diez
         * minutos- lo sigue dando el seguimiento lento: en cuanto se sale
         * del centro, alfa vuelve a correr y el lazo se recoloca.
         */

        /* 0a-bis y 0a-ter, en este orden y no en el otro: ver mas abajo. */
        (void)nb_process(s_i_buf, s_q_buf, n_crudo);

        /*
         * 0a-ter. EL DIEZMADOR DE MEDIO BANDA, 192 -> 96 kHz.
         *
         * Aqui se acaba la radiofrecuencia al doble: de esta linea en
         * adelante el bloque son 256 muestras a 96 kHz pase lo que pase,
         * que es lo que hace que ni la bajada en frecuencia, ni el filtro
         * de canal, ni la cadena diezmada, ni los quince decodificadores
         * tengan que enterarse de nada. Ver User/semibanda.h, y en
         * particular por que va DELANTE de la bajada en frecuencia.
         */
        if (s_rf_doble) {
            /*
             * 0a-bis-bis. EL GIRO GRUESO, en cuartos de vuelta y SIN
             * MULTIPLICAR. Trae la señal a menos de 24 kHz de continua
             * ANTES del diezmador, que es lo que permite que el NCO
             * alcance los 192 kHz enteros. Ver mix_reparte().
             *
             * Con el desplazamiento dentro de los 40 kHz de siempre esto
             * no se ejecuta: s_mix_grueso vale cero.
             */
            if (s_mix_grueso != 0) {
                mix_grueso_aplica(s_i_buf, s_q_buf,
                                  (uint32_t)SDR_RX_BLOCK_SAMPLES_WFM,
                                  s_mix_grueso);
            }
            semibanda_diezma(s_i_buf, s_q_buf, (uint32_t)SDR_RX_BLOCK_SAMPLES);
        }
    }

    /* 0a-bis. NOISE BLANKER (23/09/2026). Va EXACTAMENTE donde esta -justo
     * detras del desentrelazado, dentro del bloque de arriba- y no una
     * linea mas abajo: a estas alturas el bloque sigue teniendo la
     * radiofrecuencia entera, que es donde un pulso todavia dura las pocas
     * muestras que dura. En cuanto pase por el filtro de canal de 0c, ese
     * mismo pulso se convierte en el timbre del filtro -milisegundos, y ya
     * sin destacar sobre nada-, y no habria forma de cazarlo. Ver nb.h. Con
     * el nivel a 0 sale por la puerta sin tocar el bloque.
     *
     * Y CON LA RADIOFRECUENCIA AL DOBLE VE EL DOBLE DE MUESTRAS, que para
     * el es mejor: el mismo pulso de microsegundos dura el doble de
     * muestras y destaca igual. Por eso va delante del diezmador y no
     * detras. */

    /* 0b/0c: LOW-IF DOWN-MIX + CHANNEL FILTER - unconditional now
     * (05/08/2026): WFM moved to its OWN separate processing path
     * (demod_wfm_process_raw(), see its comment) with its own hook,
     * registered/unregistered via sdr_rx_set_block_hook() on mode
     * switch (see main.c) - this function is never even CALLED while
     * WFM is selected anymore, so the old "if (s_mode != WFM)" guard
     * here was becoming dead-but-misleading code, not a real
     * conditional. NFM stays in this branch (it needs the down-mix
     * just as much as AM/SSB do) - it just gets its OWN, wider channel
     * filter instead of CHF_COEFFS, selected inside 0c below - see
     * demod_am.h's NFM note. */
    {
        /* 0b. LA BAJADA EN FRECUENCIA (giro a SR/4; ver el bloque de
         * comentario que hay encima de s_mix_hz): trae la señal buena de
         * vuelta a continua, para que CHF_COEFFS -diseñado para una
         * señal centrada en continua- siga valiendo sin tocar nada. Solo
         * corre mientras el oscilador local esta de verdad sintonizado
         * con el desplazamiento; por que esto tiene que ir de acuerdo
         * con el oscilador real en lugar de estar siempre encendido esta
         * en la nota de SINTONIA POR FRECUENCIA INTERMEDIA BAJA de
         * demod_am.h. Sin multiplicaciones: solo cambios de signo e
         * intercambios, y en el sitio. */
        /*
         * EL FINO, que con la radiofrecuencia normal ES el desplazamiento
         * entero: mix_reparte() solo parte a 192 kHz y solo cuando no cabe.
         * Ver su comentario.
         */
        if (s_mix_fino != 0.0f) {
            float fs = demod_am_active_fs_hz();

            /* Lo derivado, recalculado solo si alguna de sus dos entradas ha
             * cambiado - ver s_mix_nco. Dos comparaciones por bloque. */
            if (s_mix_fino != s_mix_hz_puesto || fs != s_mix_fs_puesto) {
                s_mix_hz_puesto = s_mix_fino;
                s_mix_fs_puesto = fs;
                s_mix_rapido = (s_mix_fino == fs * 0.25f) ? 1U : 0U;
                nco_freq(&s_mix_nco, s_mix_fino, fs);
            }

            if (s_mix_rapido) {
                /* El de toda la vida: a Fs/4 exactos la rotacion pasa por
                 * 1, -j, -1, +j y no hay nada que multiplicar. Es el modo
                 * normal del aparato, asi que sigue costando cero. */
                for (n = 0; n < SDR_RX_BLOCK_SAMPLES; n += 4U) {
                    float32_t hh1, hh2;

                    /* n+0: identity, leave as-is. */

                    /* n+1: (I,Q) -> (Q, -I), i.e. x -j */
                    hh1 =  s_q_buf[n + 1U];
                    hh2 = -s_i_buf[n + 1U];
                    s_i_buf[n + 1U] = hh1;
                    s_q_buf[n + 1U] = hh2;

                    /* n+2: (I,Q) -> (-I, -Q), i.e. x -1 */
                    hh1 = -s_i_buf[n + 2U];
                    hh2 = -s_q_buf[n + 2U];
                    s_i_buf[n + 2U] = hh1;
                    s_q_buf[n + 2U] = hh2;

                    /* n+3: (I,Q) -> (-Q, I), i.e. x +j */
                    hh1 = -s_q_buf[n + 3U];
                    hh2 =  s_i_buf[n + 3U];
                    s_i_buf[n + 3U] = hh1;
                    s_q_buf[n + 3U] = hh2;
                }
                /*
                 * Y SE DEJA LA FASE DEL NCO DONDE ESTE CAMINO LA DEJA.
                 *
                 * Aqui habia esto:
                 *
                 *     s_mix_nco.fase += s_mix_nco.inc * SDR_RX_BLOCK_SAMPLES;
                 *
                 * con un comentario que decia que asi se evitaba un chasquido
                 * al saltar de este camino al del NCO. LA SUMA VALE CERO.
                 * Encontrado en la revision a fondo pedida por el usuario,
                 * 24/10/2026: en este camino `inc` es exactamente 0x40000000
                 * -Fs/4- y el bloque son 256 muestras, o sea 0x4000000000,
                 * que truncado a 32 bits es cero. La linea no movia un bit y
                 * la fase se quedaba con lo que hubiera dejado la ultima
                 * mezcla por NCO, que es un valor cualquiera.
                 *
                 * Lo correcto es ponerla a CERO, y no es una eleccion: este
                 * camino multiplica la muestra n por e^(-j2*pi*n/4) empezando
                 * en identidad en n = 0, o sea que su referencia de fase ES
                 * cero. Y 256 muestras a Fs/4 son 64 vueltas enteras, asi que
                 * al acabar el bloque sigue siendo cero. Con esto, saltar de
                 * aqui al NCO no tiene corte ninguno: nco_mezcla() con fase 0
                 * e inc 0x40000000 da exactamente 1, -j, -1, +j, que es lo
                 * que acaba de hacer este bucle.
                 *
                 * LO QUE ESTO NO ARREGLA, dicho para que no se repita el
                 * error del comentario anterior: el salto en el otro sentido.
                 * Al ENTRAR aqui desde el NCO, la fase que traia era
                 * cualquiera y este camino empieza en cero igualmente. Eso
                 * sigue siendo un escalon de hasta media vuelta, y arreglarlo
                 * costaria multiplicaciones por muestra, que es justo lo que
                 * este camino existe para no pagar.
                 */
                s_mix_nco.fase = 0U;
            } else {
                /* Cualquier otra distancia: NCO. Solo se llega aqui con el
                 * NCO de sintonia puesto. */
                nco_mezcla(&s_mix_nco, s_i_buf, s_q_buf, SDR_RX_BLOCK_SAMPLES);
            }
        }

        /* 0c. CHANNEL FILTER: identical 4th-order Butterworth LPF on I
         * and Q via CMSIS-DSP (in-place: pSrc==pDst is safe here, see
         * arm_biquad_cascade_df1_f32.c - each sample is read before it's
         * overwritten, no lookahead). Complex LPF centered on the VFO.
         * NFM uses its OWN, wider filter (NFM_CHF_COEFFS) instead of
         * CHF_COEFFS - see demod_am.h's NFM note on why AM/SSB's ~4kHz
         * corner would clip narrowband FM's modulated sidebands. */
        if (s_mode == (uint8_t)DEMOD_MODE_NFM) {
            /* La nota de demod_am_chf_ancho(), aplicada aqui y no alli:
             * ver su comentario. Una comparacion por bloque. */
            if (s_ais_chf_pide != 0U) {
                s_ais_chf = (uint8_t)(s_ais_chf_pide == 1U);
                s_ais_chf_pide = 0U;
                nfm_chf_carga(s_active_rate_is_48k);
            }
            arm_biquad_cascade_df1_f32(&s_nfm_chf_i_inst, s_i_buf, s_i_buf, SDR_RX_BLOCK_SAMPLES);
            arm_biquad_cascade_df1_f32(&s_nfm_chf_q_inst, s_q_buf, s_q_buf, SDR_RX_BLOCK_SAMPLES);
        } else {
            /* Ver s_chf_ancho: se decide y se aplica aqui, antes de
             * filtrar, que es donde el estado se puede poner a cero sin
             * que se oiga. */
            uint8_t ancho = chf_ancho_toca();

            if (ancho != s_chf_ancho) {
                s_chf_ancho = ancho;
                chf_carga(s_active_rate_is_48k);
            }
            arm_biquad_cascade_df1_f32(&s_chf_i_inst, s_i_buf, s_i_buf, SDR_RX_BLOCK_SAMPLES);
            arm_biquad_cascade_df1_f32(&s_chf_q_inst, s_q_buf, s_q_buf, SDR_RX_BLOCK_SAMPLES);
        }
    }

    s_last_cycles_frontend = DWT->CYCCNT - cyc_start;

    /* EL MEDIDOR DE S, añadido el 05/09/2026: sigue el pico del modulo
     * |I+jQ| EN CRUDO de s_i_buf y s_q_buf, ya bajados en frecuencia y
     * filtrados de canal, ANTES de que ninguno de los pasos 1 a 4 de
     * abajo los toque. Asi la lectura refleja el nivel real de
     * radiofrecuencia y no lo que quede de la envolvente despues de que
     * el bloqueador de continua se lleve la portadora. El por que entero
     * esta en el comentario de demod_am_get_signal_peak(). Los tiempos
     * son los mismos que usa el seguidor de pico del automatico de
     * ganancia -ataque instantaneo y s_agc_release para la soltada, paso
     * 4 mas abajo-, solo que con su propio pico y su propio punto de
     * toma: este es solo para enseñarlo y no alimenta nunca el camino de
     * ganancia del audio. Corre en todos los modos que llegan a esta
     * funcion -AM, USB, LSB y NFM por igual-, igual que la medida del
     * silenciador de justo debajo lo hace para AM y NFM; al contrario
     * que el silenciador, esto no se limita a esos dos modos, porque una
     * lectura de fuerza de señal tiene el mismo sentido en banda
     * lateral. */
    /*
     * AL CUADRADO, Y UNA SOLA RAIZ POR BLOQUE - 05/10/2026.
     *
     * Aqui habia una raiz cuadrada POR MUESTRA: 256 por bloque, 96.000 por
     * segundo, en AM, SAM, NFM, USB y LSB -o sea todos los modos que pasan
     * por aqui, sin interruptor que lo apague-. La VSQRT del coprocesador
     * son ~14 ciclos, asi que son 1,5 millones de ciclos por segundo, el
     * 0,8% del chip, para un numero que solo mueve una barra en la pantalla.
     *
     * Y el arreglo ya estaba escrito EN ESTE MISMO FICHERO, veinte lineas
     * mas arriba, en el camino de WFM: seguir el pico AL CUADRADO y sacar
     * una sola raiz al final del bloque. Comparar cuadrados ordena igual que
     * comparar raices -las dos cantidades son positivas-, asi que el pico
     * que sale es EXACTAMENTE el mismo; y para que la caida siga siendo la
     * misma en dB por segundo, la constante de relajacion se eleva tambien
     * al cuadrado, porque pico *= r por muestra equivale a pico2 *= r*r.
     *
     * El camino de AM nunca recibio ese arreglo. Ahora si.
     */
    /*
     * Y DE PASO SE DEJA |z| HECHO - 10/10/2026.
     *
     * Este bucle calcula I²+Q² para cada muestra... y veinte lineas mas
     * abajo el camino de AM lo volvia a calcular DESDE CERO para sacarle la
     * raiz, y el de NFM otra vez mas para el silenciador. Tres pasadas sobre
     * los mismos dos buffers calculando el mismo numero.
     *
     * Ahora se guarda aqui, en s_env[], que es justo donde el camino de AM
     * lo quiere. Los que no lo necesitan -SSB- lo pisan enseguida con su
     * propia extraccion, asi que no cuesta nada.
     *
     * El resultado es bit a bit el mismo: sqrtf() del MISMO m2.
     */
    {
        float sp2 = s_sig_peak * s_sig_peak;
        float r2  = s_agc_release * s_agc_release;
        /*
         * Y EN NFM, LA SUMA DE MAGNITUDES PARA EL SILENCIADOR.
         *
         * En AM el silenciador reutiliza s_env[], que lleva la magnitud. En
         * NFM no puede, porque alli s_env lo pisa el discriminador, asi que
         * recorria OTRA VEZ los dos buffers sacando 256 raices mas sobre el
         * mismo I²+Q² que este bucle acaba de calcular.
         *
         * La raiz hay que hacerla igual -es la metrica, media de magnitud-
         * pero las dos lecturas, los dos productos y la suma se ahorran. La
         * rama se predice perfecta: el modo no cambia dentro del bloque.
         */
        /* Y la suma de magnitudes solo si el silenciador la va a usar:
         * son 256 raices por bloque. Ver sql_hace_falta(). */
        const uint8_t es_nfm = (uint8_t)((s_mode == (uint8_t)DEMOD_MODE_NFM)
                                         && sql_hace_falta());
        /*
         * Y LA SUMA DE I²+Q², QUE ES EL OTRO MOMENTO - 07/12/2026.
         *
         * La necesitan LOS DOS modos con silenciador, no solo FM estrecha:
         * es la que, junto con la media de |z|, da la razon de forma que
         * decide si el bloque es ruido o es señal (ver el bloque de
         * SQL_SUELO_REF_MAG). Y aqui es donde sale casi gratis: m2 ya esta
         * en un registro, asi que son 256 sumas -unos 512 ciclos con la
         * rama, el 0,1 % del presupuesto del bloque- contra una pasada
         * entera mas sobre los dos buffers, que es lo que costaria
         * calcularla en el sitio donde se usa.
         *
         * Con el silenciador apagado no se suma nada: la misma puerta que
         * el resto, ver sql_hace_falta().
         */
        const uint8_t sql_mide = (uint8_t)(((s_mode == (uint8_t)DEMOD_MODE_NFM)
                                            || (s_mode == (uint8_t)DEMOD_MODE_AM))
                                           && sql_hace_falta());
        /*
         * AQUI SE ACUMULABA TAMBIEN LA POTENCIA DEL CANAL PARA EL BARRIDO,
         * Y SE QUITO - 26/10/2026, el mismo dia.
         *
         * Salia gratis -m2 ya estaba calculado y solo se le sumaba-, pero
         * medía el canal ENTERO: en banda lateral eso es un ancho mucho
         * mayor que el de audio, asi que metia en la cuenta kilohercios de
         * ruido que no se oyen y una voz quedaba a ras del margen. La
         * medida esta ahora despues del filtro de audio, que es donde
         * tiene sentido; ver demod_am_get_nivel_db() y el bloque de
         * s_nivel_on, que ademas explica por que solo corre mientras el
         * barrido anda.
         */
        s_sq_sum_mag = 0.0f;
        s_sq_sum_m2  = 0.0f;
        for (n = 0; n < SDR_RX_BLOCK_SAMPLES; n++) {
            float m2 = s_i_buf[n] * s_i_buf[n] + s_q_buf[n] * s_q_buf[n];
            s_env[n] = m2;              /* al CUADRADO todavia: ver abajo */
            if (sql_mide) { s_sq_sum_m2 += m2; }
            if (es_nfm) { s_sq_sum_mag += sqrtf(m2); }
            sp2 *= r2;
            if (m2 > sp2) { sp2 = m2; }
        }
        s_sig_peak = sqrtf(sp2);
    }

    /*
     * ==================================================================
     * LAS EMISORAS HORARIAS QUE SE LEEN DE I/Q, Y AQUI PORQUE AQUI NO HAY
     * MODO - 15/11/2026
     * ==================================================================
     *
     * Esto vivia dentro de la rama de AM, y eso ataba el decodificador al
     * modo de demodulacion sin ningun motivo: I y Q ya estan mezclados a
     * banda base y filtrados de canal ANTES de este punto, que es comun a
     * AM, SAM y las dos bandas laterales. Lo que viene despues -de donde
     * sale el AUDIO- no le importa a un decodificador que no escucha.
     *
     * Avisado por un usuario de RWM, que insistia en que esa emisora «hay
     * que recibirla en BLU». Para oirla, si: es portadora conmutada y en AM
     * no suena. Para contarle los pulsos, no: la manipulacion ES la
     * envolvente de I/Q, y de hecho el camino de RWM se centra solo en la
     * portadora -ver hora_rwm.c- asi que le da igual el modo Y le da igual
     * que el dial este 1 kHz por debajo para oir el batido. Ahora las dos
     * formas de usarlo funcionan, que es lo que habia que arreglar.
     *
     * Las de ENVOLVENTE -DCF77, MSF, WWV, BPM- se quedan en la rama de AM:
     * necesitan s_env[] con la raiz ya hecha, y eso solo existe alli.
     */
    if (dcf77_activo() && dcf77_usa_fase(dcf77_emisora())) {
        uint32_t sub = dcf77_submuestras(dcf77_emisora());
        uint32_t tam = SDR_RX_BLOCK_SAMPLES / sub;
        uint32_t q, j;

        for (q = 0U; q < sub; q++) {
            float si = 0.0f, sq = 0.0f;

            for (j = 0U; j < tam; j++) {
                si += s_i_buf[q * tam + j];
                sq += s_q_buf[q * tam + j];
            }
            /* Quien decide que hacer con I y Q es dcf77.c, que es quien
             * sabe de que emisora se trata. Ver dcf77_feed_iq(). */
            dcf77_feed_iq(si, sq);
        }
    }

    /* 1. Audio extraction - branches by mode. All paths write into
     * s_env[], which steps 2-5 below (DC blocker, audio LPF, AGC,
     * output) consume - WFM's LPF sub-step differs, see step 3. */
    if (s_mode == (uint8_t)DEMOD_MODE_AM) {
        /*
         * |z| = |I + jQ|, SIN COPIARLOS ANTES - 05/10/2026.
         *
         * Aqui se entrelazaban I y Q en un tercer buffer SOLO para poder
         * llamar a arm_cmplx_mag_f32(), que es lo que pide CMSIS. Son 512
         * lecturas y 512 escrituras por bloque -192.000 accesos a memoria
         * por segundo- que no calculan nada: solo mueven los mismos numeros
         * de un sitio a otro.
         *
         * La raiz cuadrada la hace el coprocesador en hardware (VSQRT.F32),
         * asi que el bucle de aqui hace exactamente lo mismo que la rutina
         * de CMSIS, leyendo los dos buffers donde ya estan. El resultado es
         * bit a bit el mismo: es la misma operacion.
         */
        /* El I²+Q² ya lo dejo el bucle del medidor de señal en s_env[]
         * (10/10/2026): aqui solo queda sacarle la raiz. La misma VSQRT
         * sobre el mismo numero, o sea bit a bit lo mismo que antes, pero
         * sin volver a leer los dos buffers ni repetir dos productos y una
         * suma por muestra. */
        for (n = 0; n < SDR_RX_BLOCK_SAMPLES; n++) {
            s_env[n] = sqrtf(s_env[n]);
        }

        /* DCF77 (23/09/2026): una muestra de envolvente por bloque, que a
         * 96 kHz son 375 al segundo - de sobra para distinguir marcas de
         * 100 y 200 ms. Se toma la MEDIA del bloque y no una muestra suelta:
         * promediar 256 muestras ya son 24 dB de ruido menos, gratis, antes
         * incluso del filtro del propio decodificador.
         *
         * Se llama desde la interrupcion a proposito, no desde el bucle
         * principal: las duraciones se miden CONTANDO muestras, asi que
         * perder una porque el bucle principal estuviera ocupado pintando la
         * cascada falsearia un bit. Lo que corre aqui es minimo -un polo, un
         * seguidor de pico y una comparacion- y solo una vez por bloque. */
        /* Solo las de ENVOLVENTE: las de I/Q se alimentan antes, fuera de
         * esta rama, para que no dependan del modo. Ver el bloque de
         * dcf77_feed_iq() mas arriba. */
        if (dcf77_activo() && !dcf77_usa_fase(dcf77_emisora())) {
            /*
             * Cuantas muestras por bloque y de que -envolvente o fase- lo
             * dice la tabla de emisoras de dcf77.c, no este fichero. Aqui
             * solo se parte el bloque en `sub` trozos iguales y se promedia
             * cada uno.
             *
             * Se llama desde la interrupcion a proposito, no desde el bucle
             * principal: las duraciones se miden CONTANDO muestras, asi que
             * perder una porque el bucle principal estuviera ocupado
             * pintando la cascada falsearia un bit.
             *
             * Promediar y no coger una muestra suelta: 256 muestras
             * promediadas son 24 dB de ruido menos, gratis, antes incluso
             * del filtro del propio decodificador. Y en las de fase se
             * promedian I y Q POR SEPARADO y se saca el angulo del
             * promedio - promediar angulos no vale, dan la vuelta -.
             */
            /* El `sub` de la tabla tiene que dividir al bloque: si no
             * dividiera, el ultimo trozo se quedaria corto y las duraciones
             * saldrian mal SIN que nada fallara al compilar. Los valores que
             * usa la tabla son 1, 4 y 8, y 256 los divide a todos. */
            _Static_assert((SDR_RX_BLOCK_SAMPLES % 8U) == 0U
                           && (SDR_RX_BLOCK_SAMPLES % 4U) == 0U,
                           "SDR_RX_BLOCK_SAMPLES no es divisible por los `sub` de k_emisoras[]");
            uint32_t sub = dcf77_submuestras(dcf77_emisora());
            uint32_t tam = SDR_RX_BLOCK_SAMPLES / sub;
            uint32_t q, j;
            float inv = 1.0f / (float)tam;

            for (q = 0U; q < sub; q++) {
                float suma = 0.0f;
                for (j = 0U; j < tam; j++) { suma += s_env[q * tam + j]; }
                dcf77_feed(suma * inv);
            }
        }
    } else if (s_mode == (uint8_t)DEMOD_MODE_SAM) {
        /* Synchronous AM (both sidebands) - see sam.h/sam.c. Same
         * s_i_buf/s_q_buf tap AM's own envelope detector uses (96kHz,
         * post channel-filter) - apply_lo_tune() already treats every
         * non-WFM mode (AM included) with the same low-IF tuning
         * scheme, so the real carrier is already correctly centered
         * near DC here regardless of mode, no special tuning handling
         * needed for SAM specifically. */
        {
        if (!s_sam_init_done) {
            s_sam_margen_puesto = s_sam_margen_hz;
            /*
             * ==========================================================
             * *** EL ANCHO DEL LAZO BAJA DE 200 A 100 Hz - 27/10/2026,
             * revision a fondo de espejos y armonicos. ***
             * ==========================================================
             *
             * SAM rechazaba la banda contraria MUCHISIMO peor que USB con
             * el mismo Hilbert detras, y el espejo nace DENTRO del PLL: una
             * banda lateral encima de la portadora impone modulacion de
             * fase, el lazo la sigue en parte, y el producto de esa
             * oscilacion por la portadora reinyecta la señal en el otro
             * lado. Por eso cae 6 dB por octava, que es la caida de un lazo
             * de segundo orden por encima de su ancho.
             *
             * Medido en sim/sam_banda.c, rechazo de la banda contraria:
             *
             *     ancho      300 Hz    1000 Hz   3800 Hz
             *     200 Hz    -16,4 dB   -22,0 dB  -39,9 dB   <- lo de antes
             *     100 Hz    -20,5      -28,8     -44,6      <- esto
             *      50 Hz    -21,9      -37,8     -48,5
             *      25 Hz    -22,1      -53,2     -51,4
             *
             * Y POR QUE 100 Y NO 50, que ganaria otros nueve dB en el
             * centro: porque a 50 el lazo DEJA DE ENGANCHAR. Medido en
             * sim/sam_debil.c, que es el banco que existe justo para eso:
             * con 50 Hz, una portadora a 200 o 240 Hz del centro y C/N de
             * -6 dB ya no engancha -estando dentro del margen- y encima el
             * aviso de "portadora fuera de alcance" deja de dispararse. Un
             * SAM que no se agarra a una portadora que se mueve no sirve
             * para lo que sirve un SAM.
             *
             * Con 100 pasan los cinco bancos de SAM -sam, sam_banda,
             * sam_debil, sam_nr y sam_sin_eng- y se ganan de 4 a 7 dB. Es
             * el unico punto del barrido donde se gana sin perder nada
             * medible.
             *
             * (200.0f era el valor de WDSP, de donde viene este lazo.
             * Apartarse de la referencia esta medido, no elegido.)
             *
             * Y en 300 Hz el rechazo se queda clavado en -22 por mucho que
             * se estreche: alli ya no manda el lazo sino el propio Hilbert
             * de 63 tomas, que a 300 Hz rechaza 27 dB. Ver s_fil_lo[].
             */
            sam_init(&s_sam, demod_am_active_fs_hz(),
                     (float32_t)s_sam_margen_puesto, 100.0f, 65.0f / 75.0f);
            s_sam_init_done = 1u;
        } else if (s_sam_margen_puesto != s_sam_margen_hz) {
            /* El ajuste se ha movido con la radio andando. Una comparacion
             * por bloque -cada 2,7 ms- y nada mas; ver demod_am.h. */
            s_sam_margen_puesto = s_sam_margen_hz;
            sam_margen_pon(&s_sam, (float32_t)s_sam_margen_puesto,
                           demod_am_active_fs_hz());
        }
        /*
         * EL BLOQUE ENTERO DE UNA LLAMADA - 05/10/2026.
         *
         * Aqui habia un bucle llamando a sam_step() 256 veces. Lo que cuesta
         * eso de mas no es el bucle: es que entre llamada y llamada el
         * compilador tiene que dar por perdido todo lo que tenia en
         * registros, asi que el estado del PLL -doce variables- iba y venia
         * a memoria en CADA muestra. Con el bucle dentro de sam.c va una
         * vez, al final. Ver sam_bloque().
         */
        /*
         * ==============================================================
         * Y UNA SOLA BANDA, SI SE PIDE - 11/10/2026
         * ==============================================================
         *
         * sam.h lo tenia escrito como pendiente desde agosto: el codigo
         * del que se porto traia SAML/SAMU y se dejaron fuera porque "no
         * habia coeficientes Hilbert verificados" y se prefirio entregar
         * un SAM de dos bandas correcto antes que adivinarlos.
         *
         * ESE BLOQUEO YA NO EXISTE. Esta radio tiene desde entonces un
         * Hilbert de 63 derivaciones a 12 kHz, verificado y con banco
         * propio: el que hace USB y LSB. Lo que faltaba no eran
         * coeficientes, era darse cuenta de que ya estaban.
         *
         * Y NO HACE FALTA NADA MAS, porque el PLL ya calcula por muestra
         * la senal desrotada por la portadora que ha recuperado -sus c0 y
         * c1-, y eso es exactamente lo que come la cadena de banda
         * lateral. SAM superior es "demodulacion USB con el oscilador
         * enganchado a la portadora en vez de libre".
         *
         * SE REUTILIZAN EL DIEZMADOR, EL HILBERT Y EL INTERPOLADOR de
         * USB/LSB, sin estado nuevo: SAM y banda lateral estan en el
         * mismo else-if, o sea que nunca corren a la vez. Es el mismo
         * criterio con el que WFM y NFM comparten s_fm_i_prev, y esta
         * dicho alli. Cambiar de modo deja un transitorio del largo del
         * filtro -3,7 ms- que no se oye.
         *
         * Y SIN UN BUFFER NUEVO: sam_nucleo() lee las dos entradas a
         * locales ANTES de escribir ninguna salida, asi que las salidas
         * pueden ir encima de las entradas, cada una en su sitio.
         *
         * El filtro de canal, por cierto, NO sirve para esto: es un
         * biquad real aplicado a I y a Q por separado, o sea simetrico
         * por construccion. Y despues del detector las dos bandas estan
         * sumadas y ya no se separan. Tenia que ser aqui, en complejo y
         * antes de quedarse con la parte real.
         */
        /*
         * ==============================================================
         * SIN ENGANCHE NO HAY DEMODULACION SINCRONA: HAY AM - 13/10/2026
         * ==============================================================
         *
         * Pedido por un usuario.
         *
         * Y es exactamente lo que tiene que pasar con un detector de
         * producto cuyo oscilador no esta enganchado: lo que sale es la
         * señal batida contra un oscilador que esta a otra frecuencia, y
         * esa diferencia es un tono. Cuanto mas desafinado, mas agudo.
         *
         * LA V4.61 LO EMPEORO, y hay que decirlo: al bajar el margen de
         * enganche de 4.000 a 100 Hz -para que el lazo no se fuera con la
         * emisora de al lado- se gano eso y se perdio esto, porque ahora
         * una portadora a 400 Hz ya no se puede alcanzar y el lazo se
         * queda contra el tope pitando. Antes enganchaba y no pitaba.
         *
         * LA SALIDA NO ES ELEGIR ENTRE LAS DOS COSAS. Un SAM desenganchado
         * no tiene nada que ofrecer: su gracia -no distorsionar cuando la
         * portadora se desvanece- solo existe estando enganchado. Asi que
         * cuando no lo esta, lo que sale es la ENVOLVENTE, o sea AM de
         * toda la vida: no pita, suena como el modo AM, y en cuanto el
         * lazo engancha se pasa a la demodulacion sincrona sin que nadie
         * tenga que tocar nada.
         *
         * SE CRUZA, NO SE CONMUTA: `s_sam_mezcla` va de 0 a 1 con una
         * constante de tiempo de unos 50 ms. Conmutar de golpe entre dos
         * señales que no tienen la misma continua es un golpe en el
         * altavoz, y el enganche entra y sale varias veces seguidas
         * cuando la portadora esta justo en el limite.
         *
         * Y SIN UN BUFFER NUEVO: s_env trae todavia I^2+Q^2 -lo dejo el
         * bucle del medidor de señal-, asi que la envolvente sale de ahi
         * con una raiz, y la salida del SAM se escribe encima de s_i_buf,
         * que a partir de ese punto ya no lo lee nadie.
         */
        {
            uint8_t eng = sam_enganchado(&s_sam);
            float32_t objetivo = eng ? 1.0f : 0.0f;

            /* Un bloque son 256 muestras: a 96 kHz, 2,7 ms. 0,05 por
             * bloque son unos 50 ms de constante de tiempo. */
            s_sam_mezcla += 0.05f * (objetivo - s_sam_mezcla);
            if (s_sam_mezcla > 0.999f) { s_sam_mezcla = 1.0f; }
            if (s_sam_mezcla < 0.001f) { s_sam_mezcla = 0.0f; }
        }

        if (s_sam_mezcla >= 1.0f) {
            /* Enganchado del todo: el camino de siempre, sin pagar ni una
             * multiplicacion de mas. */
            if (s_sam_banda == (uint8_t)SAM_BANDA_AMBAS) {
                sam_bloque(&s_sam, s_i_buf, s_q_buf, s_env,
                           (uint32_t)SDR_RX_BLOCK_SAMPLES,
                           demod_am_active_fs_hz());
            } else {
                sam_banda_lateral(s_i_buf, s_q_buf, s_env, 1.0f);
            }
        } else if (s_sam_banda != (uint8_t)SAM_BANDA_AMBAS) {
            /*
             * ==========================================================
             * Y CON UNA SOLA BANDA, LO QUE NO HAY ES AM - 22/10/2026
             * ==========================================================
             *
             * Avisado por un usuario del repositorio.
             *
             * A SAM-U/SAM-L no se llega por gusto: se llega porque hay
             * otra emisora pisando por un lado. Volver a la envolvente
             * -que es lo que hace la rama de abajo, y para las dos bandas
             * esta bien- devuelve ENTERA esa intrusa, porque el detector
             * de envolvente no sabe separar bandas: es su naturaleza.
             *
             * Medido en sim/sam_sin_eng.c, portadora a 900 Hz de la
             * sintonia e intrusa tan fuerte como la buena: con las dos
             * bandas y con la superior salia EL MISMO numero hasta la
             * unidad, con la intrusa 7,7 dB por encima del tono bueno. O
             * sea que sin enganche elegir banda no hacia nada.
             *
             * Asi que aqui no se cruza hacia la envolvente: se cruza
             * hacia BANDA LATERAL DE FRECUENCIA FIJA, o sea el mismo
             * camino pero con el oscilador quieto en la sintonia. Es
             * literalmente la cadena del modo USB/LSB, con su rechazo de
             * la otra banda, y el lazo sigue corriendo por debajo para
             * volver solo a la demodulacion sincrona en cuanto pueda.
             *
             * El cruce lo hace el propio nucleo del SAM sin un segundo
             * buffer -quedan 5.676 bytes de RAM-: ver sam_bloque_cuad_mez().
             *
             * LO QUE CUESTA: con el oscilador quieto, la portadora se oye
             * como un tono, porque eso es escuchar en banda lateral algo
             * que lleva portadora. Se quita girando el mando, que es
             * justo lo que no arreglaba nada cuando lo que sonaba era la
             * intrusa.
             */
            sam_banda_lateral(s_i_buf, s_q_buf, s_env, s_sam_mezcla);
        } else {
            float32_t media = 0.0f;
            float32_t k = s_sam_mezcla;
            uint32_t m;

            /* La envolvente, de lo que s_env ya traia, y su media para
             * quitarle la portadora: la salida del SAM no la lleva -se la
             * quita su nivelador- y mezclar una con continua y otra sin
             * ella movería la continua con la mezcla. */
            for (m = 0U; m < (uint32_t)SDR_RX_BLOCK_SAMPLES; m++) {
                s_env[m] = sqrtf(s_env[m]);
                media += s_env[m];
            }
            media /= (float32_t)SDR_RX_BLOCK_SAMPLES;

            /* Aqui ya solo se llega con las DOS bandas: el caso de una
             * sola se va por la rama de arriba. */
            sam_bloque(&s_sam, s_i_buf, s_q_buf, s_i_buf,
                       (uint32_t)SDR_RX_BLOCK_SAMPLES,
                       demod_am_active_fs_hz());
            for (m = 0U; m < (uint32_t)SDR_RX_BLOCK_SAMPLES; m++) {
                s_env[m] = k * s_i_buf[m] + (1.0f - k) * (s_env[m] - media);
            }
        }
        }
    } else if (s_mode == (uint8_t)DEMOD_MODE_NFM) {
        /* NFM: same discriminator as WFM (see fm_discriminate()'s
         * comment), but on the down-mixed + NFM_CHF_COEFFS-filtered
         * I/Q from steps 0b/0c above, not the raw signal - see
         * demod_am.h's NFM note on why NFM keeps that narrowband
         * front-end instead of skipping it like WFM does. */
        fm_discriminate(s_i_buf, s_q_buf, s_env, NFM_DISC_GAIN, SDR_RX_BLOCK_SAMPLES);

        /*
         * APRS, 24/09/2026. Se engancha AQUI y no donde los otros cinco:
         * el paquete de VHF va en FM, asi que sus dos tonos salen del
         * discriminador, no del camino de banda lateral.
         *
         * Y se coge JUSTO al salir del discriminador, antes del filtro de
         * audio y antes del silenciador. Lo del silenciador no es un detalle:
         * en paquete no hay portadora continua, las tramas son rafagas de
         * medio segundo con silencio en medio, y un silenciador que abre
         * cuando ya ha empezado la trama se come las banderas del principio -
         * que son precisamente con las que el lazo de reloj se engancha-.
         */
        if (ax25_activo()) {
            ax25_process(s_env, SDR_RX_BLOCK_SAMPLES);
            aprs_scope_feed(s_env, SDR_RX_BLOCK_SAMPLES);
        }
        /*
         * Y AIS, del mismo sitio exacto y por las mismas razones: crudo, a
         * la salida del discriminador, antes del filtro de audio y ANTES
         * DEL SILENCIADOR.
         *
         * Lo del silenciador importa aqui todavia mas que en el APRS: una
         * rafaga de AIS dura 26,7 milisegundos - la mitad que una de
         * paquete - y empieza con 24 bits de preambulo que son justo con
         * los que el lazo de reloj se engancha. Un silenciador que abra
         * cuando la rafaga ya ha empezado se come el preambulo entero y no
         * queda nada con lo que sincronizar.
         */
        if (ais_modo_activo()) {
            ais_modo_mete(s_env, (uint16_t)SDR_RX_BLOCK_SAMPLES);
        }
        /*
         * SSTV POR FM - 13/10/2026.
         *
         * Pedido por un usuario.
         *
         * Y es verdad: en onda corta la SSTV va por banda lateral, pero en
         * dos metros va en FM, que es donde esta la ISS. El decodificador
         * es EL MISMO -mide la frecuencia instantanea de un tono de audio,
         * y le da igual de donde venga ese audio-; lo unico que cambia es
         * por donde se le mete.
         *
         * Es exactamente el reparto que ya hacen el APRS y el AIS aqui
         * arriba: el mismo decodificador, dos sitios de entrada segun el
         * modo. Lo que se elige con "SSTV" o "SSTV-FM" en la lista de
         * modos no es otro decodificador, es otro camino.
         *
         * Y AQUI SE DIEZMA, que es lo unico que tiene miga. Los otros dos
         * se comen el audio a la tasa del discriminador -48 o 96 kHz- pero
         * el de SSTV arranca con sstv_start(DEMOD_DEC_FS_HZ), o sea a 12
         * kHz, igual por los dos caminos: asi no hay dos relojes de linea
         * distintos segun el modo, que es la clase de diferencia que luego
         * sale como una foto torcida sin que se vea por que. A 96 kHz,
         * ademas, su discriminador costaria ocho veces mas dentro de la
         * interrupcion de audio.
         *
         * SE REUSAN EL DIEZMADOR Y EL BUFFER DE LA REDUCCION DE RUIDO, y
         * no es dejadez: ese par solo trabaja con AM o SAM y con el NR o
         * el notch puestos (ver el paso 2e), o sea que en NFM esta parado.
         * Montar un segundo juego serian cientos de bytes de SRAM, y hoy
         * quedan menos de tres mil, para que uno de los dos este siempre
         * sin usar. Los dos usos no pueden coincidir: aquel pide AM o SAM
         * y este es NFM.
         *
         * CRUDO, antes del filtro de audio y ANTES DEL SILENCIADOR, por lo
         * mismo que el APRS y el AIS: una foto son dos minutos seguidos de
         * señal y un silenciador que abra tarde se come la cabecera VIS,
         * que es con lo que el decodificador sabe que modo es.
         */
        if (sstv_activo()) {
            arm_fir_decimate_f32(&s_nr_decim_inst, s_env, s_nr_buf,
                                 SDR_RX_BLOCK_SAMPLES);
            sstv_process(s_nr_buf, s_dec_block_samples);
        }
    } else {
        /* SSB (USB/LSB), phasing method at a DECIMATED rate - see the
         * PIPELINE comment above DECIM_COEFFS and demod_am.h's SSB
         * note. */
        float32_t sign = (s_mode == (uint8_t)DEMOD_MODE_USB) ? SSB_USB_SIGN : SSB_LSB_SIGN;

        /* 1. Decimate channel-filtered I and Q by DECIM_FACTOR (4): 128
         * samples @ 48kHz -> 32 samples @ 12kHz (was by 16: 512 @
         * 192kHz -> 32 @ 12kHz before 04/08/2026 - see sdr_rx.h's
         * SDR_RX_BLOCK_SAMPLES comment), anti-aliased by DECIM_COEFFS
         * inside the same call. */
        arm_fir_decimate_f32(&s_decim_i_inst, s_i_buf, s_i_dec, SDR_RX_BLOCK_SAMPLES);
        arm_fir_decimate_f32(&s_decim_q_inst, s_q_buf, s_q_dec, SDR_RX_BLOCK_SAMPLES);

        /*
         * HFDL SE ENGANCHA AQUI. 25/09/2026.
         *
         * Justo despues del diezmado y ANTES del Hilbert, porque HFDL quiere
         * la I/Q a 12 kHz tal cual - su mezclador se lleva la subportadora de
         * 1.440 Hz a banda base el solo (ver hfdl_iq_mixer.h). Lo que viene
         * despues en esta funcion es la maquinaria de banda lateral, que a
         * HFDL no le sirve de nada.
         *
         * Es el mismo punto de la cadena del que sale su version, y ademas
         * el unico donde existe la pareja I/Q: dos pasos mas abajo ya solo
         * hay audio real.
         *
         * ESTO CORRE EN LA INTERRUPCION DEL DMA. Lo que hace por bloque es
         * la parte barata de HFDL -mezclar, remuestrear, filtrar,
         * sincronizar-; el Viterbi NO esta aqui, se queda pendiente y lo
         * corre hfdl_modo_poll() desde el bucle principal. Si algun dia
         * alguien mueve el Viterbi aqui, el sintoma sera el audio cortado,
         * no un error de compilacion - por eso queda dicho.
         */
        if (hfdl_modo_activo()) {
            hfdl_modo_mete(s_i_dec, s_q_dec, s_dec_block_samples);
        }

        fases_combina(s_i_dec, s_q_dec, sign, s_ssb_dec);

        /*
         * --- RTTY INTEGRATION (added 08/08/2026, first draft) ---
         *
         * USB/LSB only, per the project owner - RTTY is two audio
         * tones inside an SSB passband, there's no meaning to it in
         * AM/NFM/WFM. Reads s_ssb_dec BEFORE NR (2d, right below)
         * touches it - deliberately RAW SSB audio, not NR'd: spectral
         * subtraction is tuned for voice intelligibility, and could
         * smear or distort two narrow FSK tones in ways that hurt
         * Goertzel tone detection (rtty.c's whole decode depends on
         * accurately telling two specific frequencies apart) more
         * than it helps. Same "s_ssb_dec is ALREADY at the rate this
         * wants, no extra decimation needed" reuse as NR just above -
         * see nr_ss_get_enabled()'s comment for that reasoning, it
         * applies here identically. Gated on rtty_get_enabled() the
         * same way NR is: skipped entirely while off, not just a
         * transparent no-op - zero extra ISR cycles (see rtty.h's
         * RTTY_ENABLED comment for how this defaults to on/off).
         *
         * READ-ONLY - rtty_process() never modifies s_ssb_dec, unlike
         * nr_ss_process() right below, so call order relative to NR
         * only matters for what RTTY sees, not for correctness of
         * what NR sees afterward.
         */
        if (rtty_get_enabled()) {
            rtty_process_chunks(s_ssb_dec, s_dec_block_samples);
        }
        /*
         * CW, 21/09/2026. Mismo sitio, mismo buffer y mismas razones que
         * el RTTY de justo arriba: audio SSB crudo antes de la reduccion
         * de ruido, porque la reduccion esta pensada para que se entienda
         * una voz y lo que hace con un tono estrecho no ayuda a un
         * detector que vive de medir ese tono; y ya esta a 12 kHz, que es
         * lo que este modulo quiere, asi que no se diezma dos veces.
         * Tambien de solo lectura, tambien saltado del todo cuando esta
         * apagado.
         */
        if (cw_get_enabled()) {
            cw_process_chunks(s_ssb_dec, s_dec_block_samples);
        }
        /*
         * NAVTEX, 24/09/2026. Mismo sitio, mismo buffer, mismas razones:
         * audio de banda lateral crudo antes de la reduccion de ruido -que
         * esta pensada para que se entienda una voz y lo que hace con dos
         * tonos estrechos no ayuda a un detector que vive de medirlos- y ya
         * a 12 kHz, que es lo que este modulo quiere. Tambien de solo
         * lectura y tambien saltado del todo cuando esta apagado.
         *
         * A diferencia del RTTY y del CW, este NO se trocea: navtex_process()
         * acepta cualquier n porque trabaja muestra a muestra, sin ventana de
         * bloque. Su ventana es la media movil de un bit, que lleva por
         * dentro.
         */
        if (navtex_activo()) {
            navtex_process(s_ssb_dec, s_dec_block_samples);
        }
        /*
         * Paquete de HF, 07/10/2026. Mismo sitio, mismo buffer y mismas
         * razones que los tres de arriba: audio de banda lateral crudo
         * antes de la reduccion de ruido, y ya a 12 kHz. El APRS de VHF
         * usa ESTE MISMO ax25_process() pero desde el otro sitio -la
         * salida del discriminador de FM, mas arriba en este fichero-, y
         * los dos no pueden estar activos a la vez porque el modo es uno
         * solo: aquel es NFM y este banda lateral.
         *
         * ax25_process() acepta cualquier n: trabaja muestra a muestra
         * contra su propio reloj de bit, sin ventana de bloque.
         */
        if (ax25_activo()) {
            ax25_process(s_ssb_dec, s_dec_block_samples);
        }
        /*
         * DSC, 07/10/2026. Mismo sitio, mismo buffer y mismas razones que
         * los anteriores: audio de banda lateral crudo antes de la
         * reduccion de ruido -que esta pensada para que se entienda una voz
         * y lo que hace con dos tonos estrechos no ayuda a un detector que
         * vive de medirlos- y ya a DEMOD_DEC_FS_HZ, que es lo que quiere.
         *
         * Acepta cualquier n: trabaja muestra a muestra contra su propio
         * reloj de bit, sin ventana de bloque.
         */
        if (dsc_activo()) {
            dsc_process(s_ssb_dec, s_dec_block_samples);
        }
        /*
         * PSK31, 28/09/2026. Mismo sitio, mismo buffer, mismas razones, y
         * aqui la de la reduccion de ruido es la mas clara de todas: lo
         * que este decodificador mide es la FASE de una portadora de
         * 31 Hz de ancho, y la sustraccion espectral cambia amplitudes por
         * bandas - o sea que le mueve la fase justo donde vive la señal.
         * Cruda.
         *
         * Tampoco se trocea: psk31_process() acepta cualquier n porque
         * trabaja muestra a muestra. Lo que hace por muestra es girar un
         * fasor (cuatro multiplicaciones) y acumular; el filtro adaptado
         * es una suma corrida, O(1), y corre una de cada doce muestras.
         * No hay nada caro aqui dentro.
         */
        if (psk31_activo()) {
            psk31_process(s_ssb_dec, s_dec_block_samples);
        }
        /*
         * WEFAX, 24/09/2026. El cuarto oyente del mismo buffer. Aqui la
         * reduccion de ruido importaria MAS que en los otros tres si se
         * aplicara: lo que este decodificador mide es la FRECUENCIA
         * instantanea de un tono, y la sustraccion espectral cambia
         * amplitudes por bandas - o sea que le movería el brillo de la imagen
         * en funcion de la frecuencia. Cruda, como los demas.
         */
        if (wefax_activo()) {
            wefax_process(s_ssb_dec, s_dec_block_samples);
        }
        /* SSTV, 24/09/2026. El quinto oyente del mismo buffer, y por las
         * mismas razones que el fax: mide la frecuencia instantanea de un
         * tono, asi que la reduccion de ruido le movería el brillo de la foto
         * segun la frecuencia. Cruda. */
        if (sstv_activo()) {
            sstv_process(s_ssb_dec, s_dec_block_samples);
        }
        /*
         * FELD-HELL, 06/10/2026. El sexto oyente del mismo buffer, y el mas
         * barato de todos: solo mide la ENVOLVENTE -valor absoluto y un
         * suavizado de un cuarto de punto-, porque lo que se manipula ahi es
         * la portadora entera. Ni transformadas ni discriminador. Crudo como
         * los demas: la sustraccion espectral le movería el brillo de los
         * puntos y aqui el brillo ES el dato.
         */
        if (hell_activo()) {
            hell_process(s_ssb_dec, s_dec_block_samples);
        }
        /*
         * FT8, 25/09/2026. El sexto oyente del mismo buffer, y el unico que
         * NO decodifica aqui dentro.
         *
         * ft8_modo_come() solo convierte a entero y remuestrea de 12000 a
         * 3200: coste acotado y proporcional al bloque, como los cinco de
         * arriba. Lo caro del FT8 -la FFT de cada subbloque y, al cerrarse la
         * ranura de 15 s, el decodificador entero, que se lleva sus buenos
         * cientos de milisegundos- corre en ft8_modo_tick(), desde el bucle
         * principal. Meterlo aqui seria colgar el audio cada 15 segundos.
         *
         * Cruda, como las otras cinco, y por el mismo motivo de siempre: lo
         * que el FT8 mide son ocho tonos muy juntos y muy debiles, justo lo
         * que la sustraccion espectral se lleva por delante.
         */
        if (ft8_modo_activo()) {
            ft8_modo_come(s_ssb_dec, s_dec_block_samples);
        }
        /*
         * Y WSPR, del mismo sitio y por las mismas razones que FT8: la
         * banda lateral ya diezmada a 12 kHz, cruda -lo que WSPR busca son
         * cuatro tonos separados 1,46 Hz y treinta dB por debajo del ruido,
         * o sea exactamente lo que la sustraccion espectral se lleva-.
         *
         * Lo que hace aqui por bloque es mezclar a banda base y diezmar por
         * 32 hasta 375 Hz: coste acotado y proporcional al bloque. La
         * correlacion de sincronismo y el decodificador de Fano NO estan
         * aqui: corren en wspr_modo_poll(), desde el bucle principal, una
         * vez cada dos minutos. Meterlos aqui cortaria el audio durante
         * cientos de milisegundos cada vez que acaba una emision.
         *
         * wspr_modo_mete() se va sin hacer nada mientras no hay captura
         * abierta, que son dos de cada dos minutos y medio.
         */
        if (wspr_modo_activo()) {
            wspr_modo_mete(s_ssb_dec, s_dec_block_samples);
        }
        /*
         * Y ALE, del mismo sitio: banda lateral ya diezmada a 12 kHz. Lo que
         * hace por bloque son ocho Goertzel de 96 muestras cuatro veces por
         * simbolo; el Golay y la busqueda de palabra van detras, en el mismo
         * sitio, porque tambien son baratos (299 vueltas de un XOR).
         *
         * Cruda como las demas: los ocho tonos de ALE estan separados 250 Hz
         * y la sustraccion espectral, que se lleva bien lo que parece ruido,
         * se llevaria por delante los que llegan justos.
         */
        if (ale_modo_activo()) {
            ale_modo_mete(s_ssb_dec, (uint16_t)s_dec_block_samples);
        }
        /*
         * Y JTTY, del mismo sitio y cruda como las demas: la banda lateral
         * ya diezmada a 12 kHz. Lo que busca son cuatro tonos separados
         * 31,25 Hz, o sea justo del tamaño que la sustraccion espectral se
         * lleva por delante tomandolo por ruido.
         *
         * Lo que hace por bloque es mezclar, diezmar por 24 y una DFT de
         * 16 puntos en 32 frecuencias cada media fila de simbolo -cada 16
         * ms-, mas la correlacion de sincronismo. Todo acotado y
         * proporcional al bloque. El Viterbi de 512 estados NO esta aqui:
         * corre en jtty_modo_poll(), desde el bucle principal, porque ahi
         * dentro cortaria el audio.
         */
        if (jtty_modo_activo()) {
            jtty_modo_mete(s_ssb_dec, (uint16_t)s_dec_block_samples);
        }
        /*
         * Y el identificador de tramas, del mismo sitio y por la misma
         * razon que los cuatro de arriba: la banda lateral ya diezmada a
         * 12 kHz. CRUDA, ademas, y aqui importa mas que nunca -lo que mide
         * es cuanto se parece la señal a si misma, y la sustraccion
         * espectral cambia justo eso-.
         *
         * Lo que hace por bloque es un oscilador de ocho valores y una
         * suma: acotado y proporcional al bloque. Las dos transformadas de
         * 2048 puntos NO estan aqui, van en stanag_modo_poll() desde el
         * bucle principal.
         */
        if (stanag_modo_activo()) {
            stanag_modo_mete(s_ssb_dec, (uint16_t)s_dec_block_samples);
        }
        /*
         * Y el modo IDENT, que come del MISMO sitio: la banda lateral ya
         * diezmada a 12 kHz. Comparte el motor con STANAG -stanag_det.c- y
         * la misma RAM prestada, asi que los dos no pueden estar encendidos
         * a la vez; de eso se encarga la tabla de modos, que son dos filas
         * distintas. Ver ident.h.
         */
        if (ident_modo_activo()) {
            ident_modo_mete(s_ssb_dec, (uint16_t)s_dec_block_samples);
        }
        /* El osciloscopio de sintonia lo comparten los dos: al RTTY le
         * ensena donde caen las dos frecuencias y al CW donde cae el
         * tono, que es exactamente lo que hay que mirar para sintonizar
         * en cada caso. Se alimenta UNA vez, aunque nunca puedan estar
         * los dos encendidos a la vez: si algun dia lo estuvieran, dos
         * llamadas meterian el audio dos veces en el mismo acumulador.
         * Ver rtty_scope.h para por que esta FFT es aparte de la del
         * espectro. Barato: aqui solo se acumula en un anillo, la FFT
         * corre luego desde el bucle principal. */
        /*
         * Y EL PAQUETE DE HF FALTABA EN ESTA LISTA - 19/10/2026.
         *
         * Avisado por el usuario: al elegir PKT300 el espectro se quedaba
         * sin moverse.
         *
         * Y no se movia porque en PKT300 el espectro YA NO ESTA: es un modo
         * digital, asi que digi_panel_active() dice que si y el bucle
         * principal pinta el osciloscopio de sintonia en su sitio. Pero el
         * osciloscopio no estaba nombrado aqui, o sea que no recibia una
         * sola muestra: rtty_scope_frame_ready() nunca decia que si,
         * rtty_scope_draw() se volvia sin pintar nada, y en pantalla
         * quedaba congelado lo ultimo que hubiera dibujado el espectro. El
         * decodificador funcionaba perfectamente; desde fuera parecia una
         * radio colgada.
         *
         * Es EL MISMO fallo que el del APRS -ver aprs_scope_feed(), unas
         * cuantas lineas mas arriba- una rama mas alla: aquel era el camino
         * de FM y este el de banda lateral. El APRS se arreglo alli y esta
         * lista se quedo como estaba, porque ax25_activo() ya aparecia...
         * en la otra rama, que en LSB no corre.
         *
         * Lo que impide la sexta vez es tools/osci_check.py, que deriva de
         * k_demod_modes[] que modos ensenan el osciloscopio y exige que
         * cada uno este nombrado en la rama de audio que le toca.
         */
        if (rtty_get_enabled() || cw_get_enabled() || navtex_activo()
            || wefax_activo() || sstv_activo() || ft8_modo_activo()
            || psk31_activo() || dsc_activo() || ax25_activo()) {
            rtty_scope_feed(s_ssb_dec, s_dec_block_samples);
        }

        /* 2d. NR (Spectral Subtraction), USB/LSB - IN PLACE on
         * s_ssb_dec, which is ALREADY at the 12kHz rate nr_ss_process()
         * wants (see nr_ss.h's NR_SS_BLOCK_SAMPLES comment) - unlike
         * AM below, SSB needs NO separate decimate/interpolate pair
         * around it: piggybacking on this chain's own existing
         * decimation avoids interpolating this audio up to 192kHz
         * (step 3, right below) only to immediately decimate it back
         * down again for NR and interpolate AGAIN - a wasted round
         * trip discovered 04/08/2026 once NR pushed the ISR up against
         * the controller's limit in SSB specifically, as the project
         * owner reported - this is that fix. AM has no equivalent
         * already-decimated buffer to reuse (its envelope only ever
         * exists at the full 512-sample/192kHz s_env[]), so it still
         * goes through its own dedicated decimate/interpolate pair -
         * see the 3b. NR block below. */
        if (nr_ss_get_enabled()) {
            uint32_t nr_t0 = DWT->CYCCNT;
            nr_ss_process_chunks(s_ssb_dec, s_dec_block_samples);
            nr_ssb_cycles = DWT->CYCCNT - nr_t0;
        }

        /*
         * Notch automatico, etapa 35. Va AQUI, en el mismo sitio y a la
         * misma tasa de 12 kHz que la reduccion de ruido, y DESPUES de
         * ella a proposito: la reduccion trabaja por sustraccion
         * espectral y no le molesta una portadora, pero al notch si le
         * molesta el ruido, asi que cuanto mas limpio le llegue el audio
         * mejor predice. Apagado no cuesta ni un ciclo - ver
         * anotch_process(). */
        if (notch_permitido()) {
            anotch_process(s_ssb_dec, s_dec_block_samples);
        }

        /* 3. Interpolar el audio de banda lateral de 12 kHz -ya con la
         * reduccion de ruido aplicada arriba, si estaba encendida- de
         * vuelta a la velocidad de radiofrecuencia ACTIVA: 96 o 48 kHz,
         * ver demod_am_active_fs_hz(); s_env[] son 256 muestras. Lo de
         * "192 kHz (32 muestras -> 512)" que ponia aqui es de antes de
         * que bajara la velocidad -corregido el 30/09/2026; el factor de
         * interpolacion por 16 de abajo es el que sigue siendo cierto, y
         * es lo que importa aqui-. Va directo a s_env[], y todo lo que
         * viene detras -bloqueador de continua, paso bajo de audio,
         * automatico de ganancia y salida- es compartido con el AM, sin
         * cambios. INTERP_COEFFS lleva dentro la ganancia por 16 que
         * compensa lo que se pierde al meter ceros; ver el comentario de
         * LA CADENA: sin ella, esto sale a la decimosexta parte del
         * volumen. */
        arm_fir_interpolate_f32(&s_interp_inst, s_ssb_dec, s_env, s_dec_block_samples);
    }

    /*
     * --- Squelch (AM + NFM only - see demod_am.h's squelch block
     * comment) --- RF-level metric: average magnitude of the SAME
     * down-mixed, channel-filtered I/Q that just fed AM's envelope
     * detector or NFM's discriminator above (s_i_buf/s_q_buf are
     * read-only in both, still valid here) - a hardware-VSQRT
     * sqrtf() per sample, same cost class as AM's own
     * arm_cmplx_mag_f32() call, just done as a scalar accumulation
     * since only the block's average is needed here, not a full
     * per-sample magnitude array.
     *
     * WFM and SSB don't get a squelch: WFM's front-end skips the
     * channel filter entirely (see demod_am.h's WFM note), so there's
     * no equivalent "in-channel RF level" to measure the same way;
     * SSB could in principle reuse this exact metric (it shares the
     * same down-mix + CHF_COEFFS front-end AM does), but wasn't asked
     * for and isn't wired up - straightforward to add the same way if
     * it's ever wanted.
     */
    if (!sql_hace_falta()) {
        /*
         * APAGADO ES APAGADO, Y NO SE PAGA - 27/10/2026. Ver
         * sql_hace_falta() para por que "apagado" aqui se puede demostrar
         * y no es un numero elegido.
         *
         * *** Y EL SILENCIADOR SE DEJA ABIERTO, que es la unica parte de
         * esto que puede romper algo. *** Quien silencia el audio es la
         * bandera, no el bucle: si el usuario sube el silenciador, cierra
         * en una frecuencia vacia y vuelve a bajarlo al suelo, el bucle
         * deja de correr con la bandera CERRADA y la radio se queda muda
         * para siempre. Dejandola abierta aqui, bajar el mando al suelo
         * vuelve a abrir, que es lo que el suelo promete.
         */
        s_squelch_open = 1U;
    } else if (s_mode == (uint8_t)DEMOD_MODE_AM
               || s_mode == (uint8_t)DEMOD_MODE_NFM) {
        float32_t sum = 0.0f;
        float mag_db, media, nivel;
        float half_hyst = SQUELCH_HYSTERESIS_DB * 0.5f;

        /*
         * EN AM ESTAS RAICES YA ESTAN HECHAS - 05/10/2026.
         *
         * Otras 256 raices cuadradas por bloque, 96.000 por segundo, y en
         * modo AM son EXACTAMENTE las mismas que arm_cmplx_mag_f32() acaba
         * de escribir en s_env[] en el paso 1. Entre aquel bucle y este no
         * hay nadie que toque s_env -el DCF77 lo lee, no lo escribe-, asi
         * que la magnitud sigue ahi entera.
         *
         * En NFM no se puede reutilizar: alli s_env lleva la salida del
         * discriminador, que es otra cosa. De ahi el reparto por modo.
         */
        if (s_mode == (uint8_t)DEMOD_MODE_AM) {
            for (n = 0; n < SDR_RX_BLOCK_SAMPLES; n++) {
                sum += s_env[n];
            }
        } else {
            /* Y EN NFM YA ESTA SUMADA - 10/10/2026. Aqui habia otra pasada
             * entera sobre s_i_buf/s_q_buf con 256 raices, sobre el mismo
             * I²+Q² que el medidor de señal habia calculado veinte lineas
             * antes. Ahora la suma la deja hecha aquel bucle. Las raices son
             * las mismas y el orden de acumulacion tambien, asi que el
             * numero es bit a bit el de antes. */
            sum = s_sq_sum_mag;
        }
        /* +1.0f before the log so true silence (sum=0) gives
         * 20*log10(1)=0dB instead of log10(0)=-inf - a harmless
         * floor, not a meaningful "0dB" reading. */
        media  = sum / (float)SDR_RX_BLOCK_SAMPLES;
        mag_db = 20.0f * log10f(media + 1.0f);

        s_squelch_level_db = SQUELCH_LEVEL_ALPHA * s_squelch_level_db
                              + (1.0f - SQUELCH_LEVEL_ALPHA) * mag_db;

        /*
         * ==============================================================
         * EL SUELO DE RUIDO DEL CANAL, Y LA CORRECCION QUE SALE DE EL
         * 07/12/2026 - el razonamiento entero esta arriba, en el bloque
         * de SQL_SUELO_REF_MAG. Aqui solo las cuatro cuentas.
         * ==============================================================
         */
        nivel = s_squelch_level_db;
        {
            /*
             * 1. ¿ESTE BLOQUE ES RUIDO? La razon de los dos momentos:
             * pi/4 = 0,785 para Rayleigh -el canal vacio- y 1,0 para una
             * portadora, sea cual sea el nivel de las dos. La guarda del
             * cero no es teorica: con el convertidor en silencio de
             * verdad -cable fuera, o el arranque antes de la primera
             * captura- los dos momentos son cero, y una division por cero
             * aqui dejaria el suelo en NaN para siempre.
             */
            float media_m2 = s_sq_sum_m2 / (float)SDR_RX_BLOCK_SAMPLES;
            float forma = (media_m2 > 0.0f)
                          ? ((media * media) / media_m2) : 1.0f;

            s_sql_forma = SQL_FORMA_ALFA * s_sql_forma
                          + (1.0f - SQL_FORMA_ALFA) * forma;

            /*
             * 2. Y SI LO ES, EL SUELO APRENDE. Baja deprisa y sube
             * despacio; fuera de la ventana no se mueve ni un poco, que
             * es lo que hace que un repetidor abierto todo el rato no se
             * lo lleve consigo.
             */
            if (s_sql_forma > SQL_FORMA_MIN && s_sql_forma < SQL_FORMA_MAX) {
                float paso = (media < s_sql_suelo) ? SQL_SUELO_BAJA
                                                   : SQL_SUELO_SUBE;
                s_sql_suelo += paso * (media - s_sql_suelo);
            }

            /*
             * 3. LA CORRECCION. Solo si el suelo esta POR DEBAJO de la
             * referencia: por encima no hay nada que compensar y no se
             * paga ni un logaritmo, que es la garantia (1) -en onda corta
             * y en 2 metros esto es codigo muerto-.
             *
             * El tope de la garantia (2) se resta aqui, en dB, y no se
             * mete en la ganancia: la ganancia ya esta repartida y lo que
             * hace falta es correr el resultado, no volver a dividir. Y
             * el recorte final a cero es la promesa de que esto solo
             * puede ABRIR antes, nunca callar algo que hoy suena.
             */
            if (s_sql_suelo > 0.0f && s_sql_suelo < SQL_SUELO_REF_MAG) {
                float g = SQL_SUELO_REF_MAG / s_sql_suelo;
                float corr = 20.0f * log10f((media * g) + 1.0f) - mag_db;
                float exceso = s_sql_ref_db
                               - (s_squelch_threshold_db - SQL_SUELO_MARGEN_DB);

                if (exceso > 0.0f) { corr -= exceso; }
                if (corr > 0.0f)   { nivel += corr; }
            }
        }

        /* Schmitt-trigger hysteresis: different trip points for
         * opening vs closing so a signal sitting right at the
         * threshold doesn't chatter block-to-block. */
        /* Y lo que se compara es `nivel`, que es el nivel de siempre MAS la
         * correccion del suelo -cero en onda corta y en 2 metros, ver
         * arriba-. s_squelch_level_db se queda SIN TOCAR a proposito: es lo
         * que lee demod_am_get_squelch_level_db(), y de ahi come el barrido
         * de memorias, que ya trae su propio suelo por memoria y se
         * descuadraria si le corrigieran la lectura dos veces. Ver
         * scan_lee() y mem_hay_senal() en main.c. */
        if (s_squelch_open) {
            if (nivel < s_squelch_threshold_db - half_hyst) {
                s_squelch_open = 0U;
            }
        } else {
            if (nivel > s_squelch_threshold_db + half_hyst) {
                s_squelch_open = 1U;
            }
        }

        if (!s_squelch_open) {
            /* Muted: silence this block's audio before it reaches the
             * DC blocker/audio LPF/AGC below - cheaper and simpler
             * than threading a mute flag through every downstream
             * stage, and those stages handle a silent block
             * gracefully already (the AGC peak just decays toward
             * AGC_PEAK_MIN, same as any quiet signal). */
            for (n = 0; n < SDR_RX_BLOCK_SAMPLES; n++) {
                s_env[n] = 0.0f;
            }
        }
    }

    {
        uint32_t cyc_now = DWT->CYCCNT;
        /* nr_ssb_cycles subtracted out - see this function's top
         * comment on it, and the 2d. NR block above - otherwise SSB's
         * NR cost would silently hide inside "extract" instead of
         * showing up in its own "nr" bucket the way AM's does. */
        s_last_cycles_extract = resta0(cyc_now - cyc_start,
                                       s_last_cycles_frontend + nr_ssb_cycles);
    }

    /* 2. DC blocker (removes the carrier level in AM; a harmless
     * small-DC-bias cleanup in SSB, which has no carrier). Scalar -
     * cheap, stateful single-pole HPF, not worth a CMSIS block call. */
    for (n = 0; n < SDR_RX_BLOCK_SAMPLES; n++) {
        float y = s_env[n] - dcb_x1 + s_dcb_r * dcb_y1;
        dcb_x1 = s_env[n];
        dcb_y1 = y;
        s_env[n] = y;
    }

    /* 3. Audio LPF, 4th-order Butterworth via CMSIS-DSP (in-place,
     * same reasoning as the channel filter above). WFM no longer
     * reaches this function at all as of 05/08/2026 (see
     * demod_wfm_process_raw()) - the old "if WFM {...} else {...}"
     * split here collapsed to just this AM/SSB/NFM path.
     *
     * ESTE COMENTARIO DESCRIBIA UN REPARTO QUE YA NO EXISTE - corregido
     * el 24/10/2026, en la revision a fondo pedida por el usuario.
     *
     * Decia que NFM pasaba por s_alpf_inst y que AM/USB/LSB elegian entre
     * tres cascadas sueltas segun el ancho. Eso dejo de ser verdad cuando el
     * ancho de audio paso al filtro de DOS CORTES -alto y bajo- de
     * audiofil.c: desde entonces aqui corre `s_fil_inst[s_fil_act]` para
     * todos los modos, o el de CW cuando la telegrafia esta puesta, y las
     * cuatro cascadas viejas se quedaron declaradas y INICIALIZADAS pero sin
     * que nadie las usara.
     *
     * Se han quitado. Lo que vale hoy es: en CW manda el filtro de CW y los
     * dos cortes no pintan nada; en lo demas, el filtro de dos cortes de la
     * familia que suena. El ancho de NFM lo sigue poniendo su filtro de
     * canal aguas arriba, que es lo que el parrafo viejo defendia y sigue
     * siendo cierto. */
    {
        if (cw_get_mode()) {
            /* En CW manda el filtro de CW y los dos cortes no pintan
             * nada: pedir 4 kHz de audio en telegrafia no es una
             * preferencia, es no tener filtro. Ver
             * demod_am_set_cw_filter_hz(). */
            /* cw_get_mode() y no cw_get_enabled(): esto es EL SONIDO, y el
             * paso banda estrecho es justo lo que se pide tambien en la
             * posicion sin decodificador. */
            /* El indice se lee UNA vez, igual que el del filtro de dos
             * cortes de abajo - revision a fondo del 08/10/2026, ver el
             * comentario de s_alpf_cw_coeffs. */
            uint8_t jc = s_alpf_cw_act;
            arm_biquad_cascade_df1_f32(&s_alpf_cw_inst[jc], s_env, s_env,
                                       SDR_RX_BLOCK_SAMPLES);
        } else {
            /*
             * El filtro de dos cortes de la familia que suena. El indice
             * se lee UNA vez aqui y no dentro del bucle: si cambiara a
             * mitad de bloque, la mitad del bloque iria por una cascada y
             * la otra mitad por otra. Ver el comentario de s_fil_coef.
             */
            uint8_t j = s_fil_act;
            arm_biquad_cascade_df1_f32(&s_fil_inst[j], s_env, s_env,
                                       SDR_RX_BLOCK_SAMPLES);
        }
    }

    {
        uint32_t cyc_now = DWT->CYCCNT;
        /*
         * nr_ssb_cycles TAMBIEN se resta aqui - 02/10/2026, y faltaba
         * desde el 04/08, que es cuando el NR de banda lateral se metio
         * dentro del paso 2d.
         *
         * Ese 99 es el tope de la celda, o sea un numero disparado. Y la
         * cuenta de por que es corta: "extract" ya lleva restado el NR
         * -justo arriba, para que el NR salga en su propio cajon y no
         * escondido ahi dentro-, asi que al calcular "audio" restandole
         * "extract" se le devuelve el NR SIN QUERER. El audio salia
         * inflado en lo que cuesta el NR, y el AGC, que se calcula por
         * diferencia al final, salia rebajado en lo mismo. Como el AGC
         * cuesta menos que el NR, la resta se iba por debajo de cero, y en
         * un unsigned eso son cuatro mil millones de ciclos: el 99 % de la
         * celda.
         *
         * Llevaba mintiendo desde agosto. No se habia visto porque el
         * desglose solo salia por el puerto serie -apagado en la
         * compilacion de verdad- y a la pantalla solo llegaba el cajon del
         * NR, que si estaba bien medido. Sacar los otros cuatro a la
         * pantalla lo destapo en la PRIMERA lectura.
         *
         * Con esto, las cinco etapas vuelven a sumar el total de la fila
         * de arriba, y esa suma es la comprobacion: si algun dia no suman,
         * es que una de estas restas ha vuelto a descuadrarse.
         */
        s_last_cycles_audio = resta0(cyc_now - cyc_start, s_last_cycles_frontend
                                     + s_last_cycles_extract + nr_ssb_cycles);
    }

    /* 3b. NR (Spectral Subtraction), AM ONLY here - USB/LSB already got
     * theirs done back in step 2d, inline on the already-12kHz
     * s_ssb_dec, specifically to AVOID this decimate/interpolate pair
     * (see step 2d's comment for why - the project owner hit the
     * controller's cycle limit in SSB+NR before this split existed).
     * AM has no equivalent already-decimated buffer (its envelope only
     * ever exists at the full s_env[]), so it still needs its own
     * dedicated decimate-down/NR/interpolate-back-up here. Gated the
     * same way as before: only while the bottom bar's NR button has
     * actually turned it on (nr_ss_get_enabled() - a genuine on/off
     * switch, independent of the strength value - see
     * nr_ss_set_enabled()'s comment in nr_ss.h). Placed AFTER the
     * audio LPF (so NR works on already band-limited, DC-free audio,
     * not raw envelope content) and BEFORE the AGC (so the NR strength
     * control's fixed threshold sees a consistent, un-normalized
     * signal level rather than chasing the AGC's own gain changes -
     * the operator tunes the NR strength by ear anyway, the same way
     * they'd tune an RF gain or squelch control, so this ordering
     * isn't load-bearing the way it would be for an automatic/
     * adaptive threshold). */
    /*
     * Y EL NOTCH AUTOMATICO TAMBIEN PASA POR AQUI - revision a fondo del
     * 08/10/2026.
     *
     * anotch.h dice, desde que se escribio: "En AM, SAM y banda lateral;
     * en FM no". Y hasta hoy el unico anotch_process() que habia en este
     * fichero estaba dentro de la rama de banda lateral (paso 2d), que es
     * la unica que llega hasta alli: AM, SAM y NFM salen por su propio
     * camino mucho antes. O sea que en AM y en SAM el notch NO SE APLICABA
     * NUNCA, y el mando de la pantalla no esta limitado por modo: el usuario
     * lo mueve estando en AM, la etiqueta cambia de NOTCH a la
     * fuerza elegida, y el heterodino sigue sonando igual. Un mando que
     * cambia de etiqueta y no cambia el audio es peor que no tenerlo.
     *
     * Se engancha AQUI, en el diezmado/interpolado que ya tenia montado la
     * reduccion de ruido de AM, y no en otro sitio, por tres razones: es
     * la misma tasa de 12 kHz a la que el notch esta medido (ver anotch.h
     * y sim/anotchtest.c), es DESPUES de la reduccion de ruido igual que
     * en banda lateral -al notch le estorba el ruido, a la reduccion no le
     * estorba una portadora-, y no cuesta un segundo par de filtros.
     *
     * Lo que cambia en la condicion de entrada es que este bloque ya no se
     * monta solo cuando esta encendida la reduccion de ruido: tambien
     * cuando lo que esta encendido es el notch, y tambien en SAM, que
     * hasta ahora no entraba aqui en absoluto. Lo que NO cambia es quien
     * hace que: la reduccion de ruido sigue siendo solo de AM -en SAM no
     * estaba y no se le añade-, y en NFM no entra ninguno de los dos,
     * porque alli un tono fijo es parte de lo que se escucha.
     *
     * Apagado no cuesta ni un ciclo: con los dos apagados no se entra, y
     * anotch_process() con el notch apagado se va sin tocar el audio.
     */
    /*
     * ==================================================================
     * Y LA REDUCCION DE RUIDO TAMBIEN EN SAM - 11/10/2026
     * ==================================================================
     *
     * Era cierto, y ademas era peor que "no funciona": el boton de Ruido
     * NO esta limitado por modo. En SAM se podia encender, se quedaba
     * encendido, ponia "activo" en la barra de abajo... y aqui dentro no
     * entraba. Un control que dice una cosa y hace otra.
     *
     * El parrafo de arriba decia "la reduccion de ruido sigue siendo solo
     * de AM -en SAM no estaba y no se le añade-". Eso era una decision de
     * ALCANCE del dia que se metio el notch -no cambiar nada mas que lo
     * que se venia a cambiar- y no un motivo tecnico: lo que sale de SAM
     * por s_env es audio demodulado igual que la envolvente de AM, a la
     * misma tasa y por el mismo sitio. El diezmado y el interpolado ya se
     * montaban en SAM para el notch, asi que esto no añade ni un filtro.
     *
     * En NFM sigue sin entrar ninguno de los dos, y eso si es tecnico:
     * alli un tono fijo es parte de lo que se escucha.
     */
    {
    const uint8_t am_o_sam = (uint8_t)((s_mode == (uint8_t)DEMOD_MODE_AM)
                                    || (s_mode == (uint8_t)DEMOD_MODE_SAM));
    if (am_o_sam && (nr_ss_get_enabled() || anotch_activo())) {
        arm_fir_decimate_f32(&s_nr_decim_inst, s_env, s_nr_buf, SDR_RX_BLOCK_SAMPLES);
        if (nr_ss_get_enabled()) {
            nr_ss_process_chunks(s_nr_buf, s_dec_block_samples);
        }
        if (notch_permitido()) {
            anotch_process(s_nr_buf, s_dec_block_samples);
        }
        arm_fir_interpolate_f32(&s_nr_interp_inst, s_nr_buf, s_env, s_dec_block_samples);

        {
            uint32_t cyc_now = DWT->CYCCNT;
            s_last_cycles_nr = cyc_now - cyc_start - s_last_cycles_frontend
                                - s_last_cycles_extract - s_last_cycles_audio;
        }
    } else {
        /* nr_ssb_cycles carries USB/LSB's already-measured step-2d
         * cost here (0 for every other case: AM con el NR apagado, WFM,
         * NFM) - see this function's top comment on that variable. */
        s_last_cycles_nr = nr_ssb_cycles;
    }
    }

    /*
     * ==================================================================
     * EL NIVEL CON EL QUE EL BARRIDO DECIDE, Y SE MIDE AQUI.
     * 26/10/2026, segunda colocacion: ver demod_am_get_nivel_db().
     * ==================================================================
     *
     * El sitio se eligio por las mismas dos razones que ya valian para el
     * analizador de audio que se alimentaba aqui hasta el 02/11/2026, y
     * que aqui pesan todavia mas:
     *
     *   - DESPUES DEL FILTRO, o sea en el ancho que de verdad se escucha.
     *     El primer intento lo medía sobre la I/Q del canal, antes de la
     *     extraccion, y en banda lateral eso es un techo mucho mas ancho
     *     que la banda de audio: metia dentro de la cuenta kilohercios de
     *     ruido que no se oyen. Una voz que sobresale veinte decibelios en
     *     2,4 kHz sobresale la mitad medida en veinte kilohercios, y la
     *     mitad no llegaba al margen. Por eso el barrido pasaba de largo
     *     por una memoria en la que se estaba hablando.
     *
     *   - ANTES DEL AGC. Con el AGC en medio, el nivel que se leeria seria
     *     el que el control automatico ha decidido dejar, no el que hay:
     *     mediria su propio AGC, que es justo lo que aplana la diferencia
     *     entre una emisora y el ruido.
     *
     * Cuesta una multiplicacion y una suma por muestra sobre un bloque
     * que ya esta en cache porque el filtro acaba de recorrerlo. Aun asi
     * SOLO SE HACE MIENTRAS EL BARRIDO ANDA: ver s_nivel_on, y el porque,
     * que lo encontro el usuario con una señal de STANAG puesta.
     */
    if (s_nivel_on) {
        float sq2 = 0.0f;

        for (n = 0; n < SDR_RX_BLOCK_SAMPLES; n++) { sq2 += s_env[n] * s_env[n]; }
        /* Suavizado por el mismo motivo que el del silenciador: sin el,
         * una lectura suelta salta varios decibelios de bloque a bloque y
         * el "sobresale diez" se cumpliria por casualidad. El +1 evita el
         * log de cero cuando de verdad no entra nada. */
        s_nivel_db = NIVEL_ALPHA * s_nivel_db
                     + (1.0f - NIVEL_ALPHA)
                       * 10.0f * log10f((sq2 / (float)SDR_RX_BLOCK_SAMPLES) + 1.0f);
    }

    /* 4. AGC (instant attack, slow release) + 5. clamp/duplicate to
     * L/R int16. Scalar - a branchy control loop, not a filter.
     * MANUAL profile bypasses the peak-tracking entirely (fixed unity
     * gain) - see agc_profile_t's MANUAL note in demod_am.h. Branching
     * on s_agc_profile ONCE outside the loop (not per-sample) keeps
     * both paths as cheap as they were before profiles existed. */
    /*
     * LA DIVISION DEL AGC, UNA VEZ POR ATAQUE Y NO POR MUESTRA.
     * 05/10/2026, y el lazo se mudo a agc.c el 09/10/2026.
     *
     * El razonamiento entero -por que el inverso se arrastra multiplicando
     * y por que se resincroniza con una division de verdad en cada
     * bloque- esta en agc.h, junto al codigo que lo hace. Aqui estaba
     * COPIADO del de FM ancha, y esa es justo la averia que se arreglo al
     * mudarlo: la optimizacion se aplico a esta copia y no a la otra, y
     * nada en el arbol miraba las dos.
     *
     * De paso se fue la ultima division por muestra que quedaba viva: la
     * del caso SIN señal, cuando el pico cae por debajo de su suelo. Ver
     * inv_min en agc.c.
     */
    if (s_agc_profile == AGC_PROFILE_MANUAL) {
        agc_manual(s_env, s_audio_out, SDR_RX_BLOCK_SAMPLES, DEMOD_AM_GAIN);
        /* peak/s_agc_peak deliberately NOT updated here - so the
         * S-meter (demod_am_get_signal_peak()) and the automatic
         * profiles both pick up cleanly wherever they left off if you
         * switch back to SLW/MED/FST later, rather than resuming from
         * a stale or zeroed peak. */
    } else {
        s_agc_peak = agc_bloque(s_env, s_audio_out, SDR_RX_BLOCK_SAMPLES,
                                peak, s_agc_release, AGC_PEAK_MIN,
                                DEMOD_AM_GAIN);
    }

    s_dcb_x1 = dcb_x1;
    s_dcb_y1 = dcb_y1;

    if (do_log) {
        int16_t mn = s_audio_out[0], mx = s_audio_out[0];
        for (n = 1; n < SDR_RX_BLOCK_SAMPLES; n++) {
            if (s_audio_out[2U * n] < mn) { mn = s_audio_out[2U * n]; }
            if (s_audio_out[2U * n] > mx) { mx = s_audio_out[2U * n]; }
        }
        debug_print_dec("demod_am: s_agc_peak going out", (uint32_t)s_agc_peak);
        debug_print_dec_signed_local("demod_am: [3] final int16 output min", (int32_t)mn);
        debug_print_dec_signed_local("demod_am: [3] final int16 output max", (int32_t)mx);
    }

    if (muted) {
        /* Silence the OUTPUT only - everything above (DC blocker,
         * audio LPF, AGC, NR) already ran normally on the real data
         * and updated its state accordingly - see AM_SETTLE_MUTE_BLOCKS'
         * comment for why that's the whole point. The diagnostic
         * block just above already captured the real (pre-mute)
         * output values, so the log still shows what the AGC actually
         * computed even while this zeroes out what's actually heard. */
        for (n = 0; n < SDR_RX_BLOCK_SAMPLES; n++) {
            s_audio_out[2U * n]      = 0;
            s_audio_out[2U * n + 1U] = 0;
        }
    }

    /* Y el pitido de los avisos, LO ULTIMO: tapa el audio en vez de
     * mezclarse con el. Ver bip.h. Apagado no cuesta nada. */
    bip_mete(s_audio_out, (uint32_t)SDR_RX_BLOCK_SAMPLES, demod_am_active_fs_hz());

    /*
     * Y EL CAMINO DE VUELTA, 96 -> 192 kHz, LO ULTIMO DE TODO.
     *
     * Va detras del pitido a proposito: el pitido se genera en el mundo
     * de 96 kHz, como todo lo demas, y sube con el audio. Generarlo
     * despues obligaria a bip.c a saber dos tasas.
     *
     * Y por que hace falta: el convertidor de entrada y el de salida
     * comparten reloj, asi que a 192 kHz de entrada el DAC pide 512
     * tramas por bloque. Ver semibanda_interpola().
     */
    {
        /*
         * Y CUANTAS TRAMAS SON LO DICE EL I2S, NO LA BANDERA - 12/11/2026.
         *
         * Aqui se preguntaba por s_rf_doble, que es la copia que este
         * fichero guarda de los 192 kHz. El I2S tiene la suya, puesta por
         * gd32_i2s_stream_arm() en el arranque de la tasa. Dos copias de
         * la misma verdad, deducidas por caminos distintos: mientras
         * cuadren no pasa nada, y el dia que no cuadren
         * gd32_i2s_stream_write_half() no copia lo que le traen.
         *
         * Y no es hipotetico: ese emparejamiento ya se rompio dos veces
         * -lo cuenta la cabecera de aquella funcion en gd32_i2s.h- y el
         * sintoma es de los malos, porque quien llama desde FM ancha
         * entrega su numero SIN preguntar por esta bandera. O sea que un
         * descuadre calla AM, banda lateral y FM estrecha y deja FM ancha
         * sonando, aguanta el cambio de modo, y no se va hasta que
         * apagas la radio.
         *
         * Preguntandoselo al I2S no hay dos copias que puedan discrepar.
         * Y ademas sale MAS correcto, no solo mas seguro: el audio de
         * aqui son siempre SDR_RX_BLOCK_SAMPLES muestras, y que haya que
         * subirlas a medio banda o no depende de la tasa del CONVERTIDOR
         * -que comparte reloj con la entrada-, que es exactamente lo que
         * este numero dice. Ver semibanda_interpola().
         */
        uint32_t tramas = gd32_i2s_frames_per_half();

        if (tramas == (uint32_t)SDR_RX_BLOCK_SAMPLES_WFM) {
            semibanda_interpola(s_audio_out, (uint32_t)SDR_RX_BLOCK_SAMPLES);
        } else {
            tramas = (uint32_t)SDR_RX_BLOCK_SAMPLES;
        }
        gd32_i2s_stream_write_half(s_audio_out, tramas);
    }

    s_last_cycles = DWT->CYCCNT - cyc_start;
    s_last_cycles_agc_out = resta0(s_last_cycles,
                                   s_last_cycles_frontend + s_last_cycles_extract
                                   + s_last_cycles_audio + s_last_cycles_nr);
}
