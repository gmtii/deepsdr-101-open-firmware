#include "rf_lpf.h"
#include "gd32f4xx.h"
#include "debug_uart.h"

#define LPF_PORT GPIOA
#define LPF_PA1  GPIO_PIN_1
#define LPF_PA2  GPIO_PIN_2
#define LPF_PA5  GPIO_PIN_5
#define LPF_ALL  (LPF_PA1 | LPF_PA2 | LPF_PA5)

/* One filter range: upper frequency bound (inclusive) and the level
 * for each control line. */
typedef struct {
    uint32_t max_hz;    /* hasta donde ELIGE este filtro */
    uint32_t corte_hz;  /* y hasta donde DEJA PASAR, que no es lo mismo */
    uint8_t  pa1;
    uint8_t  pa2;
    uint8_t  pa5;
} lpf_range_t;

/*
 * LOS TOPES, Y POR QUE ACABAN EN 999.999 - aclarado el 24/10/2026.
 *
 * La cabecera documenta los tramos como 0-36 / 37-60 / 61-120 / 121-180
 * MHz, y los topes de aqui son 36.999.999 / 60.999.999 / 120.999.999. O sea
 * que 36,0-37,0 usa el filtro "hasta 36", 60,0-61,0 el de "hasta 60" y
 * 120,0-121,0 el de "hasta 120": tres franjas de 1 MHz en las que el filtro
 * trabaja por encima de su numero.
 *
 * ES A PROPOSITO -la alternativa es un hueco de 1 MHz sin filtro asignado,
 * que seria peor- pero el codigo y la cabecera no decian lo mismo y eso es
 * lo que se arregla: queda escrito aqui, que es donde se mira.
 */
static const lpf_range_t ranges[4] = {
    {  36999999UL,  36000000UL, 0U, 1U, 0U },  /* 1:   0 -  36,999 -> 010 */
    {  60999999UL,  60000000UL, 1U, 1U, 0U },  /* 2:      -  60,999 -> 110 */
    { 120999999UL, 120000000UL, 0U, 0U, 0U },  /* 3:      - 120,999 -> 000 */
    { 180000000UL, 180000000UL, 1U, 0U, 0U },  /* 4:      - 180     -> 100 */
};

static uint8_t s_current = 0U; /* 0 = not yet applied, else 1..4 */

/*
 * EL RANGO A LA FUERZA - 06/12/2026. Ver SET_X_LPF_RANGO en settings.h.
 * 0 = automatico, que es lo de siempre; 1..4 = ese y solo ese.
 */
static uint8_t s_rango_fijo;

/*
 * LA ZONA DE ARRIBA, DONDE EL NUMERO QUE LLEGA AQUI NO ES LA SEÑAL QUE SE
 * ESCUCHA - 06/12/2026. Ver "RECIBIR *POR* EL ARMONICO" en armonico.h.
 *
 * LO QUE PASABA. A rf_lpf_select() se le pasa SIEMPRE la frecuencia del
 * OSCILADOR. Por debajo de 180 MHz eso no es un problema, porque el
 * oscilador y lo que se recibe se diferencian en un cuarto de la tasa de
 * muestreo -24 kHz- y los tramos de la tabla miden megahercios. Por encima
 * se recibe por el TERCER ARMONICO, o sea que el oscilador esta en UN
 * TERCIO de lo que suena, y entonces la tabla elige el filtro de una banda
 * que no tiene nada que ver con la que estas oyendo: con el dial en 439 el
 * oscilador esta en 146 y sale el rango 4, y con el dial entre 180 y 363 el
 * oscilador cae entre 60 y 121 y sale el rango 3, que es un paso-bajo de
 * 120 MHz delante de una señal de 300. Eso ya no es un filtro de entrada:
 * es un tapon.
 *
 * POR QUE ES UN INTERRUPTOR Y NO OTRO ARGUMENTO. Porque el numero que
 * habria que pasar no existe donde se llama: las dos llamadas de ms5351.c
 * salen de DENTRO del driver del sintetizador, que conoce el oscilador y
 * nada mas, y desde el oscilador solo no se puede saber si 146 MHz son 146
 * MHz o son 439 - son exactamente el mismo oscilador. Quien lo sabe es
 * quien mueve el dial. Asi que lo que viaja hasta aqui es ese dato, "la
 * sintonia esta arriba", y no una frecuencia reconstruida que habria que
 * mantener igual en tres sitios distintos; esa es justo la forma de fallo
 * que el resto del proyecto evita escribiendo la cuenta una sola vez.
 *
 * Y ESTE MODULO SIGUE SIN SABER DE ARMONICOS, que es lo que se queria. Lo
 * que sabe es que hay una zona donde el numero que recibe no sirve para
 * elegir, y que ahi se pone el rango MAS ABIERTO que existe: el 4, el
 * paso-bajo de 180 MHz. No es que deje pasar los 439 -de las cuatro
 * posiciones es solo la que menos los corta-, pero es lo mejor que hay
 * mientras no se mida otra cosa.
 */
static uint8_t s_zona_arm;

/* Lo ultimo que se eligio, para poder rehacer la eleccion cuando lo que
 * cambia no es la frecuencia sino la zona. */
static uint32_t s_ultima_hz;
static uint32_t s_edges = RF_LPF_DEFAULT;
uint32_t rf_lpf_config(void) { return s_edges; }
uint8_t rf_lpf_active(void) { return s_current; }
__attribute__((optimize("Oz")))
void rf_lpf_config_set(uint32_t value)
{
    uint8_t a = RF_LPF_EDGE(value, 0), b = RF_LPF_EDGE(value, 1);
    uint8_t c = RF_LPF_EDGE(value, 2);
    if (!a || a >= b || b >= c || c > 180U || value >> 24 || value == s_edges) { return; }
    s_edges = value;
    if (s_current) { (void)rf_lpf_select(s_ultima_hz); }
}
__attribute__((optimize("Oz")))
void rf_lpf_edit(uint8_t index, int32_t mhz)
{
    if (index >= 3U) { return; }
    int32_t lo = index ? RF_LPF_EDGE(s_edges, index - 1U) + 1 : 1;
    int32_t hi = index == 2U ? 180 : RF_LPF_EDGE(s_edges, index + 1U) - 1;
    if (mhz < lo) { mhz = lo; }
    if (mhz > hi) { mhz = hi; }
    uint32_t shift = 8U * index;
    rf_lpf_config_set((s_edges & ~(255UL << shift)) | ((uint32_t)mhz << shift));
}

uint32_t rf_lpf_tope_hz(void)
{
    /*
     * EL CORTE DEL FILTRO, NO EL BORDE DEL TRAMO - 26/10/2026, revision a
     * fondo de espejos y armonicos.
     *
     * Devolvia max_hz, que son los 36.999.999 del tramo de SELECCION. Pero
     * el comentario de aqui arriba explica que ese ultimo megahercio es a
     * proposito y que ahi "el filtro trabaja por encima de su numero": el
     * filtro corta en 36, no en 36,999.
     *
     * Quien llama a esto -arm_busca(), para no nombrar bandas que el
     * filtro ya rechaza- se creia que entraba un megahercio mas de lo que
     * entra, y habria nombrado como sospechoso un armonico entre 36 y 37
     * MHz estando cortado. Hoy no es alcanzable porque no hay ninguna
     * banda en la tabla entre 29,7 y 50 MHz, asi que esto no cambia ni una
     * fila; se arregla para que no sea una trampa el dia que se añada una.
     */
    /*
     * Y ARRIBA, CERO, QUE AQUI QUIERE DECIR "NO SE SABE" - 06/12/2026.
     *
     * En la zona del armonico esta puesto el rango 4 y su corte son 180
     * MHz, pero ese numero ahi miente por los dos lados. Por abajo, porque
     * con el dial en 439 lo que se escucha ESTA por encima de 180 y entra
     * de verdad -se recibe una baliza por el tercer armonico-, luego el
     * banco deja pasar bastante mas de lo que su tramo dice. Y por arriba,
     * porque lo que las cuatro posiciones hacen de 180 para arriba no lo
     * documenta nadie: por eso existe rf_lpf_rango_fija(), para medirlo.
     *
     * Quien lee esto -arm_busca()- lo usa para TACHAR armonicos que el
     * filtro no dejaria llegar al mezclador. Con 180 ahi arriba los
     * tacharia todos, incluido el tercero, que es precisamente el que se
     * esta usando para oir: el avisador contestaria "ninguno" en la unica
     * zona donde la radio funciona por un armonico. Cero es el valor que
     * armonico.h ya documenta como "sin filtro", no tacha ninguno, y es
     * ademas la verdad: ahi arriba este modulo no tiene un techo que
     * ofrecer.
     */
    if (s_zona_arm) { return 0UL; }
    if (s_current == 0U || s_current > 4U) { return 0UL; }
    return ranges[s_current - 1U].corte_hz;
}

/*
 * PA5 FORZADA - 06/12/2026. Ver SET_X_LPF_PA5 en settings.h para el
 * porque. Con esto a 0 -lo de siempre- manda la tabla, que pone PA5 a
 * cero en las cuatro posiciones.
 */
static uint8_t s_pa5_fuerza;

static void apply(uint8_t idx)
{
    const lpf_range_t *r = &ranges[idx];

    gpio_bit_write(LPF_PORT, LPF_PA1, r->pa1 ? SET : RESET);
    gpio_bit_write(LPF_PORT, LPF_PA2, r->pa2 ? SET : RESET);
    gpio_bit_write(LPF_PORT, LPF_PA5, (r->pa5 || s_pa5_fuerza) ? SET : RESET);
}

void rf_lpf_pa5_fuerza(uint8_t on)
{
    uint8_t nuevo = on ? 1U : 0U;

    if (nuevo == s_pa5_fuerza) { return; }
    s_pa5_fuerza = nuevo;
    /*
     * Y SE APLICA YA, sin esperar a la proxima sintonia. Un interruptor
     * que solo surte efecto cuando mueves el dial es un interruptor que
     * se mide mal: pones, miras el medidor, no cambia nada, y apuntas que
     * no hace nada.
     *
     * s_current es 1..4 y apply() quiere 0..3.
     */
    if (s_current >= 1U && s_current <= 4U) { apply((uint8_t)(s_current - 1U)); }
}

uint8_t rf_lpf_pa5(void) { return s_pa5_fuerza; }

void rf_lpf_rango_fija(uint8_t r)
{
    if (r > 4U) { r = 0U; }
    if (r == s_rango_fijo) { return; }
    s_rango_fijo = r;
    /* Se aplica YA, por lo mismo que PA5: un mando que solo surte efecto
     * cuando mueves el dial se mide mal. Con 0 vuelve el automatico, y la
     * proxima sintonia pone el que toque; para que se note en el acto se
     * fuerza aqui el que corresponda al oscilador de ahora, que es lo que
     * rf_lpf_select() haria. */
    if (r >= 1U) {
        apply((uint8_t)(r - 1U));
        s_current = r;
    } else {
        (void)rf_lpf_select(s_ultima_hz);
    }
}

uint8_t rf_lpf_rango(void) { return s_rango_fijo; }

void rf_lpf_zona_arm(uint8_t on)
{
    uint8_t nuevo = on ? 1U : 0U;

    if (nuevo == s_zona_arm) { return; }
    s_zona_arm = nuevo;
    /*
     * Y SE REHACE LA ELECCION YA, con el ultimo numero que se vio aqui.
     *
     * Hoy cruzar los 180 MHz cambia siempre el oscilador -arriba se divide
     * por tres-, asi que la sintonia que viene detras volveria a pasar por
     * rf_lpf_select() de todas formas y esto seria de adorno. Pero eso es
     * una propiedad de como esta escrito el camino de sintonia, que
     * reprograma SOLO si el oscilador cambia, y no de este modulo: colgar
     * el filtro de ella es dejar puesta la misma trampa que ya se pago una
     * vez cuando el generador del GD32 no llamaba a rf_lpf_select() y el
     * filtro se quedaba donde lo dejo la ultima sintonia de arriba.
     *
     * Es ademas lo que ya hacen los otros dos mandos de aqui, por el mismo
     * motivo escrito en los suyos.
     */
    (void)rf_lpf_select(s_ultima_hz);
}

void rf_lpf_init(void)
{
    rcu_periph_clock_enable(RCU_GPIOA);

    gpio_mode_set(LPF_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, LPF_ALL);
    gpio_output_options_set(LPF_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_2MHZ, LPF_ALL);

    /* Safe default until the first tune: lowest range. */
    apply(0U);
    s_current = 1U;

    debug_print("rf_lpf: PA1/PA2/PA5 configured, range 1 (0-36MHz) as default\n");
}

uint8_t rf_lpf_select(uint32_t freq_hz)
{
    uint8_t idx;

    /* Se apunta ANTES de las salidas de abajo: rf_lpf_zona_arm() lo
     * necesita para rehacer la eleccion aunque el rango estuviera fijado a
     * mano cuando paso la ultima sintonia. */
    s_ultima_hz = freq_hz;

    /*
     * CON EL RANGO FIJADO A MANO, NO SE ELIGE NADA. Es para medir cual de
     * las cuatro posiciones deja pasar de verdad por encima de 180 MHz,
     * que es la pregunta que la tabla de arriba no contesta: los cuatro
     * tramos estan documentados HASTA 180, y lo que hagan por encima no
     * lo sabe nadie.
     */
    if (s_rango_fijo >= 1U && s_rango_fijo <= 4U) {
        if (s_rango_fijo != s_current) {
            apply((uint8_t)(s_rango_fijo - 1U));
            s_current = s_rango_fijo;
            debug_print_dec("rf_lpf: range FORCED to", s_current);
        }
        return s_current;
    }

    /*
     * EN LA ZONA DE ARRIBA, EL MAS ABIERTO, Y SIN MIRAR LA FRECUENCIA.
     * 06/12/2026. Ver s_zona_arm para el porque entero: el numero que
     * llega aqui es el del oscilador, que ahi arriba es un tercio de lo
     * que se escucha, asi que meterlo en la tabla elige el filtro de una
     * banda que no es la que esta sonando.
     *
     * Va DESPUES del rango fijado a mano, que sigue mandando por encima de
     * todo: ese mando existe justo para medir cual de las cuatro
     * posiciones deja pasar de verdad por encima de 180 MHz, y un
     * automatismo que le pisara la eleccion dejaria la pregunta sin
     * contestar para siempre.
     */
    if (s_zona_arm) {
        idx = 3U;
    } else {
        for (idx = 0U; idx < 3U; idx++) {
            if (freq_hz < (uint32_t)RF_LPF_EDGE(s_edges, idx) * 1000000UL) {
                break;
            }
        }
        /* idx == 3 here means "above range 3", i.e. range 4 - which also
         * absorbs anything above its own 180MHz bound (clamped). */
        if (freq_hz > ranges[3].max_hz) {
            debug_print_dec("rf_lpf: above 180MHz, clamping to range 4, Hz", freq_hz);
        }
    }

    if ((uint8_t)(idx + 1U) != s_current) {
        apply(idx);
        s_current = (uint8_t)(idx + 1U);
        debug_print_dec("rf_lpf: switched to range", s_current);
    }

    return s_current;
}
