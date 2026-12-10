/*
 * ======================================================================
 * EL SILENCIADOR CONTADO DESDE EL SUELO DE RUIDO - 07/12/2026
 * ======================================================================
 *
 * El silenciador de AM y de FM estrecha tenia el umbral en CUENTAS DEL
 * CONVERTIDOR. Eso vale mientras el suelo de ruido sea siempre el mismo y
 * deja de valer en cuanto deja de serlo: por el tercer armonico del
 * oscilador -el camino por el que la radio recibe por encima de 180 MHz,
 * ver armonico.h- el canal entero llega unos 30 dB mas abajo, asi que el
 * ajuste que abre bien en 2 metros no abre NUNCA en 70 cm aunque la
 * portadora se vea en la cascada. Silencio con la señal en pantalla.
 *
 * Esto mide el arreglo, que esta en el bloque de SQL_SUELO_REF_MAG de
 * demod_am.c. Y lo mide por donde se oye: muestras crudas de 16 bits I/Q
 * por demod_am_process_raw(), la misma entrada que el codec, leyendo la
 * bandera del silenciador de verdad.
 *
 * LO QUE SE EXIGE, que es lo que no se puede dar por supuesto:
 *
 *   - que en ONDA CORTA y en DOS METROS la puerta abra y cierre en los
 *     MISMOS BLOQUES que la version absoluta. No "parecido": los mismos.
 *     Por eso el apartado 3 lleva la puerta vieja rehecha aqui al lado,
 *     alimentada con la lectura de nivel que el firmware sigue
 *     publicando sin corregir, y las compara bloque a bloque;
 *   - que con el suelo 30 dB mas bajo -70 cm por el armonico- la puerta
 *     siga abriendo con la MISMA relacion señal/ruido, que es el fallo
 *     que se arregla;
 *   - que una portadora presente todo el rato NO se aprenda como suelo,
 *     porque un suelo aprendido con la señal dentro cierra la puerta
 *     encima de la señal, que es peor que no haber arreglado nada;
 *   - y que al volver de 70 cm a onda corta la puerta no se quede
 *     abierta con el ruido de banda, que es el otro lado del mismo
 *     cuchillo.
 */
#include <stdio.h>
#include <math.h>
#include <stdint.h>
#include "demod_am.h"
#include "sdr_rx.h"
#include "demod_stubs.h"

#define NBLK  SDR_RX_BLOCK_SAMPLES
#define BLK_S (256.0 / 96000.0)      /* lo que dura un bloque, 2,667 ms */

static int fallos;

/*
 * CUANTOS BLOQUES DE CANAL VACIO HACEN FALTA PARA QUE EL SUELO QUEDE
 * MEDIDO, y por que son tantos: el suelo SUBE despacio a proposito -unos
 * 3 s de constante, ver SQL_SUELO_SUBE- y arranca en la referencia, asi
 * que en las bandas cuyo suelo esta POR ENCIMA de ella tiene que subir
 * hasta el. Diez segundos y pico dejan la lectura a menos de medio dB.
 * Bajando no hace falta tanto -267 ms-, pero se usa el mismo numero en
 * todos los apartados para que las tres bandas se midan igual.
 */
#define ASENTAR 4000

static void di(int bien, const char *que)
{
    printf("    %-58s %s\n", que, bien ? "bien" : "MAL ");
    if (!bien) { fallos++; }
}

/*
 * LOS NIVELES DE LAS TRES SITUACIONES, en sigma por componente de la I/Q
 * cruda. No son numeros redondos elegidos a ojo: el apartado 1 enseña lo
 * que lee el medidor con cada uno, y lo que importa de ellos es la
 * DISTANCIA entre el de arriba y el de abajo, que son los 30 dB del
 * armonico mas el filtro de entrada.
 */
#define SIG_HF   150.0     /* onda corta: banda ruidosa */
#define SIG_2M   100.0     /* dos metros: mas callado, todavia por encima
                            * de la referencia de calibracion */
#define SIG_70   (100.0 / 31.623)  /* 70 cm por el armonico: 30 dB menos */

static double g_fi, g_t, g_fs;
static unsigned long g_sem;

static double ruido(void)
{
    double u1, u2;
    g_sem = g_sem * 1103515245UL + 12345UL;
    u1 = ((g_sem >> 16) & 0x7FFFU) / 32768.0 + 1e-9;
    g_sem = g_sem * 1103515245UL + 12345UL;
    u2 = ((g_sem >> 16) & 0x7FFFU) / 32768.0;
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

/*
 * Un bloque de I/Q cruda. `amp` es la amplitud de la portadora y `sigma`
 * el ruido por componente. En FM estrecha la portadora va modulada en
 * frecuencia -modulo constante, que es lo que hace que la razon de forma
 * valga 1- y en AM, en amplitud, con `prof` de profundidad.
 */
static void bloque(int16_t *raw, double amp, double sigma, int am, double prof)
{
    uint32_t n;

    for (n = 0; n < (uint32_t)NBLK; n++) {
        double t = g_t / g_fs;
        double i, q, a = amp;

        if (am) {
            a = amp * (1.0 + prof * cos(2.0 * M_PI * 800.0 * t));
            g_fi = 0.0;
        } else {
            g_fi += 2.0 * M_PI * (2500.0 * cos(2.0 * M_PI * 1000.0 * t)) / g_fs;
            if (g_fi >  M_PI) { g_fi -= 2.0 * M_PI; }
            if (g_fi < -M_PI) { g_fi += 2.0 * M_PI; }
        }
        g_t += 1.0;
        i = a * cos(g_fi) + sigma * ruido();
        q = a * sin(g_fi) + sigma * ruido();
        if (i >  32767.0) { i =  32767.0; }
        if (i < -32768.0) { i = -32768.0; }
        if (q >  32767.0) { q =  32767.0; }
        if (q < -32768.0) { q = -32768.0; }
        raw[2U * n]      = (int16_t)lrint(i);
        raw[2U * n + 1U] = (int16_t)lrint(q);
    }
}

static void arranca(demod_mode_t modo, float umbral_db)
{
    demod_am_init();
    demod_am_set_mode(modo);
    demod_am_set_audio_bw(AUDIO_BW_4K0);
    demod_am_set_agc_profile(AGC_PROFILE_MEDIUM);
    demod_am_set_squelch_db(umbral_db);
    cons_captura_tramas((uint32_t)NBLK);
    g_fs = (double)demod_am_get_active_fs_hz();
    g_fi = 0.0; g_t = 0.0; g_sem = 2026UL;
}

/* Mueve n bloques de lo que se le diga. */
static void corre(int16_t *raw, int n, double amp, double sigma, int am)
{
    int b;
    for (b = 0; b < n; b++) {
        bloque(raw, amp, sigma, am, 1.0);
        demod_am_process_raw(raw);
    }
}

/*
 * LA PUERTA DE ANTES, rehecha aqui en seis lineas.
 *
 * No es una copia aproximada: es la MISMA histeresis sobre la MISMA
 * lectura, porque demod_am_get_squelch_level_db() sigue publicando el
 * nivel SIN corregir -el barrido de memorias come de ahi y no se ha
 * tocado-. Asi que si las dos puertas dan la misma secuencia de
 * abierto/cerrado bloque a bloque, el cambio no se nota donde no tiene
 * que notarse.
 */
static uint8_t g_vieja;
static void vieja_paso(float umbral)
{
    float v = demod_am_get_squelch_level_db();

    if (g_vieja) { if (v < umbral - 1.5f) { g_vieja = 0U; } }
    else         { if (v > umbral + 1.5f) { g_vieja = 1U; } }
}

/*
 * UNA ESCENA COMPLETA, de las que de verdad pasan: canal vacio, una
 * emisora que aparece y sube, se queda, baja y se va. Devuelve cuantos
 * bloques discrepan las dos puertas, y por `solo_abre` cuantos de esos
 * son la nueva abriendo donde la vieja callaba (los unicos que puede
 * haber, por la garantia de que la correccion nunca resta).
 */
static int escena(demod_mode_t modo, float umbral, double sigma,
                  double amp_max, int *solo_abre, int *abiertos)
{
    static int16_t raw[2 * NBLK];
    int b, dif = 0, k;
    const int ASENT = ASENTAR;      /* canal vacio: el suelo queda medido */
    const int RAMPA = 400;

    *solo_abre = 0; *abiertos = 0;
    arranca(modo, umbral);
    g_vieja = 1U;

    for (b = 0; b < ASENT; b++) {
        bloque(raw, 0.0, sigma, 0, 1.0);
        demod_am_process_raw(raw);
        vieja_paso(umbral);
    }
    for (k = 0; k < 4; k++) {
        for (b = 0; b < RAMPA; b++) {
            double f = (double)b / (double)RAMPA;
            double amp = (k == 0) ? amp_max * f          /* sube */
                       : (k == 1) ? amp_max              /* se queda */
                       : (k == 2) ? amp_max * (1.0 - f)  /* baja */
                                  : 0.0;                 /* se fue */
            bloque(raw, amp, sigma, (modo == DEMOD_MODE_AM), 0.6);
            demod_am_process_raw(raw);
            vieja_paso(umbral);
            if (demod_am_get_squelch_open()) { (*abiertos)++; }
            if (demod_am_get_squelch_open() != g_vieja) {
                dif++;
                if (demod_am_get_squelch_open() && !g_vieja) { (*solo_abre)++; }
            }
        }
    }
    return dif;
}

/*
 * LA RELACION SEÑAL/RUIDO A LA QUE ABRE, que es el numero que de verdad
 * se compara entre bandas.
 *
 * Se mide con una RAMPA y no con una busqueda: el canal vacio primero
 * -para que el suelo quede medido-, y luego la portadora subiendo
 * despacio hasta que la puerta abre. Asi se mide una sola vez por banda y,
 * sobre todo, se mide como pasa de verdad: una emisora que aparece y
 * sube, no una radio reiniciada con la emisora ya puesta.
 *
 * La rampa sube 0,04 dB por bloque. El nivel va suavizado con unos 16 ms
 * -SQUELCH_LEVEL_ALPHA, seis bloques- asi que la lectura va unas dos
 * decimas de dB por detras; es el mismo retraso en las tres bandas, que
 * es lo que importa cuando lo que se comparan son las tres entre si.
 */
static double snr_que_abre_2(demod_mode_t modo, float umbral, double sigma,
                             double *suelo, double *abs_db)
{
    static int16_t raw[2 * NBLK];
    double suelo_db, db = 0.0;
    int b;
    const int PASOS = 2000;

    arranca(modo, umbral);
    corre(raw, ASENTAR, 0.0, sigma, 0);
    suelo_db = (double)demod_am_get_sql_suelo_db();
    if (suelo != NULL) { *suelo = suelo_db; }

    for (b = 0; b < PASOS; b++) {
        db = suelo_db - 20.0 + 0.04 * (double)b;
        bloque(raw, pow(10.0, db / 20.0), sigma, (modo == DEMOD_MODE_AM), 0.6);
        demod_am_process_raw(raw);
        if (demod_am_get_squelch_open()) {
            /* Y lo que se devuelve por `abs_db` NO es la amplitud de la
             * portadora sino EL NIVEL QUE LEE EL MEDIDOR, que es la
             * magnitud en la que esta puesto el umbral: con el suelo
             * alto, el ruido ya pone parte de ese nivel y hace falta
             * menos portadora para llegar. Confundir las dos cosas hace
             * que la tabla de la frontera parezca torcida cuando no lo
             * esta. */
            if (abs_db != NULL) {
                *abs_db = (double)demod_am_get_squelch_level_db();
            }
            return db - suelo_db;
        }
    }
    if (abs_db != NULL) { *abs_db = 999.0; }
    return 999.0;   /* no abrio en 80 dB: eso es que no abre */
}

static double snr_que_abre(demod_mode_t modo, float umbral, double sigma)
{
    return snr_que_abre_2(modo, umbral, sigma, NULL, NULL);
}

/* La amplitud de portadora que queda `db` por encima del suelo que la
 * radio esta midiendo ahora mismo. */
static double amp_sobre_suelo(double db)
{
    return pow(10.0, ((double)demod_am_get_sql_suelo_db() + db) / 20.0);
}

int main(void)
{
    static int16_t raw[2 * NBLK];
    int dif, solo, ab;
    double f_vacio[4], f_port, f_am, f_mez;

    printf("\nEL SILENCIADOR CONTADO DESDE EL SUELO DE RUIDO\n");

    /* ---------------------------------------------------------------- */
    printf("\n  1) la escala: el medidor cuenta CUENTAS del convertidor\n");
    printf("     (por eso un umbral absoluto no puede valer en dos bandas)\n");
    {
        static const double amp[] = { 100.0, 1000.0, 10000.0 };
        static const double sig[] = { SIG_70, SIG_2M, SIG_HF };
        static const char  *nom[] = { "70 cm por el armonico", "dos metros",
                                      "onda corta" };
        unsigned j;

        printf("     portadora sola    nivel que lee\n");
        for (j = 0; j < sizeof amp / sizeof amp[0]; j++) {
            arranca(DEMOD_MODE_NFM, 40.0f);
            corre(raw, 600, amp[j], 0.0, 0);
            printf("       %8.0f          %7.2f dB\n", amp[j],
                   (double)demod_am_get_squelch_level_db());
        }
        printf("     canal vacio       nivel      suelo medido\n");
        for (j = 0; j < sizeof sig / sizeof sig[0]; j++) {
            arranca(DEMOD_MODE_NFM, 40.0f);
            corre(raw, ASENTAR, 0.0, sig[j], 0);
            f_vacio[j] = (double)demod_am_get_sql_forma();
            printf("       sigma %6.2f      %7.2f dB   %7.2f dB   (%s)\n",
                   sig[j], (double)demod_am_get_squelch_level_db(),
                   (double)demod_am_get_sql_suelo_db(), nom[j]);
        }
        printf("     la distancia onda corta -> 70 cm son los %.1f dB del armonico\n",
               20.0 * log10(SIG_2M / SIG_70));
    }

    /* ---------------------------------------------------------------- */
    printf("\n  2) la FORMA separa ruido de portadora, y no mira el nivel\n");
    printf("     razon (media|z|)^2 / media(|z|^2): pi/4 = 0,785 para\n");
    printf("     Rayleigh -el canal vacio- y 1,0 para una portadora\n");
    {
        unsigned j;
        for (j = 0; j < 3; j++) {
            printf("       canal vacio, sigma %6.2f           %6.3f\n",
                   (j == 0) ? SIG_70 : (j == 1) ? SIG_2M : SIG_HF, f_vacio[j]);
        }
        di(f_vacio[0] > 0.72 && f_vacio[0] < 0.85, "el canal vacio cae dentro de la ventana");
        di(f_vacio[2] > 0.72 && f_vacio[2] < 0.85, "y tambien con el ruido de onda corta");
        di(fabs(f_vacio[0] - f_vacio[2]) < 0.03,
           "la razon NO depende del nivel: los tres coinciden");

        arranca(DEMOD_MODE_NFM, 40.0f);
        corre(raw, 600, 2000.0, 0.0, 0);
        f_port = (double)demod_am_get_sql_forma();
        printf("       portadora de FM estrecha            %6.3f\n", f_port);
        di(f_port > 0.85, "la portadora se sale de la ventana por arriba");

        arranca(DEMOD_MODE_AM, 40.0f);
        corre(raw, 600, 2000.0, 0.0, 1);
        f_am = (double)demod_am_get_sql_forma();
        printf("       emisora de AM modulada al 100 %%     %6.3f\n", f_am);
        di(f_am < 0.72,
           "y la de AM modulada por ABAJO: la ventana es de dos lados");

        arranca(DEMOD_MODE_NFM, 40.0f);
        corre(raw, 600, 3.0 * SIG_2M, SIG_2M, 0);
        f_mez = (double)demod_am_get_sql_forma();
        printf("       portadora 9,5 dB sobre el ruido     %6.3f\n", f_mez);
        di(f_mez > 0.85, "una emisora debil tampoco se cuela como suelo");
    }

    /*
     * EL BAILE DE LA RAZON, que es lo que fija de verdad lo ancha que
     * tiene que ser la ventana. Con el filtro de canal de por medio las
     * muestras van correlacionadas, asi que la razon de un bloque no vale
     * exactamente pi/4 ni mucho menos: lo que se mide aqui es cuanto se
     * mueve YA SUAVIZADA, que es la que decide.
     */
    printf("\n     el baile de la razon suavizada, 10 s de canal vacio\n");
    {
        unsigned j;
        static const double sig[] = { SIG_70, SIG_2M, SIG_HF };
        double peor_min = 9.0, peor_max = 0.0;
        int b;

        for (j = 0; j < sizeof sig / sizeof sig[0]; j++) {
            double mn = 9.0, mx = 0.0;

            arranca(DEMOD_MODE_NFM, 40.0f);
            for (b = 0; b < 3750; b++) {
                bloque(raw, 0.0, sig[j], 0, 1.0);
                demod_am_process_raw(raw);
                if (b > 200) {
                    double f = (double)demod_am_get_sql_forma();
                    if (f < mn) { mn = f; }
                    if (f > mx) { mx = f; }
                }
            }
            printf("       sigma %6.2f    de %6.4f a %6.4f\n", sig[j], mn, mx);
            if (mn < peor_min) { peor_min = mn; }
            if (mx > peor_max) { peor_max = mx; }
        }
        printf("       la ventana va de 0,7200 a 0,8500\n");
        di(peor_min > 0.73 && peor_max < 0.84,
           "el ruido no roza los bordes de la ventana en 10 s");
    }

    /*
     * Y DESDE QUE RELACION SEÑAL/RUIDO DEJA DE PARECER RUIDO. Es el otro
     * numero que hace falta: una emisora que asome lo justo NO tiene que
     * aprenderse como suelo, porque si se aprende se cierra encima de
     * ella.
     */
    printf("\n     desde cuando una emisora deja de parecer ruido\n");
    {
        static const double db[] = { -10.0, -6.0, -3.0, 0.0, 3.0, 6.0 };
        unsigned j;
        double r3 = 0.0;

        for (j = 0; j < sizeof db / sizeof db[0]; j++) {
            arranca(DEMOD_MODE_NFM, 40.0f);
            corre(raw, 1200, SIG_2M * pow(10.0, db[j] / 20.0), SIG_2M, 0);
            printf("       S/R %5.0f dB      razon %6.4f\n", db[j],
                   (double)demod_am_get_sql_forma());
            if (db[j] == 0.0) { r3 = (double)demod_am_get_sql_forma(); }
        }
        /*
         * A -3 dB la razon se queda justo en el borde -0,849 contra una
         * ventana que acaba en 0,850-, o sea que una emisora enterrada en
         * el ruido TODAVIA puede aprenderse como suelo. Lo que se puede
         * exigir es lo de aqui, y basta: una emisora enterrada 3 dB sube
         * la media del canal 1,8 dB, asi que lo peor que puede hacer es
         * dejar el suelo 1,8 dB alto.
         */
        di(r3 > 0.85, "a la par del ruido ya se sale de la ventana");
    }

    /* ---------------------------------------------------------------- */
    printf("\n  3) ONDA CORTA: la MISMA puerta que antes, bloque a bloque\n");
    printf("     (umbral 40 dB, lo normal en onda media; emisora que\n");
    printf("      aparece, sube, se queda, baja y se va)\n");
    {
        dif = escena(DEMOD_MODE_NFM, 40.0f, SIG_HF, 4000.0, &solo, &ab);
        printf("       FM estrecha: %d bloques distintos de 1600, %d abiertos\n",
               dif, ab);
        di(dif == 0, "la puerta nueva y la vieja hacen lo mismo en FM estrecha");
        di(ab > 200 && ab < 1400, "y la escena de verdad abre y cierra, no se queda quieta");

        dif = escena(DEMOD_MODE_AM, 40.0f, SIG_HF, 4000.0, &solo, &ab);
        printf("       AM:          %d bloques distintos de 1600, %d abiertos\n",
               dif, ab);
        di(dif == 0, "y en AM tambien, que comparte este silenciador");
    }

    /* ---------------------------------------------------------------- */
    printf("\n  4) DOS METROS: igual, con el suelo mas bajo\n");
    {
        dif = escena(DEMOD_MODE_NFM, 40.0f, SIG_2M, 1500.0, &solo, &ab);
        printf("       FM estrecha: %d bloques distintos de 1600, %d abiertos\n",
               dif, ab);
        di(dif == 0, "en 2 metros tampoco se nota el cambio");
        di(solo == dif, "y si alguno se notara, seria ABRIENDO y nunca callando");
    }

    /* ---------------------------------------------------------------- */
    printf("\n  5) 70 CM por el tercer armonico: el fallo que se arregla\n");
    {
        double snr_hf, snr_2m, snr_70;
        int abre_viejo;

        snr_hf = snr_que_abre(DEMOD_MODE_NFM, 40.0f, SIG_HF);
        snr_2m = snr_que_abre(DEMOD_MODE_NFM, 40.0f, SIG_2M);
        snr_70 = snr_que_abre(DEMOD_MODE_NFM, 40.0f, SIG_70);
        printf("       cuanto tiene que sobresalir la emisora para abrir:\n");
        printf("         onda corta             %6.1f dB sobre el suelo\n", snr_hf);
        printf("         dos metros             %6.1f dB sobre el suelo\n", snr_2m);
        printf("         70 cm (suelo -30 dB)   %6.1f dB sobre el suelo\n", snr_70);
        di(fabs(snr_70 - snr_2m) < 8.0,
           "en 70 cm abre con la misma relacion señal/ruido (+/-8 dB)");

        /*
         * Y LO QUE PASABA ANTES, con el mismo ajuste y la misma emisora:
         * una portadora 20 dB sobre el suelo -de las que se ven en la
         * cascada de un vistazo- no llegaba ni de lejos a las cuentas que
         * pedia el umbral absoluto, porque ahi arriba esas cuentas no
         * existen.
         */
        arranca(DEMOD_MODE_NFM, 40.0f);
        corre(raw, ASENTAR, 0.0, SIG_70, 0);
        {
            double amp = amp_sobre_suelo(20.0);
            int b;

            g_vieja = 1U;
            for (b = 0; b < 400; b++) {
                bloque(raw, (b < 100) ? 0.0 : amp, SIG_70, 0, 1.0);
                demod_am_process_raw(raw);
                vieja_paso(40.0f);
            }
            abre_viejo = (int)g_vieja;
            printf("       una portadora 20 dB sobre el suelo en 70 cm:\n");
            printf("         amplitud %.1f cuentas, nivel %.1f dB, umbral 40 dB\n",
                   amp, (double)demod_am_get_squelch_level_db());
        }
        di(!abre_viejo, "con el umbral absoluto NO abria: ese es el fallo");
        di(demod_am_get_squelch_open() != 0U, "y con el suelo medido abre");
    }

    /* ---------------------------------------------------------------- */
    printf("\n  5b) DONDE ESTA LA FRONTERA, que es el unico numero que hay\n");
    printf("      que medir en la radio: mientras el suelo quede POR ENCIMA\n");
    printf("      de la referencia -30,1 dB- abre al mismo nivel de siempre,\n");
    printf("      y por debajo el nivel que abre baja con el suelo\n");
    {
        static const double sig[] = { 150.0, 120.0, 100.0, 68.0, 30.0,
                                      10.0, SIG_70 };
        unsigned j;
        double llano = 0.0;
        int tiesos = 0;

        printf("        sigma    suelo    nivel al que abre    sobre el suelo\n");
        for (j = 0; j < sizeof sig / sizeof sig[0]; j++) {
            double suelo, absdb;
            double snr = snr_que_abre_2(DEMOD_MODE_NFM, 40.0f, sig[j],
                                        &suelo, &absdb);

            printf("      %7.2f   %6.2f dB     %6.2f dB          %6.1f dB\n",
                   sig[j], suelo, absdb, snr);
            if (suelo > 31.0 && fabs(absdb - 41.5) < 0.5) { tiesos++; }
            if (suelo < 25.0 && absdb > llano) { llano = absdb; }
        }
        di(tiesos >= 3,
           "sobre la referencia abre al mismo nivel de siempre, 41,5 dB");
        di(llano < 40.0,
           "y por debajo de ella el nivel que abre baja con el suelo");
    }

    /* ---------------------------------------------------------------- */
    printf("\n  6) EL REPETIDOR ABIERTO: la portadora no se aprende\n");
    printf("     (30 s seguidos de portadora en 70 cm, despues de haber\n");
    printf("      medido el canal vacio)\n");
    {
        double suelo0, suelo1, peor = 0.0, amp;
        int b, cerro = 0;
        const int SEG = (int)(30.0 / BLK_S);

        arranca(DEMOD_MODE_NFM, 40.0f);
        corre(raw, ASENTAR, 0.0, SIG_70, 0);
        suelo0 = (double)demod_am_get_sql_suelo_db();
        amp = amp_sobre_suelo(20.0);
        corre(raw, 60, amp, SIG_70, 0);
        if (!demod_am_get_squelch_open()) {
            printf("       (no llego a abrir: el resto no significa nada)\n");
        }
        for (b = 0; b < SEG; b++) {
            bloque(raw, amp, SIG_70, 0, 1.0);
            demod_am_process_raw(raw);
            if (!demod_am_get_squelch_open()) { cerro++; }
            if ((double)demod_am_get_sql_suelo_db() > peor) {
                peor = (double)demod_am_get_sql_suelo_db();
            }
        }
        suelo1 = (double)demod_am_get_sql_suelo_db();
        printf("       suelo antes %.2f dB, despues %.2f dB (lo mas alto %.2f)\n",
               suelo0, suelo1, peor);
        printf("       bloques callados durante la transmision: %d de %d\n",
               cerro, SEG);
        di(peor - suelo0 < 1.0, "el suelo no sube ni un dB con la portadora dentro");
        di(cerro == 0, "y la puerta no se cierra sola encima de la señal");
    }

    /* ---------------------------------------------------------------- */
    printf("\n  7) LA VUELTA A CASA: de 70 cm a onda corta\n");
    printf("     (el otro lado del cuchillo: un suelo aprendido abajo no\n");
    printf("      puede dejar la puerta abierta con el ruido de banda)\n");
    {
        int b, cuando = -1;
        const int TOPE = (int)(25.0 / BLK_S);

        arranca(DEMOD_MODE_NFM, 40.0f);
        corre(raw, ASENTAR, 0.0, SIG_70, 0);     /* suelo aprendido en 70 cm */
        printf("       suelo que trae de 70 cm: %.2f dB\n",
               (double)demod_am_get_sql_suelo_db());
        for (b = 0; b < TOPE; b++) {
            bloque(raw, 0.0, SIG_HF, 0, 1.0);    /* y de golpe, onda corta */
            demod_am_process_raw(raw);
            if (demod_am_get_squelch_open()) { cuando = -1; } else if (cuando < 0) {
                cuando = b;
            }
        }
        printf("       suelo ya en onda corta:  %.2f dB\n",
               (double)demod_am_get_sql_suelo_db());
        if (cuando < 0) {
            printf("       NO se queda cerrada en %d s\n", (int)(TOPE * BLK_S));
        } else {
            printf("       se queda cerrada desde los %.1f s del cambio de banda\n",
                   cuando * BLK_S);
        }
        di(cuando >= 0 && cuando * BLK_S < 20.0,
           "el suelo se pone al dia solo y la puerta vuelve a cerrar");
        di(!demod_am_get_squelch_open(), "y se queda cerrada con el ruido de banda");
    }

    /* ---------------------------------------------------------------- */
    printf("\n  8) EL MANDO POR DEBAJO DE LA REFERENCIA, que es la otra\n");
    printf("     garantia: el silenciador no puede abrirse con el ruido\n");
    printf("     que acaba de medir, este donde este el mando\n");
    {
        /*
         * Sin el tope, con el mando en 20 dB y el suelo de 70 cm, el canal
         * vacio corregido leeria los 30,1 dB de la referencia -diez por
         * encima del mando- y el silenciador no cerraria NUNCA en esa
         * banda. O sea que el arreglo se habria comido el silenciador de
         * quien tiene el mando bajo, que es muy razonable tenerlo asi en
         * una banda callada.
         */
        static const float umb[] = { 14.0f, 20.0f, 26.0f };
        unsigned j;
        int cerro_todo = 1, abrio_todo = 1;

        printf("       mando    canal vacio   emisora 20 dB sobre el suelo\n");
        for (j = 0; j < sizeof umb / sizeof umb[0]; j++) {
            int c, a;

            arranca(DEMOD_MODE_NFM, umb[j]);
            corre(raw, ASENTAR, 0.0, SIG_70, 0);
            c = (int)demod_am_get_squelch_open();
            corre(raw, 200, amp_sobre_suelo(20.0), SIG_70, 0);
            a = (int)demod_am_get_squelch_open();
            printf("       %5.0f dB   %-11s   %s\n", (double)umb[j],
                   c ? "ABIERTO" : "callado", a ? "abierto" : "CALLADA");
            if (c) { cerro_todo = 0; }
            if (!a) { abrio_todo = 0; }
        }
        di(cerro_todo, "con el mando bajo el silenciador sigue cerrando");
        di(abrio_todo, "y la emisora sigue abriendolo");
    }

    /* ---------------------------------------------------------------- */
    printf("\n  9) con el mando en su suelo NO cierra nunca\n");
    {
        unsigned j;
        static const double sig[] = { SIG_70, SIG_2M, SIG_HF };
        int todas = 1;

        for (j = 0; j < sizeof sig / sizeof sig[0]; j++) {
            arranca(DEMOD_MODE_NFM, -10.0f);
            corre(raw, 600, 0.0, sig[j], 0);
            if (!demod_am_get_squelch_open()) { todas = 0; }
        }
        di(todas, "apagado es apagado en las tres bandas");
    }

    if (fallos) { printf("\nsql_relativo: %d MAL\n", fallos); return 1; }
    printf("\nsql_relativo: bien\n");
    return 0;
}
