/*
 * RWM - 4996 / 9996 / 14996 kHz, Moscu. Ver hora_rwm.h para QUE da esta
 * emisora y, sobre todo, que es lo que NO da.
 *
 * ESTE FICHERO NO INCLUYE NADA DEL GD32 A PROPOSITO, igual que dcf77.c: asi
 * el simulador lo compila tal cual y el banco mide el decodificador de
 * verdad y no una copia.
 */
#include "hora_rwm.h"
#include <math.h>   /* sqrtf: la magnitud de I y Q se saca aqui */

/* ---------------------------------------------------------------------
 * LAS DURACIONES, EN MILISEGUNDOS, Y DE DONDE SALEN
 * ---------------------------------------------------------------------
 * De la norma, no de oido:
 *
 *   tren de 1 Hz    pulsos de 100 ms, uno por segundo; el del minuto, 500
 *   tren de 10 Hz   pulsos de 20 ms, diez por segundo; 40 ms el que cae en
 *                   el segundo, 500 el que cae en el minuto
 *   DUT1            el pulso del segundo se DOBLA: sale un segundo pulso
 *                   entre los 200 y los 300 ms de ese segundo
 *
 * Las ventanas de aceptacion son anchas a proposito. El ruido se come los
 * bordes de un pulso por los dos lados, asi que lo medido siempre sale mas
 * corto que lo nominal, nunca mas largo; por eso los minimos estan holgados
 * y los maximos no tanto.
 * --------------------------------------------------------------------- */
#define RWM_P100_MIN_MS    40U    /* el de 100 ms del tren de 1 Hz */
#define RWM_P100_MAX_MS   180U
#define RWM_P20_MIN_MS      6U    /* los de 20 y 40 ms del tren de 10 Hz */
#define RWM_P20_MAX_MS     70U
#define RWM_MIN_MIN_MS    300U    /* el del minuto, 500 ms */
#define RWM_MIN_MAX_MS    700U
#define RWM_PORTA_MS     1500U    /* mas que esto seguido ya es portadora */

/* Separaciones entre principios de pulso. */
#define RWM_SEP_1HZ_MIN_MS   700U
#define RWM_SEP_1HZ_MAX_MS  1300U
#define RWM_SEP_10HZ_MIN_MS   60U
#define RWM_SEP_10HZ_MAX_MS  160U

/* El pulso doblado del DUT1 empieza entre 200 y 300 ms despues del que
 * marca el segundo. Se acepta de 150 a 380 por lo mismo que arriba. */
#define RWM_DOBLE_MIN_MS   150U
#define RWM_DOBLE_MAX_MS   380U

/* Dos subidas separadas por menos de esto son la misma, con un mordisco de
 * ruido en medio. El programa del PC usa 15 ms y es un numero razonable:
 * esta cuatro veces por debajo del pulso mas corto que hay que distinguir
 * -los 20 ms del tren rapido- y bastante por encima de lo que dura un
 * mordisco. */
#define RWM_FUNDE_MS        15U

/*
 * Cuanto hay que estar sin un solo pulso para dejar de creerse el ritmo. Un
 * tren de 1 Hz con un pulso perdido sigue siendo un tren de 1 Hz.
 *
 * *** Y OCHO SEGUNDOS NO ES UN NUMERO REDONDO: LO PIDE LA NORMA. ***
 *
 * El informe UIT-R TF.2487-0, tabla 23, dice que los trenes no llegan al
 * final del minuto -acaban en :19:55 y en :29:55- y añade al pie que ADEMAS
 * se saltan los segundos 56, 57, 58 y 59 de los minutos 9, 14, 19, 24, 29,
 * 39, 44, 49, 54 y 59. O sea que antes de cada borde de minuto importante
 * hay un hueco de CINCO SEGUNDOS SIN UN SOLO PULSO, y es a proposito.
 *
 * Con el olvido en tres segundos el ritmo se perdia justo ahi, y entonces
 * marca_minuto() -que con razon exige ritmo- RECHAZABA el borde. Resultado:
 * el borde de minuto se caia precisamente en los minutos en los que la
 * emisora lo marca, que son los que valen para poner el reloj. No se habria
 * encontrado nunca midiendo con una señal inventada: hizo falta leer la
 * norma.
 */
#ifndef RWM_OLVIDO_MS
#define RWM_OLVIDO_MS     8000U
#endif

/* ---------------------------------------------------------------------
 * EL SUELO Y EL PICO
 * ---------------------------------------------------------------------
 * El suelo BAJA deprisa y SUBE despacio: lo que interesa es el valle entre
 * pulsos, y un seguidor que suba deprisa se lo come el propio pulso. El
 * pico al reves, que para eso es el pico.
 *
 * Los dos son por bloque de muestra, no por ventana, para no tener que
 * guardar nada: este decodificador corre con cuatro flotantes de estado.
 * --------------------------------------------------------------------- */
#define RWM_PISO_BAJA   0.0040f
#define RWM_PISO_SUBE   0.0002f
#define RWM_PICO_SUBE   0.0500f
#define RWM_PICO_BAJA   0.00003f

/* Donde se pone el corte entre el suelo y el pico, y cuanto hay que caer
 * para considerar que el pulso ha terminado. El 0,6 de salida es la
 * histeresis: sin ella, un pulso cuyo nivel roza el corte se parte en
 * varios y las duraciones salen mal. */
#define RWM_CORTE       0.45f
#define RWM_SALIDA      0.60f

/* Por debajo de esta razon pico/suelo no hay nada que decodificar: ni se
 * intenta, para que el ruido no fabrique pulsos. */
#define RWM_RAZON_MIN   2.0f

/* ---------------------------------------------------------------------
 * EL POLO DE LA ENVOLVENTE, Y POR QUE TIENE QUE ESTAR
 * ---------------------------------------------------------------------
 * La primera version comparaba la envolvente CRUDA con el corte, sin
 * filtrar nada. A 3.000 muestras por segundo eso son 1.500 Hz de ruido
 * entrando en una decision de si/no, y el resultado es que una sola muestra
 * de ruido por encima del corte ABRE UN PULSO. Con la envolvente a 0,2 de
 * ruido -unos 20 dB, que en 40 metros de dia es un dia bueno- el ruido
 * cruzaba el corte unas 30 veces en cada hueco de 900 ms del tren lento, y
 * el decodificador se quedaba en "manipulacion irregular" para siempre.
 * Medido: sim/rwm.c, prueba 7, y el barrido de abajo.
 *
 * Un polo basta, y es lo mismo que hace dcf77.c -LPF_HZ- tres ficheros mas
 * alla. El corte se elige por medida, no de oido: lo mas corto que hay que
 * distinguir son los 20 ms del tren rapido, asi que el polo tiene que dejar
 * subir eso entero -a 50 Hz la constante de tiempo es 3,2 ms, o sea el 99,8%
 * en 20 ms- y a cambio recorta el ancho de ruido de 1.500 Hz a 50.
 *
 * La guarda del #ifndef es para que el banco pueda barrerlo de verdad: sin
 * ella un -DRWM_LPF_HZ no cambia nada y el barrido sale plano y mentiroso.
 */
#ifndef RWM_LPF_HZ
#define RWM_LPF_HZ      30.0f
#endif

/* ---------------------------------------------------------------------
 * Y EL POLO DE ANTES DE DETECTAR, QUE ES OTRA COSA
 * ---------------------------------------------------------------------
 * El de arriba filtra la envolvente, o sea DESPUES de detectar. Este
 * filtra I y Q, o sea ANTES, y por eso vale mucho mas: el ruido que entra
 * en la deteccion es el que cabe en el filtro de canal de AM -unos 4 kHz-
 * y detectar con todo ese ruido dentro tira la relacion senal/ruido antes
 * de que nadie pueda hacer nada con ella.
 *
 * RWM es una portadora conmutada y quieta: no ocupa mas que el ancho que
 * le dan sus propios flancos. Los pulsos mas cortos son de 20 ms, asi que
 * con un paso bajo complejo de unas decenas de hercios pasan enteros.
 *
 * El limite por arriba lo pone el desvio de sintonia, no la senal: un polo
 * complejo demasiado estrecho se come la portadora si el dial no esta
 * clavado. Por eso el barrido del banco mide las dos cosas a la vez, el
 * ruido que aguanta Y el desvio que tolera. Ver sim/rwm_iq.c.
 */
#ifndef RWM_IQ_HZ
#define RWM_IQ_HZ      200.0f
#endif

/* ---------------------------------------------------------------------
 * Y EL FILTRO SE CENTRA DONDE ESTA LA PORTADORA, NO DONDE DEBERIA ESTAR
 * ---------------------------------------------------------------------
 * Un paso bajo complejo centrado en continua da por hecho que el dial esta
 * clavado. No lo esta nunca: el cuarzo se va con la temperatura, el paso de
 * sintonia es de 1 kHz y el que gira el mando es una persona. Medido: con
 * el polo en 40 Hz y 100 Hz de desvio, filtrar salia PEOR que no filtrar.
 *
 * COMO SE ENCUENTRA, Y SIN UN SOLO ANGULO. El giro por muestra de una
 * portadora es z[n] por el conjugado de z[n-1]: un numero complejo cuyo
 * argumento es el desvio y cuyo modulo es la potencia. Se acumula tal cual,
 * sin sacarle el arcotangente, y ahi esta la gracia: el ruido no es
 * coherente de una muestra a la siguiente, asi que su producto apunta a
 * cualquier sitio y SE CANCELA SOLO en la suma. La portadora no. Por eso
 * esto funciona con la portadora enterrada en ruido, que es justo cuando
 * hace falta.
 *
 * Y como lo que se necesita es el giro, no el angulo, no hay ni atan2 ni
 * seno ni coseno en todo el camino: el acumulador normalizado A MODULO 1 ya
 * ES el giro por muestra, y desgirar es multiplicar por el conjugado.
 *
 * Con el filtro centrado, el polo puede ser mucho mas estrecho que los
 * 200 Hz que hacian falta para tragar el desvio. Ver el barrido de
 * sim/rwm_iq.c.
 */
#ifndef RWM_GIRO_A
#define RWM_GIRO_A     0.0005f    /* lo lento que sigue al dial */
#endif


/* Cuantas separaciones seguidas hacen falta para creerse un tren. Ver
 * s_racha. */
#define RWM_RACHA       3U

/* ---------------------------------------------------------------------
 * LA VENTANA DEL BORDE DE MINUTO
 * ---------------------------------------------------------------------
 * Levantado por el usuario que reporto RWM: el decodificador tiene que
 * abrir una ventana para el borde de minuto y despreciar lo que caiga
 * fuera. Tenia razon y no estaba.
 *
 * Un pulso de medio segundo solo es el borde de minuto SI TOCA. Estando el
 * compas cogido, el contador de segundos ya sabe cuando toca: un pulso
 * largo en el segundo 23 no es un borde, es una interferencia que ha
 * pegado dos pulsos o un trozo de otra emisora. Aceptarlo mueve el reloj
 * casi un minuto entero.
 *
 * Se abre en el segundo 55 y no en el 58 porque la norma -UIT-R
 * TF.2487-0, nota de la tabla 23- se salta los segundos 56 a 59 de ciertos
 * minutos: el contador se queda clavado en 55 y el borde llega cinco
 * segundos despues. Con la ventana en 58 se perderian justo esos, que son
 * los que valen.
 *
 * Y hay dos puertas traseras a proposito, porque una ventana que no se
 * puede abrir deja la radio muda para siempre:
 *   - si no hay NINGUN borde todavia, cualquiera vale: es como se engancha;
 *   - si del ultimo hace mas de RWM_VENTANA_MAX_MS, el contador ya no vale
 *     nada y se vuelve a enganchar a pelo.
 */
#ifndef RWM_VENTANA_SEG
#define RWM_VENTANA_SEG      55U
#endif
#define RWM_VENTANA_MAX_MS  90000UL

static float    s_fs;
/*
 * LAS TRES CONVERSIONES QUE rwm_feed() NECESITA, PRECALCULADAS.
 *
 * La primera version las sacaba con ms_a_n() DENTRO del bucle de muestra: un
 * multiplicar y un dividir en coma flotante, tres veces, 3.000 veces por
 * segundo y dentro de la interrupcion. Y para convertir constantes, que no
 * cambian. Se calculan en rwm_init() y ya.
 */
static uint32_t s_n_calienta;     /* el cuarto de segundo de arranque */
static uint32_t s_n_funde;        /* RWM_FUNDE_MS en muestras */
static uint32_t s_n_porta;        /* RWM_PORTA_MS en muestras */
static uint32_t s_n_olvido;       /* RWM_OLVIDO_MS en muestras */
static float    s_piso, s_pico;
static float    s_lpf;            /* la envolvente ya filtrada */
static float    s_lpf_a;          /* el coeficiente del polo */
static float    s_fi, s_fq;       /* I y Q filtrados, antes de detectar */
static float    s_iq_a;           /* el coeficiente de su polo */
static float    s_zi, s_zq;       /* la muestra anterior, para el giro */
static float    s_ai, s_aq;       /* el giro por muestra, acumulado */
static uint32_t s_n;              /* muestras desde rwm_init() */

static uint8_t  s_dentro;         /* 1 = dentro de un pulso */
static uint32_t s_ini;            /* donde empezo el pulso de ahora */
static uint32_t s_fin_ant;        /* donde acabo el anterior */
static uint32_t s_ini_ant;        /* donde empezo el anterior */
static uint8_t  s_hay_ant;
/*
 * Y DONDE EMPEZO EL DE ANTES DEL ANTERIOR, que hace falta para una sola
 * cosa: cuando dos subidas se funden en un pulso -ver s_n_funde-, el que
 * sirve de referencia para medir la separacion ya no es el anterior, porque
 * el anterior Y EL DE AHORA SON EL MISMO PULSO. La version de antes ponia
 * s_hay_ant a cero y se quedaba sin referencia, con dos consecuencias: la
 * separacion salia 0 y rompia la racha, y s_ini_ant se quedaba clavado en
 * el primer principio, asi que cada mordisco alargaba el mismo pulso sin
 * fin. Medido con ruido 0,2: 327 fundidos y ni una separacion valida.
 */
static uint32_t s_ini_pre;
static uint8_t  s_hay_pre;

static uint8_t  s_estado;
/*
 * EL RITMO HAY QUE GANARSELO, Y ESTO LO DIJO EL BANCO.
 *
 * La primera version declaraba el tren con UNA separacion que cuadrara, y
 * con eso 60 segundos de ruido puro fabricaban 10.391 pulsos y un borde de
 * minuto inventado -sim/rwm.c, prueba 6-. Un borde inventado es lo peor que
 * puede pasar aqui: pone el reloj mal y con cara de estar bien.
 *
 * Asi que hacen falta RWM_RACHA separaciones seguidas del mismo tren, que es
 * la misma regla que sim/sstv_auto.c tiene medida para adivinar el modo de
 * SSTV sin cabecera: tres intervalos que se parezcan entre si. El ruido da
 * separaciones cualesquiera, no tres seguidas de un segundo.
 */
static uint8_t  s_racha;          /* separaciones buenas seguidas */
static uint8_t  s_racha_de;       /* de que tren son */
static uint32_t s_ultimo_pulso;   /* muestra del ultimo pulso valido */
static uint32_t s_marca;          /* muestra del ultimo borde de minuto */
static uint8_t  s_marca_hay;
static uint32_t s_segundo;
static uint32_t s_pulsos;

/* El DUT1 se cuenta por tandas: cuantos segundos doblados han salido en
 * cada una de las cuatro ventanas de la norma. Se publica al llegar al
 * segundo 40, que es cuando las cuatro han pasado. */
static uint8_t  s_dob_pos, s_dob_neg, s_dob_dpos, s_dob_dneg;
static int8_t   s_dut1, s_ddut1;

/*
 * APUNTA EL PULSO QUE ACABA DE CERRARSE como referencia del siguiente, y
 * guarda la referencia vieja por si hay que volver a ella: ver s_ini_pre.
 * Las seis ramas de pulso() hacian estas tres asignaciones a mano.
 */
static void apunta(uint32_t ini, uint32_t ancho)
{
    s_ini_pre = s_ini_ant;
    s_hay_pre = s_hay_ant;
    s_ini_ant = ini;
    s_fin_ant = ini + ancho;
    s_hay_ant = 1U;
}

static uint32_t ms_a_n(uint32_t ms)
{
    return (uint32_t)((s_fs * (float)ms) / 1000.0f + 0.5f);
}

static uint32_t n_a_ms(uint32_t n)
{
    if (s_fs <= 0.0f) { return 0U; }
    return (uint32_t)(((float)n * 1000.0f) / s_fs + 0.5f);
}

void rwm_init(float fs_hz)
{
    s_fs = (fs_hz > 0.0f) ? fs_hz : 1.0f;
    s_n_calienta = ms_a_n(250U);
    s_n_funde    = ms_a_n(RWM_FUNDE_MS);
    s_n_porta    = ms_a_n(RWM_PORTA_MS);
    s_n_olvido   = ms_a_n(RWM_OLVIDO_MS);
    s_piso = 0.0f; s_pico = 0.0f;
    /* 1 - exp(-2*pi*fc/fs) linealizado, igual que dcf77_start(): con fc muy
     * por debajo de fs el error no llega al 1% y se ahorra una exp(). */
    s_lpf_a = 6.2831853f * RWM_LPF_HZ / s_fs;
    if (s_lpf_a > 1.0f) { s_lpf_a = 1.0f; }
    s_lpf = 0.0f;
    s_iq_a = 6.2831853f * RWM_IQ_HZ / s_fs;
    if (s_iq_a > 1.0f) { s_iq_a = 1.0f; }
    s_fi = 0.0f; s_fq = 0.0f;
    s_zi = 0.0f; s_zq = 0.0f;
    s_ai = 0.0f; s_aq = 0.0f;
    s_n = 0U;
    s_dentro = 0U; s_ini = 0U; s_fin_ant = 0U; s_ini_ant = 0U; s_hay_ant = 0U;
    s_ini_pre = 0U; s_hay_pre = 0U;
    s_estado = (uint8_t)RWM_BUSCA;
    s_racha = 0U; s_racha_de = (uint8_t)RWM_BUSCA;
    s_ultimo_pulso = 0U;
    s_marca = 0U; s_marca_hay = 0U;
    s_segundo = 0U; s_pulsos = 0U;
    s_dob_pos = 0U; s_dob_neg = 0U; s_dob_dpos = 0U; s_dob_dneg = 0U;
    s_dut1 = RWM_DUT_SIN_MEDIR; s_ddut1 = RWM_DUT_SIN_MEDIR;
}

/*
 * EL BORDE DE MINUTO, que es lo unico que esta emisora da y la radio
 * necesita. Pone el contador de segundos a cero y apunta DONDE cayo, para
 * que rwm_atraso_ms() pueda decir cuanto hace.
 */
static void marca_minuto(uint32_t en)
{
    s_marca = en;
    s_marca_hay = 1U;
    s_segundo = 0U;
    /* Y las cuatro tandas del DUT1 vuelven a empezar: son por minuto. */
    s_dob_pos = 0U; s_dob_neg = 0U; s_dob_dpos = 0U; s_dob_dneg = 0U;
}

/*
 * UN SEGUNDO MAS. En el tren de 1 Hz lo marca cada pulso; en el de 10 Hz,
 * solo el ancho -40 ms contra 20-.
 */
static void pasa_un_segundo(void)
{
    s_segundo++;
    if (s_segundo >= 60U) { s_segundo = 0U; }
    /*
     * EL DUT1 SE PUBLICA AL PASAR LA CUARTA VENTANA, no antes: las de
     * dUT1 son los segundos 21-24 y 31-34, asi que hasta el 35 no estan
     * las cuatro cuentas hechas. Publicarlo a medias daria un numero que
     * cambia solo mientras pasa el minuto.
     */
    if (s_segundo == 40U) {
        if (s_dob_pos != 0U && s_dob_neg == 0U) {
            s_dut1 = (int8_t)s_dob_pos;
        } else if (s_dob_neg != 0U && s_dob_pos == 0U) {
            s_dut1 = (int8_t)(-(int)s_dob_neg);
        } else if (s_dob_pos == 0U && s_dob_neg == 0U) {
            s_dut1 = 0;
        }
        if (s_dob_dpos != 0U && s_dob_dneg == 0U) {
            s_ddut1 = (int8_t)s_dob_dpos;
        } else if (s_dob_dneg != 0U && s_dob_dpos == 0U) {
            s_ddut1 = (int8_t)(-(int)s_dob_dneg);
        } else if (s_dob_dpos == 0U && s_dob_dneg == 0U) {
            s_ddut1 = 0;
        }
    }
}

/*
 * UN PULSO QUE ACABA DE TERMINAR: empezo en `ini` y duro `ancho` muestras.
 * Aqui se decide que es y que dice.
 */
static void pulso(uint32_t ini, uint32_t ancho)
{
    uint32_t ms  = n_a_ms(ancho);
    uint32_t sep = s_hay_ant ? n_a_ms(ini - s_ini_ant) : 0U;

    /* Una manipulacion mas larga que esto no es un pulso del reloj: o es la
     * portadora continua, o es una raya larga del Morse. Ni una ni otra
     * dicen la hora, asi que se descarta y se rompe la racha. */
    if (ms > RWM_PORTA_MS) {
        s_racha = 0U;
        s_hay_ant = 0U;
        return;
    }

    /*
     * EL PULSO DEL MINUTO, 500 ms. Vale en los dos trenes y es el unico que
     * la radio de verdad necesita, asi que se mira el primero.
     */
    if (ms >= RWM_MIN_MIN_MS && ms <= RWM_MIN_MAX_MS) {
        /*
         * *** Y SOLO SI YA HAY RITMO. Ver s_racha. *** Un pulso de medio
         * segundo lo fabrica el ruido sin despeinarse; lo que el ruido no
         * fabrica es un pulso de medio segundo DENTRO de un tren que ya
         * venia marcando el compas. El programa de PC de referencia hace lo
         * mismo: solo busca el marcador mientras cree estar en uno de los
         * dos trenes.
         */
        if (s_estado == (uint8_t)RWM_1HZ || s_estado == (uint8_t)RWM_10HZ) {
            /* Y SOLO SI TOCA. Ver RWM_VENTANA_SEG. */
            if (!s_marca_hay
                || s_segundo >= RWM_VENTANA_SEG
                || n_a_ms(ini - s_marca) > RWM_VENTANA_MAX_MS) {
                marca_minuto(ini);
            }
        }
        s_ultimo_pulso = ini;
        s_pulsos++;
        apunta(ini, ancho);
        return;
    }

    /*
     * EL PULSO DOBLADO DEL DUT1, que NO es un segundo: cae dentro del
     * segundo que acaba de empezar, entre 200 y 300 ms de su principio. Se
     * reconoce por la separacion respecto del anterior, no por su ancho,
     * porque mide lo mismo que el otro.
     */
    if (s_estado == (uint8_t)RWM_1HZ && s_hay_ant
        && sep >= RWM_DOBLE_MIN_MS && sep <= RWM_DOBLE_MAX_MS
        && ms >= RWM_P100_MIN_MS && ms <= RWM_P100_MAX_MS) {
        uint32_t sg = s_segundo;

        if (sg >= 1U  && sg <= 8U)  { s_dob_pos++; }
        else if (sg >= 9U  && sg <= 16U) { s_dob_neg++; }
        else if (sg >= 21U && sg <= 24U) { s_dob_dpos++; }
        else if (sg >= 31U && sg <= 34U) { s_dob_dneg++; }
        s_pulsos++;
        apunta(ini, ancho);
        return;
    }

    /*
     * LOS DOS TRENES, Y LOS DECIDE LA SEPARACION - NO EL ANCHO.
     *
     * *** Y ESTO LO CAZO EL BANCO. *** La primera version miraba el ancho
     * primero, con la ventana del tren lento de 40 a 180 ms y la del rapido
     * de 6 a 70: se solapan entre 40 y 70, y justo ahi cae el pulso de 40 ms
     * que marca el segundo en el tren de 10 Hz. Como el lento se probaba
     * antes, ese pulso se iba por su rama y el contador de segundos del tren
     * rapido se quedaba clavado en cero -sim/rwm.c, prueba 3-, con el tren
     * reconocido y el borde de minuto encontrado. Un fallo que no se ve: todo
     * lo demas funcionaba.
     *
     * Estrecharlas para que no se solapen seria peor: el ruido se come los
     * bordes y un pulso de 100 ms puede medir 60. Lo que NO se mueve con el
     * ruido es la separacion -un segundo es un segundo, y una decima es una
     * decima-, asi que manda ella y el ancho solo confirma.
     */
    if (s_hay_ant && sep >= RWM_SEP_10HZ_MIN_MS && sep <= RWM_SEP_10HZ_MAX_MS
        && ms >= RWM_P20_MIN_MS && ms <= RWM_P20_MAX_MS) {
        if (s_racha_de != (uint8_t)RWM_10HZ) { s_racha = 0U; }
        s_racha_de = (uint8_t)RWM_10HZ;
        if (s_racha < 255U) { s_racha++; }
        if (s_racha >= RWM_RACHA) {
            s_estado = (uint8_t)RWM_10HZ;
            /* El de 40 ms marca el segundo; los de 20, no. Se parte por la
             * mitad de la ventana. */
            if (ms >= 30U) { pasa_un_segundo(); }
        }
        s_ultimo_pulso = ini;
        s_pulsos++;
        apunta(ini, ancho);
        return;
    }

    if (s_hay_ant && sep >= RWM_SEP_1HZ_MIN_MS && sep <= RWM_SEP_1HZ_MAX_MS
        && ms >= RWM_P100_MIN_MS && ms <= RWM_P100_MAX_MS) {
        if (s_racha_de != (uint8_t)RWM_1HZ) { s_racha = 0U; }
        s_racha_de = (uint8_t)RWM_1HZ;
        if (s_racha < 255U) { s_racha++; }
        if (s_racha >= RWM_RACHA) {
            s_estado = (uint8_t)RWM_1HZ;
            pasa_un_segundo();
        }
        s_ultimo_pulso = ini;
        s_pulsos++;
        apunta(ini, ancho);
        return;
    }

    /*
     * Un pulso del ancho de uno de los dos trenes pero a una separacion que
     * no es de ninguno: se apunta como referencia -hace falta un primer
     * pulso para poder medir la separacion del siguiente- pero no suma
     * racha. Es lo que pasa con el primero de todos y con el que llega
     * despues de un hueco.
     */
    if (ms <= RWM_P100_MAX_MS) {
        s_racha = 0U;
        s_ultimo_pulso = ini;
        s_pulsos++;
        apunta(ini, ancho);
        return;
    }

    /* Cualquier otra duracion es manipulacion que no cuadra con el reloj:
     * la identificacion en Morse cae aqui, y tambien el ruido. */
    s_estado = (uint8_t)RWM_MORSE;
    apunta(ini, ancho);
}

void rwm_feed(float muestra)
{
    float v = (muestra < 0.0f) ? -muestra : muestra;
    float corte, salida, razon;

    s_n++;

    /* EL POLO VA LO PRIMERO: lo que miran el suelo, el pico y el comparador
     * es la envolvente FILTRADA, no la cruda. Ver RWM_LPF_HZ. */
    s_lpf += s_lpf_a * (v - s_lpf);
    v = s_lpf;

    /* El suelo y el pico, los dos con ataque y caida distintos. Ver sus
     * constantes. */
    if (v < s_piso) { s_piso += RWM_PISO_BAJA * (v - s_piso); }
    else            { s_piso += RWM_PISO_SUBE * (v - s_piso); }
    if (v > s_pico) { s_pico += RWM_PICO_SUBE * (v - s_pico); }
    else            { s_pico += RWM_PICO_BAJA * (v - s_pico); }

    /* Los primeros instantes no valen: los seguidores arrancan en cero y
     * cualquier cosa parece un pulso. Un cuarto de segundo basta. */
    if (s_n < s_n_calienta) { return; }

    razon = (s_piso > 1.0e-9f) ? (s_pico / s_piso) : 0.0f;
    if (razon < RWM_RAZON_MIN) {
        /* Nada que sacar de aqui. Si veniamos de un tren, se olvida solo
         * por el tiempo sin pulsos, abajo. */
        if (s_dentro) { s_dentro = 0U; }
    } else {
        corte  = s_piso + RWM_CORTE * (s_pico - s_piso);
        salida = s_piso + (RWM_CORTE * RWM_SALIDA) * (s_pico - s_piso);

        if (!s_dentro) {
            if (v >= corte) {
                /*
                 * Y SI LA SUBIDA CAE PEGADA A LA BAJADA ANTERIOR, es el
                 * MISMO pulso con un mordisco de ruido en medio: se
                 * reanuda el de antes en vez de abrir uno nuevo. Sin esto
                 * un pulso de 100 ms partido en dos sale como dos de 40 y
                 * ni uno de los dos cuadra con nada.
                 */
                if (s_hay_ant && (s_n - s_fin_ant) <= s_n_funde
                    && s_ini_ant != 0U) {
                    s_ini = s_ini_ant;
                    /* El anterior deja de ser un pulso cerrado -es ESTE- y
                     * la referencia para medir la separacion pasa a ser el
                     * de antes que el. Ver s_ini_pre. */
                    s_ini_ant = s_ini_pre;
                    s_hay_ant = s_hay_pre;
                } else {
                    s_ini = s_n;
                }
                s_dentro = 1U;
            }
        } else {
            if (v <= salida) {
                s_dentro = 0U;
                pulso(s_ini, s_n - s_ini);
            } else if ((s_n - s_ini) > s_n_porta) {
                /* Lleva encendido demasiado: portadora. Se cierra para no
                 * contar un pulso de minuto que no lo es. */
                s_dentro = 0U;
                s_racha = 0U;
                s_hay_ant = 0U;
            }
        }
    }

    /* EL OLVIDO: sin pulsos durante RWM_OLVIDO_MS ya no hay ritmo que
     * conservar. No se borra la marca de minuto -esa sigue valiendo para
     * decir cuanto hace- sino el estado. */
    if (s_ultimo_pulso != 0U
        && (s_n - s_ultimo_pulso) > s_n_olvido) {
        if (s_estado == (uint8_t)RWM_1HZ || s_estado == (uint8_t)RWM_10HZ) {
            s_estado = (uint8_t)RWM_CALLADO;
        }
        s_racha = 0U;
        s_hay_ant = 0U;
    }
}

void rwm_info(rwm_info_t *out)
{
    float razon;
    uint32_t n;

    if (!out) { return; }
    out->estado    = s_estado;
    out->marca_hay = s_marca_hay;
    out->segundo   = s_segundo;
    out->pulsos    = s_pulsos;
    out->dut1      = s_dut1;
    out->ddut1     = s_ddut1;
    out->marca_hace_ms = rwm_atraso_ms();

    /* El nivel con la misma escala que HFDL -(razon - 1) x 12, topado a
     * 99-, para que los dos renglones de la radio se lean igual. */
    razon = (s_piso > 1.0e-9f) ? (s_pico / s_piso) : 0.0f;
    if (razon <= 1.0f) {
        out->nivel = 0U;
    } else {
        n = (uint32_t)((razon - 1.0f) * 12.0f);
        out->nivel = (uint8_t)((n > 99U) ? 99U : n);
    }
}

uint32_t rwm_atraso_ms(void)
{
    if (!s_marca_hay) { return 0U; }
    return n_a_ms(s_n - s_marca);
}

/*
 * LA ENTRADA BUENA: I Y Q, Y LA MAGNITUD SE SACA AQUI.
 *
 * La diferencia con pasar la envolvente ya hecha no es de comodidad. El
 * detector de envolvente es NO LINEAL: por debajo de cierta relacion
 * senal/ruido no pierde el ruido que le sobra, lo CONVIERTE en ruido de
 * amplitud que ya no se puede quitar con ningun filtro posterior. Filtrar
 * I y Q antes de la raiz cuadrada mete en la deteccion solo el ruido que
 * cabe en RWM_IQ_HZ en vez de todo el del filtro de canal.
 *
 * No hace falta dividir por nada: lo que llega son SUMAS de bloque, y una
 * escala constante le da igual a un detector que decide por la razon entre
 * el pico y el suelo.
 */
void rwm_feed_iq(float i, float q)
{
    float di, dq, m, yi, yq;

    /* 1. EL GIRO POR MUESTRA: z por el conjugado de la anterior. */
    di = i * s_zi + q * s_zq;
    dq = q * s_zi - i * s_zq;
    s_zi = i; s_zq = q;
    s_ai += RWM_GIRO_A * (di - s_ai);
    s_aq += RWM_GIRO_A * (dq - s_aq);

    /*
     * 2. EL POLO, CENTRADO EN ESE GIRO. Y no se desgira la senal: se hace
     *    girar el ESTADO del polo, que sale mas barato y es lo mismo. Un
     *    paso bajo cuyo estado avanza multiplicado por el giro de la
     *    portadora es un paso banda centrado en ella, y asi no hace falta
     *    ningun fasor que vaya acumulando angulo -ni renormalizarlo, que es
     *    lo que pedia la primera version-.
     *
     *    El modulo del giro se normaliza a uno porque el del acumulador es
     *    POTENCIA: sin normalizar se metería en la ganancia del filtro y lo
     *    volvería inestable con senal fuerte.
     */
    m = s_ai * s_ai + s_aq * s_aq;
    if (m > 1.0e-30f) {
        float g  = 1.0f / sqrtf(m);
        float ri = s_ai * g;
        float rq = s_aq * g;

        yi = s_fi * ri - s_fq * rq;
        yq = s_fi * rq + s_fq * ri;
    } else {
        /* Sin portadora que seguir, el polo se queda en continua. */
        yi = s_fi; yq = s_fq;
    }

    /* 3. ESTRECHAR Y DETECTAR. */
    s_fi = yi + s_iq_a * (i - yi);
    s_fq = yq + s_iq_a * (q - yq);
    rwm_feed(sqrtf(s_fi * s_fi + s_fq * s_fq));
}
