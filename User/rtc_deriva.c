/*
 * La deriva del cristal del reloj. Ver rtc_deriva.h para QUE es y por que
 * esto no toca un solo registro del GD32.
 */
#include "rtc_deriva.h"

static int32_t  s_ppm_x100;     /* lo acumulado, centesimas de ppm */
static uint32_t s_ancla;        /* epoca del ultimo anclaje */
static uint8_t  s_hay;

/*
 * EL ERROR Y EL TIEMPO SE ACUMULAN ENTRE PUESTAS EN HORA, y eso es lo que
 * hace que esto funcione se use como se use.
 *
 * La primera version medía un solo intervalo y exigia que fuera largo. El
 * problema es que poner el reloj en hora BORRA el error, asi que quien
 * aplique RWM todos los dias nunca acumularia un intervalo largo y nunca
 * mediria nada: cuanto mas cuida su reloj, menos aprende la radio. Al
 * reves de lo que tiene que ser.
 *
 * Sumando el error de cada correccion Y el tiempo de cada intervalo, la
 * medida sale de TODO lo transcurrido aunque se haya corregido veinte
 * veces por el camino. Y mejora sola: el RTC se lee en segundos enteros,
 * asi que cada medida suelta trae hasta medio segundo de recorte, pero
 * ese recorte es tan pronto de mas como de menos y en la suma se va.
 */
static int32_t  s_sum_ms;
static uint32_t s_sum_s;

/*
 * Y UN INTERVALO NO PUEDE SER ETERNO. Si la radio pasa dos meses apagada
 * -o sin VDD, que en esta placa se lleva la hora por delante- el
 * siguiente anclaje traeria un intervalo enorme con un error que no tiene
 * nada que ver con la deriva. Se descarta ese tramo y se vuelve a anclar.
 */
#define RTC_DERIVA_MAX_S  (60UL * 86400UL)

static int32_t recorta(int32_t v, int32_t tope)
{
    if (v >  tope) { return  tope; }
    if (v < -tope) { return -tope; }
    return v;
}

void rtc_deriva_borra(void)
{
    s_ppm_x100 = 0;
    s_ancla = 0U;
    s_hay = 0U;
    s_sum_ms = 0;
    s_sum_s = 0U;
}

void rtc_deriva_pon_x100(int32_t ppm_x100)
{
    s_ppm_x100 = recorta(ppm_x100, RTC_DERIVA_REG_X100);
}

int32_t rtc_deriva_x100(void)       { return s_ppm_x100; }
uint8_t rtc_deriva_hay_ancla(void)  { return s_hay; }
uint32_t rtc_deriva_ancla_epoca(void) { return s_ancla; }
uint32_t rtc_deriva_sumado_s(void)  { return s_sum_s; }

/*
 * Segundos al dia. Un ppm es una millonesima, y un dia son 86.400
 * segundos, asi que un ppm son 0,0864 s/dia.
 *
 * En centesimas de las dos cosas: s_dia_x100 = ppm_x100 * 864 / 10000.
 * Con el tope de 48.000 el producto es 41 millones, asi que entra en
 * 32 bits de sobra y no hace falta nada mas ancho.
 */
int32_t rtc_deriva_sdia_x100(void)
{
    return (s_ppm_x100 * 864L) / 10000L;
}

rtc_deriva_r_t rtc_deriva_ancla(uint32_t epoca_s, int32_t error_ms)
{
    uint32_t pasado;
    int32_t  tasa;

    if (!s_hay) {
        s_hay = 1U;
        s_ancla = epoca_s;
        return RTC_DERIVA_PRIMERA;
    }

    /*
     * EL RELOJ NO VA HACIA ATRAS, PERO EL ANCLAJE SI PUEDE QUEDARSE EN EL
     * FUTURO: basta con que alguien pusiera la fecha mal y luego la
     * arreglara. Restar sin mirar daria un transcurrido enorme por el
     * desbordamiento y de ahi saldria una deriva de cero que parece buena.
     */
    if (epoca_s <= s_ancla) {
        s_ancla = epoca_s;
        return RTC_DERIVA_RARA;
    }

    pasado = epoca_s - s_ancla;
    s_ancla = epoca_s;

    if (pasado > RTC_DERIVA_MAX_S) { return RTC_DERIVA_RARA; }

    /*
     * ESTE TRAMO SUELTO, ¿ES CREIBLE? Se mira antes de sumarlo, porque un
     * solo disparate -alguien arreglando una hora mal puesta- envenenaria
     * la suma de semanas. La tasa de este tramo se calcula igual que la
     * final; lo unico que cambia es que aqui solo decide si entra.
     */
    tasa = (int32_t)(((int64_t)error_ms * 100000LL) / (int64_t)pasado);
    if (tasa > RTC_DERIVA_TOPE_X100 || tasa < -RTC_DERIVA_TOPE_X100) {
        return RTC_DERIVA_RARA;
    }

    s_sum_ms += error_ms;
    s_sum_s  += pasado;

    if (s_sum_s < RTC_DERIVA_MIN_S) { return RTC_DERIVA_PRONTO; }

    /*
     * LA CUENTA. s_sum_ms son los milisegundos que el reloj se ha
     * desviado en s_sum_s segundos, asi que
     *
     *     ppm = s_sum_ms / (s_sum_s * 1000) * 1.000.000
     *         = s_sum_ms * 1000 / s_sum_s
     *
     * y en centesimas de ppm, s_sum_ms * 100.000 / s_sum_s.
     *
     * El producto se hace en 64 bits A PROPOSITO: con un error acumulado
     * de treinta segundos -que es poco para alguien que lleva meses sin
     * poner el reloj- 30.000 * 100.000 son tres mil millones, y en 32 bits
     * con signo eso ya ha dado la vuelta. El desbordamiento daria una
     * deriva con el SIGNO CAMBIADO, o sea una calibracion que empeora el
     * reloj el doble de rapido. Son cuatro instrucciones mas, una vez cada
     * varios dias.
     */
    {
        int32_t medido = (int32_t)(((int64_t)s_sum_ms * 100000LL)
                                   / (int64_t)s_sum_s);

        s_sum_ms = 0;
        s_sum_s  = 0U;

        /*
         * SE SUMA, NO SE SUSTITUYE. Lo que se acaba de medir es lo que
         * sobra DESPUES de la correccion que ya estaba puesta: si el
         * periferico ya frenaba 20 ppm y el reloj aun adelanta 3, la
         * deriva de verdad son 23. Sustituir dejaria la calibracion
         * oscilando alrededor del valor bueno sin llegar nunca.
         */
        s_ppm_x100 = recorta(s_ppm_x100 + medido, RTC_DERIVA_REG_X100);
    }
    return RTC_DERIVA_OK;
}

/*
 * EL REGISTRO DE CALIBRACION FINA.
 *
 * El RTC cuenta 2^20 pulsos en la ventana de 32 segundos. CMSK dice
 * cuantos QUITA de esos -hasta 511- y el bit de mas añade 512. O sea que
 * el ajuste en partes por millon es
 *
 *     (512 * mas - cmsk) * 1.000.000 / 2^20
 *
 * y cada pulso vale 1.000.000 / 1.048.576 = 0,95367... ppm.
 *
 * Para ir de ppm a pulsos sin coma flotante se usa la fraccion EXACTA:
 * 1.048.576 / 100.000.000 se simplifica a 4.096 / 390.625. Con el tope de
 * 48.000 centesimas el producto son 196 millones, que entra en 32 bits.
 *
 * El signo: una deriva POSITIVA es un reloj que adelanta, asi que hay que
 * FRENARLO, o sea quitar pulsos.
 */
uint8_t rtc_deriva_registro(int32_t ppm_x100, uint16_t *cmsk, uint8_t *mas)
{
    int32_t pulsos;
    int32_t medio;

    if (cmsk == 0 || mas == 0) { return 0U; }
    if (ppm_x100 > RTC_DERIVA_REG_X100 || ppm_x100 < -RTC_DERIVA_REG_X100) {
        return 0U;
    }

    /* Redondeo al pulso mas cercano, con el medio paso en el signo que
     * toca: truncar siempre hacia cero dejaria un sesgo de medio pulso. */
    medio = (ppm_x100 >= 0) ? 195312L : -195312L;
    pulsos = ((ppm_x100 * 4096L) + medio) / 390625L;

    /* Adelanta -> quitar pulsos; atrasa -> añadir. */
    if (pulsos >= 0) {
        if (pulsos > 511L) { return 0U; }
        *mas = 0U;
        *cmsk = (uint16_t)pulsos;
    } else {
        int32_t sube = -pulsos;

        if (sube > 512L) { return 0U; }
        *mas = 1U;
        *cmsk = (uint16_t)(512L - sube);
    }
    return 1U;
}
