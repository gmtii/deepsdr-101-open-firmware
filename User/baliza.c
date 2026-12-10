#include "baliza.h"

/*
 * Ver baliza.h para el ciclo y para por que la cuenta es una division.
 * Aqui esta la tabla y poco mas.
 */

/*
 * LAS CINCO FRECUENCIAS, EN HERCIOS Y EN ESTE ORDEN. El orden no es de
 * adorno: el indice de esta tabla es el mismo `frec_idx` que entra en
 * baliza_en(), y el desfase del turno es justo ese indice. Cambiar el
 * orden de las filas cambiaria quien emite donde.
 */
static const uint32_t s_frec_hz[BALIZA_FRECS] = {
    14100000UL,
    18110000UL,
    21150000UL,
    24930000UL,
    28200000UL
};

/*
 * LAS DIECIOCHO, EN EL ORDEN DEL TURNO. El indice de la fila es el indice
 * de la baliza: la 0 es la que esta en 14 MHz al empezar el ciclo.
 *
 * El localizador va como cadena y no en grados a proposito: ver el
 * comentario de la cabecera. Seis caracteres, que es lo que publica la
 * lista.
 */
typedef struct {
    const char *call;
    texto_t     pais;
    const char *loc;
} baliza_t;

static const baliza_t s_tabla[BALIZA_N] = {
    { "4U1UN",  T("Naciones Unidas", "United Nations"), "FN30as" },
    { "VE8AT",  T("Canada",          "Canada"),         "CP38gh" },
    { "W6WX",   T("Estados Unidos",  "United States"),  "CM97bd" },
    { "KH6RS",  T("Hawai",           "Hawaii"),         "BL10ts" },
    { "ZL6B",   T("Nueva Zelanda",   "New Zealand"),    "RE78tw" },
    { "VK6RBP", T("Australia",       "Australia"),      "OF87av" },
    { "JA2IGY", T("Japon",           "Japan"),          "PM84jk" },
    { "RR9O",   T("Rusia",           "Russia"),         "NO14kx" },
    { "VR2B",   T("Hong Kong",       "Hong Kong"),      "OL72bg" },
    { "4S7B",   T("Sri Lanka",       "Sri Lanka"),      "MJ96wv" },
    { "ZS6DN",  T("Sudafrica",       "South Africa"),   "KG33xi" },
    { "5Z4B",   T("Kenia",           "Kenya"),          "KI88hr" },
    { "4X6TU",  T("Israel",          "Israel"),         "KM72jb" },
    { "OH2B",   T("Finlandia",       "Finland"),        "KP20eh" },
    { "CS3B",   T("Madeira",         "Madeira"),        "IM12jt" },
    { "LU4AA",  T("Argentina",       "Argentina"),      "GF05tj" },
    { "OA4B",   T("Peru",            "Peru"),           "FH17mw" },
    { "YV5B",   T("Venezuela",       "Venezuela"),      "FJ69cc" }
};

/*
 * Los segundos que han pasado desde que empezo el ciclo de tres minutos.
 * El resto de la division mete dentro cualquier `utc_seg`, incluido uno
 * absurdo, asi que lo que devuelve esta siempre en 0..179 y nadie de
 * abajo tiene que volver a comprobarlo.
 */
static uint32_t dentro_del_ciclo(uint32_t utc_seg)
{
    return utc_seg % (uint32_t)BALIZA_CICLO_S;
}

uint8_t baliza_ranura(uint32_t utc_seg)
{
    return (uint8_t)(dentro_del_ciclo(utc_seg) / (uint32_t)BALIZA_RANURA_S);
}

uint8_t baliza_en(uint8_t frec_idx, uint32_t utc_seg)
{
    uint8_t r = baliza_ranura(utc_seg);

    if (frec_idx >= (uint8_t)BALIZA_FRECS) { frec_idx = 0U; }

    /*
     * Es (ranura - frec_idx) modulo 18, sumando una vuelta antes de
     * restar para no bajar de cero: `r` y `frec_idx` son sin signo, y un
     * 0 - 1 ahi no da -1, da 65.535 o 4.294.967.295 segun lo que el
     * compilador haya promovido. El desfase nunca pasa de 4, asi que una
     * sola vuelta sobra.
     */
    return (uint8_t)(((uint16_t)r + (uint16_t)BALIZA_N - (uint16_t)frec_idx)
                     % (uint16_t)BALIZA_N);
}


uint8_t baliza_resto_seg(uint32_t utc_seg)
{
    return (uint8_t)((uint32_t)BALIZA_RANURA_S
                     - (utc_seg % (uint32_t)BALIZA_RANURA_S));
}

uint32_t baliza_frec_hz(uint8_t frec_idx)
{
    if (frec_idx >= (uint8_t)BALIZA_FRECS) { return 0UL; }
    return s_frec_hz[frec_idx];
}

const char *baliza_call(uint8_t i)
{
    if (i >= (uint8_t)BALIZA_N) { return 0; }
    return s_tabla[i].call;
}

const char *baliza_pais(uint8_t i)
{
    if (i >= (uint8_t)BALIZA_N) { return 0; }
    return s_tabla[i].pais[idioma()];
}

const char *baliza_loc(uint8_t i)
{
    if (i >= (uint8_t)BALIZA_N) { return 0; }
    return s_tabla[i].loc;
}
