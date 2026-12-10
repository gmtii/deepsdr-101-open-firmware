#include "ft8_shared_ram.h"
#include "ft8_modo.h"
#include "idioma.h"
#include "ft8_decimator.h"
#include "ft8_waterfall_adapter.h"
#include "ft8_fft.h"
#include "ft8_decoder.h"
#include "rtc_hw.h"
#include "waterfall.h"
#include "dxcc.h"
#include <string.h>

/* El contador de milisegundos del SysTick. Se declara aqui, como hace el
 * resto del arbol, porque no tiene cabecera propia. */
extern volatile uint32_t g_msticks;

/*
 * Ver ft8_modo.h para el reparto de trabajo entre la interrupcion y el
 * bucle principal, que es lo que manda en como esta escrito esto.
 */

#define FT8_RANURA_S   15U    /* una ranura de FT8 dura 15 segundos exactos */

/*
 * LOS BLOQUES MINIMOS PARA QUE VALGA LA PENA DECODIFICAR UNA RANURA.
 *
 * Una emision de FT8 son 79 simbolos, o sea 79 bloques de los 93 que cabe
 * capturar. Por debajo de eso faltarian simbolos del MENSAJE y no solo de
 * los margenes, asi que no hay nada que intentar.
 *
 * 85 y no 79: deja seis bloques de holgura para que la emision pueda no
 * empezar pegada al borde -el DT de la gente se reparte facil un segundo-
 * y los que falten entren como borrados por el final y no por el medio.
 * Con 85 bloques se cubre una emision que arranque hasta 0,96 s tarde.
 */
#define FT8_MIN_BLOQUES  85U

static uint8_t  s_on;
static uint8_t  s_seg_ant;
static uint8_t  s_seg;
static uint8_t  s_hay_hora;

/*
 * CUADRE MANUAL DE LA RANURA - 25/09/2026.
 *
 * Las ranuras de FT8 empiezan en los segundos 0, 15, 30 y 45 de cada minuto
 * UTC, y hasta aqui la radio daba eso por supuesto: s_seg = segundo del RTC
 * modulo 15, y a correr. Eso vale si el RTC esta en hora de verdad. Si esta
 * corrido unos segundos -que es lo normal cuando se pone a mano-, la radio
 * captura a destiempo y decodifica peor o no decodifica.
 *
 * Poner el RTC entero en hora al segundo es un via crucis con un teclado. En
 * cambio, para FT8 la hora no importa: importa EL SEGUNDO DENTRO DE LA
 * RANURA. Asi que este desfase dice "cuando yo toque, eso es el cero", y con
 * un toque en el momento bueno la ranura queda cuadrada sin tocar el reloj.
 *
 * NO se borra al apagar y encender FT8: quien lo cuadro lo cuadro para esta
 * radio y este cristal, no para esta sesion de escucha.
 */
static uint8_t  s_desfase;   /* 0..FT8_RANURA_S-1, segundos enteros */
/* Ranuras decodificadas SIN llegar a los 93 bloques. Es el contador que
 * faltaba: antes esas ranuras se tiraban y no lo decia nada. */
static uint16_t s_cortas;

/*
 * Y LA PARTE DE DEBAJO DEL SEGUNDO - 25/09/2026.
 *
 * El RTC solo da segundos enteros, asi que el desfase de arriba no puede
 * afinar mas. Pero el sesgo que se veia en antena era de 0,8 s, o sea
 * justamente por debajo de lo que ese desfase sabe corregir.
 *
 * Esto es la fraccion: cuando el reloj da el borde de ranura, la captura no
 * arranca en ese instante sino s_ajuste_ms despues, contados con g_msticks.
 * Entre los dos cubren cualquier fase.
 */
static uint16_t s_ajuste_ms;      /* 0..999 */
static uint32_t s_arranca_ms;     /* cuando toca arrancar, si esta pendiente */
static uint8_t  s_pendiente;
static int16_t  s_dt_visto;       /* el ultimo DT medio, para la pantalla */
static uint8_t  s_decodificando;
static uint32_t s_ms_ini;
static uint16_t s_ms_dec;   /* lo que tardo la ultima decodificacion */
/*
 * Ranuras que se cortaron por el tope de reloj. No es lo mismo que
 * perder audio -eso es ft8_modo_perdidos()- y por eso va aparte: aqui la
 * captura esta intacta y lo que falta son los candidatos mas flojos de la
 * ranura que se corto. Ver el tope en ft8_modo_poll().
 */
static uint16_t s_cortadas;

/* En la memoria compartida desde el 10/10/2026 (1.408 bytes). Es el
 * historico que se ve en el panel y solo existe mientras FT8 esta puesto:
 * ft8_modo_start() lo borra y ft8_modo_stop() ya no lo necesita. Ver
 * ft8_shared_ram.h. */
#define s_lin (g_ft8_shared_ram.ft8.lineas)
_Static_assert(sizeof(g_ft8_shared_ram.ft8.lineas) == FT8_MODO_LINEAS * FT8_MODO_LARGO,
               "lineas[] de ft8_shared_ram.h ya no cuadra con FT8_MODO_LINEAS/LARGO");
/*
 * Y QUE LA COLA NO SEA MAS CORTA QUE LA LISTA - 29/10/2026.
 *
 * Este fichero es el unico que ve las dos cuentas, y por eso el aserto
 * vive aqui. Lo que vigila esta escrito entero en ft8_decoder.h: la cola
 * se vacia de golpe nada mas decodificar, asi que una cola mas corta que
 * la lista recorta ANTES de que el usuario pueda ver nada, y lo hace en
 * silencio. El limite tiene que ser el que se ve y se sube con el dedo.
 */
_Static_assert((int)FT8_DECODER_MSG_QUEUE_SIZE >= (int)FT8_MODO_LINEAS,
               "la cola del decodificador es mas corta que la lista: tiraria "
               "mensajes que si caben. Ver ft8_decoder.h.");
static uint32_t s_total;
/*
 * ======================================================================
 * Y LOS QUE DE VERDAD HAN ENTRADO EN LA LISTA - 29/10/2026
 * ======================================================================
 *
 * No es lo mismo que s_total, y la diferencia importa exactamente en un
 * sitio: el scroll del dedo.
 *
 * s_total lo lleva el decodificador y cuenta CADA decodificacion, incluso
 * las que se le caen de su cola cuando una ranura trae mas de las que
 * admite (ver queue_push() en ft8_decoder.c, que lo dice con todas las
 * letras). Para "cuantas llevas esta sesion" eso es lo correcto.
 *
 * Pero main.c lo usaba tambien para mover la ventana cuando el dedo la ha
 * subido: suma a `subidos` cuantos mensajes han entrado POR ARRIBA. Si se
 * le dan los que el decodificador vio en vez de los que de verdad se
 * metieron, la ventana sube de mas y lo que estabas leyendo se va hacia
 * abajo. Son dos preguntas distintas con un solo numero.
 *
 * Este cuenta inserciones, una por llamada a linea_nueva(), que es la
 * definicion exacta de "ha entrado por arriba".
 */
static uint32_t s_metidas;
static uint8_t  s_ultima;

/*
 * EL PAIS DE CADA RENGLON, APUNTADO AL METERLO - 05/12/2026.
 *
 * Para la bandera de la lista. Va en un array aparte y no dentro del
 * renglon porque el renglon es TEXTO que se pinta tal cual, y meterle un
 * byte que no se ve es como se consigue que un dia salga en pantalla.
 *
 * Son 48 bytes de SRAM y se mueven con las lineas, en el mismo bucle: si
 * se empujaran en dos sitios distintos, un dia uno de los dos se queda sin
 * tocar y la lista ensena la bandera del renglon de al lado. Eso no se ve
 * probando, porque sale una bandera creible al lado de un nombre bueno.
 *
 * No va en g_ft8_shared_ram: esa union la comparten varios modos y meter
 * ahi 48 bytes obliga a repasar todos los solapes para un dato que cabe
 * de sobra en el bss.
 */
static uint8_t s_pais[FT8_MODO_LINEAS];

/* Convertir de float a int16 de 256 en 256: la escala del audio de banda
 * lateral es la del ADC (+/-32768, ver demod_am.c), asi que es un recorte y
 * un redondeo, no una conversion de verdad. El trozo es para no pedir un
 * buffer del tamano del bloque, que no se sabe de antemano. */
#define TROZO 256U

/*
 * ¿HAY HORA? Y POR QUE ESTO ES UNA APROXIMACION, DICHO CLARO.
 *
 * FT8 necesita saber cuando empieza cada ranura de 15 s, o sea que necesita
 * los SEGUNDOS bien, con un margen de uno o dos. Y el firmware no puede
 * saber si el reloj esta bien: solo puede saber si alguien lo ha puesto.
 *
 * rtc_hw.c arranca un reloj nuevo en 2026-01-01 00:00:00 y deja una marca en
 * el dominio de respaldo, de forma que reflashear no lo pisa. Asi que "sigue
 * en el dia 1 de enero de 2026" quiere decir "nadie lo ha puesto en hora
 * nunca", y eso si se puede afirmar.
 *
 * Lo que NO se puede afirmar es que un reloj puesto este bien: si esta dos
 * segundos corrido, FT8 no decodificara y aqui pondra "escuchando" tan
 * contento. Por eso el panel ensena ademas el segundo dentro de la ranura -
 * si no cuadra con lo que dice un reloj de verdad, ahi esta el problema.
 */
/*
 * "HAY RELOJ" = ALGUIEN LO HA PUESTO, no "la fecha no es la de fabrica".
 *
 * 30/09/2026, avisado por el usuario: radio nueva, reloj puesto a mano, y FT8
 * seguia diciendo "pon el reloj en hora".
 *
 * La comprobacion de antes era esta:
 *
 *     s_hay_hora = !(t.year == 2026 && t.month == 1 && t.day == 1);
 *
 * o sea, mirar si la FECHA sigue siendo la de arranque en frio. Y el
 * teclado de la hora no toca la fecha: rtc_pon_hora() en main.c escribe
 * hora, minuto y segundo y deja el dia como estaba, con su comentario
 * explicando por que -"la fecha no la sabe nadie aqui: el teclado solo pide
 * horas y minutos"-. Las dos decisiones son razonables por separado y se
 * contradicen en el borde: pones el reloj, la fecha se queda en 2026-01-01,
 * y esto sigue creyendo que no hay hora.
 *
 * Ahora se pregunta a quien lo sabe. rtc_hw_has_ever_synced() existe desde
 * 09/2026 y responde exactamente esto: lo marca rtc_hw_set() -por donde
 * pasan TODOS los caminos que ponen el reloj: el teclado, el RDS, el DCF77-
 * y vive en un registro de respaldo que aguanta el apagado con la pila y
 * que solo se borra si se pierde la VBAT, que es justo cuando el calendario
 * deja de ser de fiar.
 *
 * El caso que se escapaba no era raro: era el de cualquier radio recien
 * salida de fabrica en la que pones la hora a mano. Nunca lo vimos porque
 * en las de aqui la fecha ya venia movida de alguna prueba anterior.
 */
static void mira_reloj(void)
{
    rtc_hw_datetime_t t;

    rtc_hw_get(&t);
    s_hay_hora = (uint8_t)(rtc_hw_has_ever_synced() ? 1U : 0U);
    s_seg = (uint8_t)(((uint16_t)t.second + FT8_RANURA_S
                       - (uint16_t)s_desfase) % FT8_RANURA_S);
}

void ft8_modo_start(float fs_hz)
{
    (void)fs_hz;   /* el decimador lleva la suya compilada: ver FT8_DECIM_INPUT_RATE_HZ */

    memset(s_lin, 0, sizeof s_lin);
    memset(s_pais, DXCC_SIN_PAIS, sizeof s_pais);
    s_total = 0UL;
    s_metidas = 0UL;
    s_ultima = 0U;
    s_decodificando = 0U;
    /* El DT que sale en la chapa, por lo mismo que la cuenta de candidatos
     * que se pone a cero al arrancar el decodificador: sin esto son los
     * milisegundos de la ultima ranura de la sesion anterior, y ese numero
     * se mira para decidir si el reloj esta torcido AHORA. */
    s_dt_visto = 0;
    s_cortas = 0U;

    /*
     * LO PRIMERO, ANTES DE ESCRIBIR UN SOLO BYTE: pedir el buffer.
     *
     * Las tres llamadas de aqui debajo ya escriben dentro de la memoria que
     * la cascada cree suya (ver la union de ft8_shared_ram.h). Marcarlo
     * despues dejaria una rendija -corta, pero real- en la que el bucle
     * principal podria colarse a pintar. Se pide antes, y asi no hay rendija
     * que razonar.
     */
    waterfall_presta(1U);
    ft8_decimator_reset_perdidos();
    ft8_waterfall_reset_desbordes();   /* el otro sumando de ft8_modo_perdidos() */
    s_cortadas = 0U;                   /* y el del tope de reloj, que es otra cosa */
    s_ms_dec = 0U;

    /*
     * LAS TABLAS DE LA FFT, LAS PRIMERAS. Viven dentro de la memoria que
     * acabamos de pedir prestada (ft8_shared_ram.h), o sea que al salir de
     * FT8 se borran y hay que rehacerlas en CADA arranque - no una vez al
     * encender la radio.
     *
     * Esta llamada faltaba en la primera version, y el resultado fue que la
     * radio se colgaba con un pitido continuo en cuanto se entraba en FT8:
     * la tabla de bits invertidos se usa como indice, sin construir contiene
     * pixeles de cascada, y leer con ese indice se sale de la SRAM.
     */
    ft8_fft_init();

    ft8_decimator_reset();
    /*
     * ARRANCA ANTES DE RESET, y el orden no es un gusto: reset() respeta el
     * desvio a proposito -lo necesita el borde de ranura- asi que llamarlo a
     * secas al entrar en el modo no limpia nada si se salio a medio
     * decodificar. Ver ft8_waterfall_arranca().
     */
    ft8_waterfall_arranca();
    ft8_waterfall_reset();
    ft8_decoder_init();
    /*
     * Y QUE EL REMUESTREADOR RESPIRE MIENTRAS SE BUSCAN CANDIDATOS.
     * 02/11/2026, noche.
     *
     * ft8_decoder_slot_empieza() es el unico trozo del camino que corre de
     * un tiron: el tope de reloj de mas abajo mira ENTRE candidatos y por
     * ahi no pasa. Medido en m4/m4_ft8.c son 308 ms de instrucciones
     * contra los 320 de colchon del remuestreador, o sea que no cabe, y
     * el audio que se pierde es el de la ranura SIGUIENTE.
     *
     * Con esto, cada cinco milisegundos aproximadamente se vacia igual que
     * en el bucle normal.
     */
    ft8_decoder_set_respira(ft8_decimator_poll);

    /*
     * Y NINGUN ARRANQUE PENDIENTE DE LA SESION ANTERIOR. 23/10/2026.
     *
     * s_pendiente sobrevivia a ft8_modo_stop(), asi que al volver a entrar
     * en FT8 la primera vuelta del bucle encontraba una cita vencida -con
     * un s_arranca_ms de hace rato- y reiniciaba la captura que esta misma
     * funcion acaba de dejar lista. Se curaba solo en el siguiente borde de
     * ranura, pero la cura no es la razon para dejarlo.
     */
    s_pendiente = 0U;

    mira_reloj();
    s_seg_ant = s_seg;
    s_on = 1U;
}

void ft8_modo_stop(void)
{
    if (!s_on) { return; }
    s_on = 0U;

    /*
     * Y la cascada, de vuelta. NO es un detalle de limpieza: FT8 y el
     * historial de la cascada son el MISMO trozo de memoria (ver la union
     * de ft8_shared_ram.h). Al salir de FT8 ahi dentro hay magnitudes, no
     * pixeles, y si no se borra lo primero que se ve al volver es la tabla
     * de FT8 interpretada como colores.
     */
    waterfall_presta(0U);   /* devuelto: a partir de aqui vuelven a ser pixeles */
    waterfall_init();       /* ...y este memset es lo que los hace pixeles */
}

/*
 * AUTOCUADRE POR EL DT MEDIO.
 *
 * El DT de UNA estacion no dice nada: cada operador tiene su reloj y el suyo
 * puede estar corrido. Lo que habla es que TODAS coincidan - quince
 * estaciones de nueve paises no se ponen de acuerdo para salir todas 0,8 s
 * tarde. Ese sesgo comun es NUESTRO.
 *
 * EL SIGNO, razonado y no probado a ver: time_offset es el bloque de NUESTRA
 * captura donde empieza la emision, asi que DT = (instante en que empezo la
 * emision) - (instante en que empezo nuestra captura). Un DT de +0,8 quiere
 * decir que empezamos 0,8 s ANTES que la emision, o sea que hay que arrancar
 * 0,8 s mas tarde: el ajuste SUMA el DT medio.
 *
 * Si estuviera al reves, se veria enseguida y sin ambiguedad: el DT se
 * doblaria en vez de irse a cero. Por eso el numero sale en la barra.
 *
 * LAS DOS CAUTELAS:
 *  - Hacen falta al menos FT8_DT_MINIMO mensajes. Con uno o dos, lo que se
 *    estaria corrigiendo es el reloj de una persona concreta.
 *  - Por debajo de FT8_DT_ZONA no se toca nada. Sin esa zona muerta, el
 *    ajuste bailaria decima arriba decima abajo en cada tanda persiguiendo
 *    el redondeo, y un reloj que no para quieto es peor que uno corrido.
 */
#define FT8_DT_MINIMO  3     /* mensajes que hacen falta para fiarse */
#define FT8_DT_ZONA  200     /* ms por debajo de los cuales no se toca */

static void cuadra_sola(void)
{
    int dt;
    int32_t total;

    if (ft8_decoder_dt_cuantos() < FT8_DT_MINIMO) { return; }

    dt = ft8_decoder_dt_medio_ms();
    s_dt_visto = (int16_t)dt;

    if (dt > -FT8_DT_ZONA && dt < FT8_DT_ZONA) { return; }

    /* Un solo numero con toda la fase, y luego se reparte en segundos y
     * milisegundos. Asi una correccion negativa que se pase por abajo da la
     * vuelta sola en vez de tener que pensarla en dos trozos. */
    total = ((int32_t)s_desfase * 1000) + (int32_t)s_ajuste_ms + (int32_t)dt;
    total %= (int32_t)(FT8_RANURA_S * 1000);
    if (total < 0) { total += (int32_t)(FT8_RANURA_S * 1000); }

    s_desfase   = (uint8_t)(total / 1000);
    s_ajuste_ms = (uint16_t)(total % 1000);
}

void ft8_modo_cuadra(void)
{
    rtc_hw_datetime_t t;

    /* El cero es AHORA. Se lee el RTC otra vez en vez de usar el s_seg que
     * dejo la ultima vuelta del bucle: entre una cosa y la otra puede haber
     * pasado una decodificacion entera, que son tres o cuatro decimas, y
     * este ajuste va justo de decimas. */
    rtc_hw_get(&t);
    s_desfase = (uint8_t)(t.second % FT8_RANURA_S);
    s_ajuste_ms = 0U;   /* a mano es "ahora", sin fracciones */
    s_pendiente = 0U;

    /* Y se empieza de cero: lo que hubiera capturado a medias pertenece a la
     * ranura vieja, que acaba de dejar de existir. */
    if (s_on) {
        ft8_decimator_reset();
        ft8_waterfall_reset();
    }
    mira_reloj();
    s_seg_ant = s_seg;
}

uint16_t ft8_modo_cortas(void)  { return s_cortas; }
uint16_t ft8_modo_ajuste_ms(void) { return s_ajuste_ms; }
uint16_t ft8_modo_ms_dec(void)   { return s_ms_dec; }
uint8_t ft8_modo_desfase(void)  { return s_desfase; }
int16_t ft8_modo_dt_ms(void)    { return s_dt_visto; }
uint8_t ft8_modo_activo(void)   { return s_on; }
uint8_t ft8_modo_hay_hora(void) { return s_hay_hora; }
uint8_t ft8_modo_segundo(void)  { return s_seg; }
float ft8_modo_ventana_hz(void)
{
    /* Los bins que salen de la FFT estan a SAMPLE_RATE/NFFT de separacion, y
     * la ventana coge NUM_BINS bins "nativos" de FT8, cada uno de
     * RAW_BIN_STEP de esos. Ver ft8_waterfall_adapter.h. */
    return ((float)FT8_ADAPTER_SAMPLE_RATE_HZ / (float)FT8_ADAPTER_NFFT)
           * (float)(FT8_ADAPTER_NUM_BINS * FT8_ADAPTER_RAW_BIN_STEP);
}

void ft8_modo_borra(void)
{
    memset(s_lin, 0, sizeof s_lin);
    memset(s_pais, DXCC_SIN_PAIS, sizeof s_pais);
    s_ultima = 0U;
    /* s_total NO se pone a cero: es el contador de la sesion, y ademas lo
     * usa main.c para saber si ha llegado algo nuevo. Ponerlo a cero aqui
     * haria que el panel creyera que lo siguiente que llegue es "menos" que
     * lo que ya vio, que es justo la trampa que ft8_poll() ya tuvo que
     * esquivar al arrancar. */
}

uint16_t ft8_modo_ms(void)        { return s_ms_dec; }
uint16_t ft8_modo_cortadas(void)  { return s_cortadas; }
uint16_t ft8_modo_perdidos(void)
{
    /* Los dos sitios por donde se puede perder audio, sumados: el
     * remuestreador si el bucle principal tarda mas de 320 ms, y el desvio
     * si la decodificacion tarda mas de lo que aguanta el desvio -hoy
     * 12 bloques, 1,92 s-. Un solo numero en pantalla
     * porque la respuesta es la misma en los dos casos: si no es cero, a la
     * captura le faltan trozos. */
    return (uint16_t)(ft8_decimator_perdidos() + ft8_waterfall_desbordes());
}

uint16_t ft8_modo_candidatos(void)
{
    int n = ft8_decoder_get_last_num_candidates();
    if (n < 0) { n = 0; }
    if (n > 65535) { n = 65535; }
    return (uint16_t)n;
}

void ft8_modo_db(int16_t *lo, int16_t *hi)
{
    float a = 0.0f, b = 0.0f;

    ft8_waterfall_get_db_range(&a, &b);
    /* Al arrancar, antes de la primera ranura, el adaptador tiene el minimo
     * en +1e9 y el maximo en -1e9 (ver ft8_waterfall_reset()). Eso pintado
     * en pantalla son dos numeros absurdos de diez cifras; aqui se convierte
     * en un cero honrado. */
    if (a > b) { a = 0.0f; b = 0.0f; }
    if (lo) { *lo = (int16_t)a; }
    if (hi) { *hi = (int16_t)b; }
}

uint32_t ft8_modo_total(void)   { return s_total; }
uint32_t ft8_modo_metidas(void) { return s_metidas; }
uint8_t  ft8_modo_ultima(void)  { return s_ultima; }

const char *ft8_modo_linea(uint8_t i)
{
    return (i < (uint8_t)FT8_MODO_LINEAS) ? s_lin[i] : "";
}

const char *ft8_modo_estado_txt(void)
{
    if (!s_on)        { return tr("apagado", "off"); }
    if (!s_hay_hora)  { return tr("sin hora", "no clock"); }
    if (s_decodificando) { return tr("decodificando", "decoding"); }
    return tr("escuchando", "listening");
}

void ft8_modo_come(const float *muestras, uint16_t n)
{
    int16_t trozo[TROZO];
    uint16_t hechas = 0U;

    if (!s_on || (muestras == 0) || (n == 0U)) { return; }

    while (hechas < n) {
        uint16_t k = (uint16_t)(n - hechas);
        uint16_t j;

        if (k > (uint16_t)TROZO) { k = (uint16_t)TROZO; }
        for (j = 0U; j < k; j++) {
            float v = muestras[hechas + j];

            if (v >  32767.0f) { v =  32767.0f; }
            if (v < -32768.0f) { v = -32768.0f; }
            trozo[j] = (int16_t)v;
        }
        ft8_decimator_feed_block(trozo, k);
        hechas = (uint16_t)(hechas + k);
    }
}

/* Cuantos milisegundos se le dejan a la decodificacion en cada vuelta del
 * bucle principal. El colchon del remuestreador son 320 ms; 8 es el 2,5%
 * de eso y menos de lo que tarda un cuadro de pantalla, asi que no se nota
 * en la interfaz. Ver el comentario largo en ft8_modo_poll(). */
#define FT8_PASO_MS 8UL

/*
 * Cuantos bloques de desvio se dejan gastar antes de cortar la
 * decodificacion por las bravas. Ver el comentario del tope en
 * ft8_modo_poll(): dos por debajo de lo que cabe, para que la vuelta en
 * la que se decide parar quepa de sobra.
 */
#define FT8_TOPE_BLOQUES  (FT8_ADAPTER_LADO_BLOQUES - 2U)

/*
 * Y EL MISMO TOPE, EN EL RELOJ - 03/11/2026.
 *
 * Lo que mide un bloque del desvio son 160 ms de audio, asi que diez
 * bloques son 1,6 s y las dos formas de decir el tope deberian dar lo
 * mismo. En la radio NO lo dieron: con el tope puesto hubo ranuras que
 * tardaron 2,4 s, o sea ochocientos milisegundos por encima de un tope
 * que mira bloques.
 *
 * NO SE SABE POR QUE el contador de bloques se queda corto ahi. Se
 * descartaron tres explicaciones mirando el codigo -que el desvio no
 * avanzara durante la busqueda (avanza: ft8_decimator_poll() llama a
 * ft8_waterfall_feed_subblock()), que el desbordamiento apagara el
 * desvio (no lo apaga) y que el contador no se reiniciara (se reinicia en
 * ft8_waterfall_cierra_ranura())- y ninguna era.
 *
 * Y NO HACE FALTA SABERLO PARA ARREGLARLO. El tope quiere decir "no
 * tardes mas de esto", y eso se mide con un reloj, no con un contador de
 * bloques que es un sustituto. Se dejan los dos, con O: el que llegue
 * primero corta. El de bloques sigue valiendo por si algun dia el desvio
 * se llena antes de tiempo; el del reloj no se puede despistar.
 *
 * Si alguien averigua por que se despistaba el de bloques, que lo
 * escriba aqui. Mientras tanto, la radio no se pasa.
 */
#define FT8_TOPE_MS       1600UL

/*
 * ======================================================================
 * AQUI VIVIA s_perdidas, Y NO PODIA CONTAR NADA - 23/10/2026
 * ======================================================================
 *
 * Era "cuantas ranuras se han perdido por estar todavia decodificando la
 * anterior", y se subia aqui:
 *
 *     if (s_decodificando && ft8_waterfall_is_full()) { s_perdidas++; }
 *
 * Esa condicion es IMPOSIBLE. s_decodificando vale 1 exactamente mientras
 * la captura esta desviada -se enciende justo detras de
 * ft8_waterfall_cierra_ranura() y se apaga justo detras de
 * ft8_waterfall_reintegra()-, y lo primero que hace is_full() es
 * devolver false si esta desviada. O sea que el contador leia cero
 * precisamente en el caso que existia para contar.
 *
 * Es la misma familia de fallo que ya cazaron el cronometro del tactil
 * ("un cronometro que se lee en un sitio distinto de donde se usa no mide
 * nada") y la bandera del subbloque: un instrumento que mide otra cosa.
 *
 * Y ADEMAS NO LO LEIA NADIE. ft8_modo_perdidas() estaba declarada,
 * definida y documentada, y no aparecia en ningun otro fichero del arbol.
 * Un numero roto que ademas no sale por pantalla no es media red: es cero
 * red y un fichero mas largo.
 *
 * NO SE SUSTITUYE POR OTRO, y eso es lo que hace que quitarlo no deje un
 * agujero: lo que de verdad hay que saber -si a la captura le faltan
 * trozos- ya lo cuentan DOS contadores que SI funcionan y que SI salen en
 * la chapa, sumados en ft8_modo_perdidos():
 *
 *   ft8_decimator_perdidos()   el bucle principal tardo mas de 320 ms
 *   ft8_waterfall_desbordes()  la decodificacion se paso del desvio
 *                              (FT8_ADAPTER_LADO_BLOQUES bloques a 160
 *                              ms: hoy 12, o sea 1,92 s)
 *
 * El segundo es exactamente el sintoma que s_perdidas perseguia, medido
 * donde pasa en vez de donde se suponia.
 */

/*
 * Mete una linea nueva arriba y empuja las demas hacia abajo.
 *
 * SON CUARENTA Y OCHO, NO DOCE - 29/10/2026. Aqui ponia "Doce lineas, asi
 * que mover el bloque entero es mas barato que llevar un indice de anillo".
 * La lista crecio a 48 y el comentario se quedo con el numero viejo, que es
 * justo la clase de podredumbre que esta semana ya ha costado dos
 * versiones. El argumento sigue valiendo, pero con la cuenta de hoy: son
 * 47 memcpy de 88 bytes por mensaje -4.136 bytes- y con la banda abierta
 * entran unos quince mensajes por ranura, o sea 62 kB cada quince
 * segundos. Son 4 kB/s de memcpy en el bucle principal: nada al lado de la
 * cascada, y a cambio el indice 0 es siempre el mas nuevo y quien pinta no
 * tiene que traducir nada.
 */

/*
 * El pais sale del PROPIO renglon, del ultimo campo, que es donde
 * ft8_decoder.c escribe el nombre. Asi no hay dos sitios que decidan de
 * quien es el mensaje: si manana cambia la regla de que indicativo manda
 * -hoy el ultimo, el que transmite-, cambia en un sitio y la bandera va
 * detras sola.
 *
 * Un renglon sin pais no tiene ultimo campo vacio sino que acaba en el
 * tabulador, y dxcc_de_nombre("") ya devuelve DXCC_SIN_PAIS.
 */
static uint8_t pais_de_linea(const char *txt)
{
    const char *ult = txt;
    const char *p;

    for (p = txt; *p != '\0'; p++) {
        if (*p == '\t') { ult = p + 1; }
    }
    return (ult == txt) ? DXCC_SIN_PAIS : dxcc_de_nombre(ult);
}

uint8_t ft8_modo_pais(uint8_t i)
{
    return (i < (uint8_t)FT8_MODO_LINEAS) ? s_pais[i] : DXCC_SIN_PAIS;
}

static void linea_nueva(const char *txt)
{
    uint8_t i;

    s_metidas++;
    for (i = (uint8_t)(FT8_MODO_LINEAS - 1U); i > 0U; i--) {
        memcpy(s_lin[i], s_lin[i - 1U], FT8_MODO_LARGO);
        s_pais[i] = s_pais[i - 1U];
    }
    (void)memset(s_lin[0], 0, FT8_MODO_LARGO);
    for (i = 0U; (i < (uint8_t)(FT8_MODO_LARGO - 1U)) && (txt[i] != '\0'); i++) {
        s_lin[0][i] = txt[i];
    }
    s_pais[0] = pais_de_linea(s_lin[0]);
}

void ft8_modo_tick(void)
{
    if (!s_on) { return; }

    /* Lo que la interrupcion dejo a medias: remuestrear y, cuando hay un
     * subbloque entero, su FFT. Barato si no hay nada listo. */
    ft8_decimator_poll();

    mira_reloj();

    /* Principio de ranura: los segundos dan la vuelta de 14 a 0. Se arma
     * aqui y no se toca hasta que el adaptador diga que esta lleno. */
    /*
     * El borde de ranura del reloj no arranca la captura: la PROGRAMA. Lo
     * que arranca de verdad es el bloque de abajo, s_ajuste_ms despues. Con
     * el ajuste a cero se comporta igual que antes, porque entonces el
     * instante programado es este mismo.
     */
    if (s_seg < s_seg_ant) {
        s_arranca_ms = g_msticks + (uint32_t)s_ajuste_ms;
        s_pendiente = 1U;
    }
    s_seg_ant = s_seg;

    if (s_pendiente && ((int32_t)(g_msticks - s_arranca_ms) >= 0)) {
        s_pendiente = 0U;
        /*
         * ==============================================================
         * *** Y ANTES DE BORRARLA, SE DECODIFICA LO QUE HAYA ***
         * 28/10/2026. El usuario: oia la ranura entera de pitidos y no
         * salia nada, y "eso podria pasar una vez pero no tan a menudo".
         * ==============================================================
         *
         * AQUI SE TIRABA LA RANURA ENTERA, EN SILENCIO. La captura solo
         * se decodificaba si llegaba a los 93 bloques exactos, y este
         * borde la ponia a cero pasara lo que pasara. Las cuentas dicen
         * lo apretado que era eso:
         *
         *     bloque .............. 512 muestras a 3.200 Hz = 160 ms
         *     ranura llena ........ 93 bloques  = 14,880 s
         *     ranura de FT8 ....... 15,000 s
         *     margen .............. 120 ms, o sea MENOS DE UN BLOQUE
         *
         * Con ese margen bastaba cualquiera de estas dos para perder el
         * ciclo entero:
         *
         *   - UN SOLO SUBBLOQUE PERDIDO. El remuestreador tiene dos
         *     buffers, 320 ms de colchon: un paron del bucle principal
         *     mas largo que eso se come 160 ms de audio y la ranura ya
         *     no llega. Lo cuenta ft8_decimator_perdidos().
         *
         *   - Y LA RANURA EN LA QUE EL AUTOAJUSTE CAMBIA. cuadra_sola()
         *     corre al final de cada tanda y mueve el arranque de la
         *     captura; la ranura que esta en vuelo cuando eso pasa se
         *     queda corta por el rato que se haya movido.
         *
         *     (Aqui llegue a escribir que un ajuste de N ms dejaba la
         *     ventana en 15.000-N y que por encima de 120 ms la ranura no
         *     llegaba NUNCA a 93 bloques, o sea que el autoajuste mataba
         *     FT8 para siempre. Es FALSO, y lo enseño sim/ft8_ranuras.c
         *     al correrlo: el arranque se difiere los mismos N ms en CADA
         *     borde, asi que la ventana sigue midiendo 15 s enteros, solo
         *     que corrida. Se queda escrito para no volver a razonarlo
         *     mal.)
         *
         * LO QUE SE HACE: si la ranura que se acaba tiene bloques de
         * sobra para que quepa un mensaje, se decodifica CON LOS QUE
         * TENGA en vez de tirarla. Ft8Lib ya lo admite: decode.c mira
         * `block >= wf->num_blocks` y pone a cero las verosimilitudes de
         * los simbolos que falten, que para el LDPC son borrados y se
         * los come. Una emision ocupa 79 bloques de los 93.
         *
         * Asi el ajuste deja de ser mortal -mueve la ventana, no la
         * mata- y un subbloque perdido cuesta un simbolo borrado en vez
         * de un ciclo entero.
         */
        if (!s_decodificando
            && ft8_waterfall_bloques() >= (uint16_t)FT8_MIN_BLOQUES
            && !ft8_waterfall_is_full()) {
            s_cortas++;
            ft8_waterfall_cierra_ranura();
            s_decodificando = 1U;
            s_ms_ini = g_msticks;
            ft8_decoder_slot_empieza();
            /* Y NO se llama a ft8_waterfall_reset() detras: cerrar la
             * ranura ya ha desviado la captura y puesto el desvio a cero,
             * que es exactamente el arranque de la ranura nueva. Llamarlo
             * seria volver a ponerlo a cero, que no hace daño, pero el
             * decimador si hay que reiniciarlo igual. */
            ft8_decimator_reset();
        } else {
            ft8_decimator_reset();
            ft8_waterfall_reset();
        }
    }

    /* Mientras se decodifica NO se arma nada nuevo: la captura ya se rearmo
     * al empezar, y is_full() mira la captura viva, no la foto. Esa es
     * ademas la razon por la que aqui ya no hay un contador de ranuras
     * perdidas: ver el bloque de arriba donde vivia. */
    if (!s_decodificando && ft8_waterfall_is_full()) {
        /*
         * El orden importa y no es el evidente: PRIMERO la foto y volver a
         * armar, DESPUES decodificar. Decodificar se lleva sus buenos
         * cientos de milisegundos, y si se hiciera antes de rearmar, ese
         * rato saldria de la ranura siguiente y la radio se iria quedando
         * atras un poco mas en cada vuelta. Esto es del proyecto padre y
         * esta explicado en el comentario de mag_snapshot en
         * ft8_shared_ram.h - lo descubrieron midiendo contra un servidor de
         * hora, y se cree.
         */
        /*
         * Cerrar la ranura DESVIA la captura a un buffer aparte y deja mag[]
         * congelado para el decodificador. Antes esto copiaba mag[] entero
         * -23.808 bytes- y aqui no se copia nada: ver el comentario de
         * `lado` en ft8_shared_ram.h.
         *
         * Y NO se llama a ft8_waterfall_reset(): reiniciar ahora pondria la
         * captura a escribir en mag[0], que es justo lo que se va a leer.
         * De eso se encarga el desvio.
         */
        ft8_waterfall_cierra_ranura();

        /*
         * Y AQUI NO SE DECODIFICA: aqui se EMPIEZA. Ver el comentario largo
         * de ft8_decoder_slot_empieza().
         *
         * Decodificar entero de una sentada bloqueaba el bucle principal
         * varios segundos, y mientras nadie vaciaba el remuestreador, que
         * solo aguanta 320 ms. A la ranura siguiente le faltaba audio del
         * principio, no llegaba a sus 93 bloques, se reiniciaba en el borde
         * de ranura y no decodificaba. Se veia como "cinco lineas y luego
         * nada": solo salia adelante una tanda de cada varias.
         */
        s_decodificando = 1U;
        s_ms_ini = g_msticks;
        ft8_decoder_slot_empieza();
    }

    /*
     * Un candidato por vuelta, con el remuestreador vaciado ANTES de cada
     * uno. Ese orden es el arreglo entero: lo primero que se hace en cada
     * vuelta es no perder audio; lo segundo, avanzar el trabajo.
     */
    if (s_decodificando) {
        /*
         * VARIOS CANDIDATOS POR VUELTA, CON RELOJ. 27/09/2026.
         *
         * Y pintaba cada dos, o cada tres.
         *
         * Aqui se hacia UN candidato por vuelta del bucle principal. El
         * trabajo por candidato es pequeno, pero el bucle principal no va
         * suelto: lo marca el repintado del espectro, unos 69 ms por
         * vuelta. Asi que la decodificacion avanzaba a 14 candidatos por
         * segundo pasara lo que pasara, y con la ventana de entonces -1.600
         * Hz; desde el 28/10/2026 son 3.200- salen
         * del orden de cien o mas. Cien candidatos a 69 ms son SIETE
         * SEGUNDOS; doscientos, catorce.
         *
         * Y el borde de ranura de arriba dice "si se esta decodificando,
         * no se abre ranura nueva". O sea que en cuanto la decodificacion
         * se pasa de los 15 segundos de una ranura, la siguiente se pierde
         * ENTERA: sale una tanda si y otra no. Que es exactamente lo que
         * se ve.
         *
         * El limite de verdad no es el bucle, es el remuestreador: aguanta
         * 320 ms sin que nadie lo vacie. Asi que en vez de un candidato se
         * hacen los que quepan en 8 ms -un 2,5% de ese colchon, y menos de
         * un cuadro de pantalla-, vaciandolo entre medias igual que antes.
         * Son unos ocho candidatos por vuelta en lugar de uno.
         *
         * Lo que NO se hace es quitar el guardia del borde de ranura:
         * saltarse una ranura de vez en cuando es mejor que decodificar
         * con audio a medias, y ahora casi nunca hace falta.
         */
        uint32_t t0 = g_msticks;
        uint8_t  sigue = 1U;

        ft8_decimator_poll();
        while (sigue && ((uint32_t)(g_msticks - t0) < FT8_PASO_MS)) {
            sigue = ft8_decoder_slot_paso();
            ft8_decimator_poll();
        }

        /*
         * ==============================================================
         * *** EL TOPE DE RELOJ - 02/11/2026, noche. ***
         * ==============================================================
         *
         * LO QUE PASABA. El trozo de arriba mira el reloj ANTES de cada
         * candidato, y un candidato no se puede partir: es la extraccion
         * de los 79 simbolos mas el LDPC entero. Medido por el cable con
         * la banda llena, UN candidato cuesta de 46 a 54 ms en el chip de
         * verdad, o sea que el trozo de 8 ms se pasa seis veces y no hay
         * nada que lo pare.
         *
         * Con 62 candidatos -que es lo que da 40 m a las nueve de la
         * noche- son mas de tres segundos de reloj. El desvio aguanta
         * FT8_ADAPTER_LADO_BLOQUES bloques, hoy 1,92 s. Lo que pasa de
         * ahi es audio de la ranura SIGUIENTE que se pierde, y una ranura
         * a la que le falta audio no decodifica nada aunque suene llena.
         * Se veia como "hay pasadas que no sacan ni una", con el contador
         * de perdidos subiendo.
         *
         * LO QUE SE HACE. Pararse a tiempo. Al llegar a FT8_TOPE_BLOQUES
         * se deja lo que quede y se reintegra: se pierden los candidatos
         * que falten de ESTA ranura en vez de la SIGUIENTE entera.
         *
         * Y por eso los candidatos van ordenados de mas fuerte a mas
         * flojo (ver ft8_decoder_slot_empieza): lo que se queda sin hacer
         * es siempre lo de abajo del todo.
         *
         * EL NUMERO. Dos bloques por debajo del desvio, no el desvio
         * entero: entre que esto decide parar y ft8_waterfall_reintegra()
         * corre, la captura sigue entrando. Dos bloques son 320 ms de
         * holgura sobre un paso de bucle que en el peor caso medido son
         * 67 ms.
         *
         * NO ES UN APAÑO PARA NO ARREGLAR LA VELOCIDAD. Es la red: por
         * rapido que se ponga el decodificador, siempre habra una banda
         * lo bastante llena como para no acabar, y lo que no puede pasar
         * es que eso cueste la ranura de al lado.
         */
        /* Y SOLO CON LA CAPTURA DESVIADA, que es lo que hace que
         * ft8_waterfall_bloques() cuente bloques DEL DESVIO. Sin esta
         * guarda devolveria los de la captura viva -hasta 93- y el tope
         * saltaria en el primer candidato de cada ranura. Las dos
         * banderas se encienden y se apagan juntas, pero atar el tope a
         * esa coincidencia es justo la clase de cosa que se rompe sola el
         * dia que una de las dos cambie. */
        if (sigue
            && (((uint32_t)(g_msticks - s_ms_ini) >= FT8_TOPE_MS)
                || (ft8_waterfall_desviada()
                    && ft8_waterfall_bloques() >= FT8_TOPE_BLOQUES))) {
            s_cortadas++;
            sigue = 0U;
        }

        if (!sigue) {
            ft8_decoded_msg_t m;
            uint8_t n = 0U;

            /* Se acabo: lo capturado a un lado vuelve al principio de mag[]
             * y la captura sigue ahi como si no hubiera pasado nada. */
            ft8_waterfall_reintegra();

            s_decodificando = 0U;
            s_ms_dec = (uint16_t)((g_msticks - s_ms_ini) > 65535UL
                                  ? 65535UL : (g_msticks - s_ms_ini));

            while (ft8_decoder_get_message(&m)) {
                linea_nueva(m.line);
                n++;
            }
            s_ultima = n;
            s_total  = ft8_decoder_get_total_count();

            cuadra_sola();
        }
    }
}
