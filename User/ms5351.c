#include "ms5351.h"
#include "i2c_bitbang.h"
#include "rf_lpf.h"
#include "debug_uart.h"
#include "gd32f4xx.h" /* DWT/CoreDebug - low-band phase-alignment delay, see delay_us_dwt() */

/* Runtime crystal reference - see ms5351_get_xtal_hz()/
 * ms5351_set_xtal_hz()'s comment in ms5351.h for why this replaced
 * the old MS5351_XTAL_HZ #define. Every frac_divide() call below that
 * used to reference the macro now reads this instead. */
static uint32_t s_xtal_hz = MS5351_XTAL_HZ_DEFAULT;

uint32_t ms5351_get_xtal_hz(void)
{
    return s_xtal_hz;
}

/*
 * CON RANGO, Y AQUI - 30/09/2026.
 *
 * Esto se aplica desde settings_load() con lo que venga en CONFIG.CSV, y
 * CONFIG.CSV lo puede editar cualquiera desde el PC. Era el UNICO numero del
 * fichero que no pasaba ni por un recorte de quien lo llama.
 *
 * Lo que costaba: manual_atou32() para en el primer caracter que no es
 * digito, asi que "26.000.000" o "26 000 000" dan 26, y un valor vacio da 0.
 * Con 0, frac_divide() hace `fvco / s_xtal_hz` y `fvco % s_xtal_hz`: division
 * entera por cero. Con 26, la PLL queda programada con basura y la radio no
 * recibe en ninguna banda. Y NO SE SALE DESDE LA PANTALLA: la baldosa de
 * CAL PPM calcula el valor nuevo como `viejo * (1 - ppm/1e6)`, que con 0
 * sigue dando 0, y build_csv() vuelve a guardar el valor malo en cada
 * guardado. O sea que un dedo torpe en el PC dejaba la radio sorda para
 * siempre.
 *
 * La guarda va AQUI y no en settings.c: asi protege a todos los que llamen,
 * no solo al que se conocia. Fuera de rango se deja lo que hubiera - en el
 * arranque, MS5351_XTAL_HZ_DEFAULT-, que es lo mismo que hace el fichero
 * cuando no trae la clave.
 *
 * El rango: de 24 a 28 MHz. El cristal de esta placa son 26 y el de la
 * mayoria de los modulos Si5351/MS5351 son 25 o 27, asi que esto acepta
 * cualquiera de los tres con margen de sobra para su calibracion (una
 * correccion de 3 ppm son 78 Hz) y rechaza lo que no es un cristal.
 */
#define XTAL_MIN_HZ 24000000UL
#define XTAL_MAX_HZ 28000000UL

void ms5351_set_xtal_hz(uint32_t xtal_hz)
{
    if (xtal_hz < XTAL_MIN_HZ || xtal_hz > XTAL_MAX_HZ) {
        return;
    }
    s_xtal_hz = xtal_hz;
}

/*
 * Si5351/MS5351 register map, the subset we use:
 *
 *   3        Output Enable Control (1 = disabled, active-low mask)
 *   16..18   CLK0..CLK2 Control (PDN, INT, PLL source, invert, src, drive)
 *   26..33   MSNA - PLLA feedback Multisynth (P1/P2/P3)
 *   34..41   MSNB - PLLB feedback Multisynth (P1/P2/P3)
 *   42..49   MS0  - CLK0 output Multisynth   (P1/P2/P3 + R div)
 *   50..57   MS1  - CLK1 output Multisynth
 *   58..65   MS2  - CLK2 output Multisynth
 *   165      CLK0 initial phase offset (7 bits, units of 1/(4*fVCO))
 *   166      CLK1 initial phase offset
 *   177      PLL soft reset (0x20 = PLLA, 0x80 = PLLB, 0xA0 = both)
 *   183      Crystal load capacitance
 *
 * Multisynth encoding (both feedback and output, fractional a + b/c):
 *   P1 = 128*a + floor(128*b/c) - 512
 *   P2 = 128*b - c*floor(128*b/c)
 *   P3 = c
 * Integer value N is the special case b=0: P1 = 128*N - 512, P2 = 0,
 * P3 = 1. Register packing for a block starting at base register B:
 *   B+0 = P3[15:8]   B+1 = P3[7:0]
 *   B+2 = P1[17:16]  B+3 = P1[15:8]  B+4 = P1[7:0]
 *   B+5 = P3[19:16]<<4 | P2[19:16]
 *   B+6 = P2[15:8]   B+7 = P2[7:0]
 * (Output Multisynths additionally carry the R divider in B+2 bits
 * 6:4; we always use R = /1, so those bits stay 0.)
 */

#define REG_OE_CTRL      3U
#define REG_DIS_STATE   24U   /* el nivel de cada salida CUANDO ESTA APAGADA */
#define REG_CLK0_CTRL    16U
#define REG_CLK2_CTRL    18U
#define REG_MSNB_BASE    34U
#define REG_MS0_BASE     42U
#define REG_MS1_BASE     50U
#define REG_CLK0_PHASE   165U
#define REG_CLK1_PHASE   166U
#define REG_PLL_RESET    177U

#define PLL_RESET_B      0x80U
#define PLL_RESET_AB     0xA0U

/* CLK control value used by the capture for both quadrature outputs:
 * powered up, fractional allowed, source = PLLB, output = Multisynth,
 * 8mA drive. */
#define CLKCTRL_QUAD_PLLB 0x2FU

/* Fractional denominator used by the original firmware (20-bit max).
 * Verified: with this c, floor arithmetic reproduces the captured
 * PLLB registers for 90.800MHz bit-exactly. */
#define FRAC_C           0xFFFFFUL

/*
 * LA VENTANA DEL VCO, Y DE DONDE SALE CADA UNO DE LOS DOS NUMEROS.
 *
 * 07/10/2026. Pedido por el usuario.
 * Tiene razon, y esto estaba a punto de costar un cambio equivocado: se
 * propuso bajar el techo a 870 MHz porque la hoja del Si5351 dice 600 a
 * 900, y la tabla de zonas llevaba el VCO a ~907 en el borde de arriba
 * de cada una. Argumento muerto: la captura de la radio de referencia
 * corre PLLB a 908 MHz EN ESTA MISMA PLACA y con un par en cuadratura
 * (CLK0/CLK1 por registro de fase), asi que 908 esta MEDIDO aqui y la
 * hoja de otra pieza no manda sobre una medida propia.
 *
 * El techo, entonces, no es de la hoja: es el punto mas alto que se ha
 * visto funcionar en este chip. Y el suelo de 600 MHz SI es de la hoja y
 * NO esta medido: nadie ha comprobado que este clon no aguante por
 * debajo. Se deja donde esta porque no hay dato, no porque lo haya.
 */
#define VCO_MIN_HZ       600000000UL
#define VCO_MAX_HZ       908000000UL

/* Phase-offset register is 7 bits, so the (even) divider it must hold
 * is capped here. */
#define DIV_MAX          126U
#define DIV_MIN          4U

/*
 * ======================================================================
 * EL CENTINELA GUARDA EL DIVISOR *Y* EL ARMONICO - 07/12/2026.
 * ======================================================================
 *
 * Esto existe para no reescribir las fases -y con ellas el reinicio de la
 * PLL, que suena como un chasquido- en cada clic del dial, que es lo que
 * de verdad hace que sintonizar sea comodo. Guardaba solo el divisor.
 *
 * Y CON EL ARMONICO ESO SE QUEDO CORTO, de la forma mas silenciosa
 * posible: de 2 metros a 70 cm el divisor es EL MISMO. Con el oscilador
 * en 145 MHz y en 146,4 MHz, VCO_MAX_HZ / freq da 6 en los dos casos, asi
 * que al cruzar los 180 MHz del dial esta comparacion decia "no ha
 * cambiado nada" y las fases NO SE REESCRIBIAN NUNCA. La radio cambiaba
 * de banda y se quedaba con la cuadratura de la otra: justo el fallo que
 * este fichero tiene que arreglar, sin avisar y solo en el cruce.
 *
 * Asi que lo que se guarda es una CLAVE con las dos cosas dentro, y no
 * dos variables sueltas: con dos, la que se queda sin invalidar cuando
 * alguien añada un tercer sitio que invalide -hoy hay dos,
 * ms5351_lo_disable() y el cruce con el camino de baja- es siempre la
 * nueva. Con una, invalidar es poner esta a cero y no hay nada que
 * olvidar. El divisor no pasa de DIV_MAX (126), asi que el bit 8 esta
 * libre.
 *
 * 0 = no se ha sintonizado nunca -> la primera sintonia reinicia la PLL.
 */
#define DIV_CLAVE(div, arm) ((uint32_t)(div) | ((arm) ? 0x100UL : 0UL))

static uint32_t s_last_div = 0;

/*
 * Recibiendo por el tercer armonico, los dos registros de fase van
 * CAMBIADOS. El porque entero -y por que esto es un ajuste aparte y no un
 * centro de radiofrecuencia- esta delante de ms5351_armonico() en
 * ms5351.h.
 *
 * No es volatil ni hace falta: lo escribe el bucle principal, en la misma
 * funcion que mueve el dial, y lo lee ms5351_set_lo_freq() unas lineas
 * despues, desde ese mismo bucle.
 */
static uint8_t s_arm;

void ms5351_armonico(uint8_t on)
{
    /*
     * NO SE INVALIDA NADA AQUI, y es a proposito: el estado viaja DENTRO
     * de s_last_div (ver DIV_CLAVE), asi que la siguiente sintonia ya ve
     * una clave distinta y rehace las fases sola. Poner ademas el
     * centinela a cero aqui seria una segunda forma de decir lo mismo, y
     * dos formas de decir lo mismo es como se empiezan a contradecir.
     *
     * Y NO TOCA EL CAMINO DE BAJA FRECUENCIA porque no puede llegarle: la
     * zona del armonico empieza en 180 MHz de dial, o sea 60 MHz de
     * oscilador, y ese camino es el de por debajo de 4,8 MHz.
     */
    s_arm = on ? 1U : 0U;
}

/* ---- low-level helpers ------------------------------------------- */

static uint8_t wr_buf(const uint8_t *buf, uint8_t len, const char *what)
{
    if (!i2c_write(MS5351_ADDR, buf, len)) {
        debug_print("ms5351: NACK writing ");
        debug_print(what);
        debug_print("\n");
        return 0;
    }
    return 1;
}

static uint8_t wr_reg(uint8_t reg, uint8_t val, const char *what)
{
    uint8_t buf[2];
    buf[0] = reg;
    buf[1] = val;
    return wr_buf(buf, 2, what);
}

/* Write one Multisynth P1/P2/P3 block at base register `base`. */
static uint8_t wr_ms(uint8_t base, uint32_t p1, uint32_t p2, uint32_t p3,
                     const char *what)
{
    uint8_t buf[9];
    buf[0] = base;
    buf[1] = (uint8_t)((p3 >> 8) & 0xFFU);
    buf[2] = (uint8_t)(p3 & 0xFFU);
    buf[3] = (uint8_t)((p1 >> 16) & 0x03U);
    buf[4] = (uint8_t)((p1 >> 8) & 0xFFU);
    buf[5] = (uint8_t)(p1 & 0xFFU);
    buf[6] = (uint8_t)(((p3 >> 12) & 0xF0U) | ((p2 >> 16) & 0x0FU));
    buf[7] = (uint8_t)((p2 >> 8) & 0xFFU);
    buf[8] = (uint8_t)(p2 & 0xFFU);
    return wr_buf(buf, 9, what);
}

/* ---- captured startup block --------------------------------------- */

uint8_t ms5351_init(void)
{
    uint8_t ok = 1;

    debug_print("\nms5351: base init (byte-exact replay of captured startup)\n");

    /* 1. All outputs disabled while we reconfigure. */
    ok &= wr_reg(REG_OE_CTRL, 0xFF, "reg3 OE=all off");

    /* 2. CLK0..CLK2 powered down (captured single burst 16,17,18). */
    {
        static const uint8_t pdn[4] = { REG_CLK0_CTRL, 0x80, 0x80, 0x80 };
        ok &= wr_buf(pdn, 4, "regs16-18 CLK0-2 power down");
    }

    /* 3. Crystal load capacitance = 8pF (captured 0x80). */
    ok &= wr_reg(183U, 0x80, "reg183 XTAL load 8pF");

    /* 4. PLLA = x32 integer -> 26MHz * 32 = 832MHz. P1 = 128*32-512
     *    = 3584, P2 = 0, P3 = 1. Fixed forever; only CLK2 uses it. */
    ok &= wr_ms(26U, 3584UL, 0UL, 1UL, "MSNA PLLA x32 (832MHz)");

    /* 5. Reset both PLLs (captured 0xA0). */
    ok &= wr_reg(REG_PLL_RESET, PLL_RESET_AB, "reg177 PLL reset A+B");

    /* 6. MS2 = /104 -> 832/104 = 8.000MHz on CLK2. P1 = 128*104-512
     *    = 12800, integer. */
    ok &= wr_ms(58U, 12800UL, 0UL, 1UL, "MS2 /104 (8MHz)");

    /* 7. CLK2 control = 0xCC: integer mode, PLLA, Multisynth source,
     *    2mA - and PDN bit SET. The original firmware leaves this
     *    output fully configured but off; replicated verbatim. */
    ok &= wr_reg(REG_CLK2_CTRL, 0xCC, "reg18 CLK2 cfg (powered down)");

    /* 8. Enable CLK0+CLK1 outputs only (0xFC: bits 0,1 low). They are
     *    still powered down at the CLK-control level until the first
     *    tune, so nothing toggles yet. */
    ok &= wr_reg(REG_OE_CTRL, 0xFC, "reg3 OE=CLK0|CLK1");

    s_last_div = 0; /* next tune must latch phases with a PLL reset */

    debug_print_dec("ms5351: base init done, all ACKed", ok);
    return ok;
}

/* ---- captured tune block (LO = 90.800MHz quadrature) --------------- */

uint8_t ms5351_tune_captured(void)
{
    uint8_t ok = 1;

    debug_print("ms5351: captured tune replay - LO 90.800MHz quadrature\n");

    /* PLLB = 26MHz * (34 + 967915/1048575) = 908.000MHz.
     * Captured bytes: FF FF 00 0F 76 F2 75 F6. */
    ok &= wr_ms(REG_MSNB_BASE, 3958UL, 161270UL, FRAC_C, "MSNB PLLB 908MHz");

    /* MS0 = /10 integer (P1=768), CLK0 up from PLLB, phase = 10 (90deg). */
    ok &= wr_ms(REG_MS0_BASE, 768UL, 0UL, 1UL, "MS0 /10");
    ok &= wr_reg(REG_CLK0_CTRL, CLKCTRL_QUAD_PLLB, "reg16 CLK0 on/PLLB");
    ok &= wr_reg(REG_CLK0_PHASE, 10U, "reg165 CLK0 phase=10");

    /* MS1 = /10 integer, CLK1 up from PLLB, phase = 0. */
    ok &= wr_ms(REG_MS1_BASE, 768UL, 0UL, 1UL, "MS1 /10");
    ok &= wr_reg(REG_CLK0_CTRL + 1U, CLKCTRL_QUAD_PLLB, "reg17 CLK1 on/PLLB");
    ok &= wr_reg(REG_CLK1_PHASE, 0U, "reg166 CLK1 phase=0");

    /* PLLB soft reset latches the new phase relationship. */
    ok &= wr_reg(REG_PLL_RESET, PLL_RESET_B, "reg177 PLLB reset");

    /* Es una reproduccion byte a byte de una captura del fundamental, asi
     * que la clave se apunta con el armonico apagado: si estuviera puesto,
     * la siguiente sintonia vera una clave distinta y rehara las fases,
     * que es justo lo que hace falta. */
    s_last_div = DIV_CLAVE(10U, 0U);

    /* Keep the front-end low-pass bank tracking the LO. */
    rf_lpf_select(MS5351_CAPTURED_LO_HZ);

    debug_print_dec("ms5351: captured tune done, all ACKed", ok);
    return ok;
}

/* ---- low-band quadrature (below the phase-offset register floor) -- */

/*
 * PORTED 31/07/2026 from a well-known, widely-used SI5351 driver
 * (JF3HZB / T.UEBO, "Get IQ local signal down to 100kHz" - the
 * project owner supplied it as a reference: VFOsys2_23.ino /
 * si5351.cpp/.h) - NOT a byte-exact capture of THIS board like the
 * rest of this file. It's a trusted, community-vetted technique
 * (used in several published SDR designs) ported to our 26MHz
 * crystal and PLLB allocation (the reference uses a 25MHz crystal and
 * PLLA for its quadrature pair - functionally symmetric substitutions,
 * not a design change).
 *
 * WHY THE REGISTER-OFFSET TRICK (above, ms5351_set_lo_freq's main
 * path) CAN'T GO THIS LOW: it needs fVCO = freq * div >= VCO_MIN_HZ
 * with div an EVEN INTEGER the 7-bit CLKx_PHOFF register can hold
 * (<=126) - below ~4.8MHz even div=126 can't push fVCO up to
 * VCO_MIN_HZ. This low-band technique sidesteps that ceiling entirely
 * by using a genuinely FRACTIONAL output divider (not just an integer
 * with phase-offset registers) and establishing the 90-degree
 * relationship a completely different way:
 *
 *   1. Pick fVCO = freq * MULT, where MULT (300/600/1800, by zone -
 *      see LOWF_ZONE_*) is chosen so fVCO stays in a workable range
 *      across a wide swath of frequency without needing to touch the
 *      output divider ratio again until the zone changes.
 *   2. Set MS0 AND MS1 to the IDENTICAL divider for (freq - df) - a
 *      few Hz below the real target (LOWF_PHASE_DF_HZ) - then reset
 *      PLLB. Both channels start out perfectly IN PHASE (0 degrees
 *      apart), running slightly slow.
 *   3. Immediately retune MS0 (CLK0 only) up to the CORRECT divider
 *      for the real freq - CLK0 jumps to the right frequency, CLK1
 *      keeps running df Hz slow.
 *   4. Wait exactly LOWF_PHASE_SHIFT_US - during this window CLK1
 *      keeps falling behind CLK0 at a rate of df cycles/second. The
 *      wait time is chosen so the accumulated lag comes out to EXACTLY
 *      90 degrees: phase_lag = 2*pi*df*t, solved for t at phase_lag=
 *      pi/2 (90 degrees) gives t = 1/(4*df) - note the pi cancels
 *      completely, so this works out to a clean constant (62500us for
 *      df=4Hz) that DOESN'T depend on the target frequency at all.
 *   5. Retune MS1 (CLK1) up to the same correct divider CLK0 already
 *      has. CLK1 jumps to the right frequency too, but by now carries
 *      exactly 90 degrees of lag relative to CLK0 - and since both
 *      channels share the IDENTICAL, unchanging divider ratio from
 *      here on, that 90-degree relationship survives any further
 *      retuning THAT ONLY MOVES PLLB'S FEEDBACK (fVCO) - which is
 *      exactly what normal tuning within a zone does (see the "always"
 *      block below, and why steps 1-5 only run when the ZONE changes,
 *      not on every retune).
 *
 *   *** 01/09/2026: steps 3+5 SWAPPED to CLK1-leads, THEN SWAPPED BACK
 *   to CLK0-leads later the same day *** - briefly changed to speeding
 *   up CLK1/MS1 first (based on re-decoding the Si5351/MS5351 CLKx_
 *   PHOFF register as a time DELAY, which would make CLK1 lead in the
 *   high-band path instead of CLK0 as originally assumed) - but that
 *   exact deduction was later found backwards for lo_gen_gd32.c's own
 *   PA6/PA7 quadrature generator (below 300kHz), confirmed by the
 *   project owner with a real external signal generator: CLK0 needed
 *   to lead there after all. Since both swaps came from the identical
 *   reasoning, this one was reverted too - back to ITS original
 *   convention (CLK0 leads, as written below: MS0/CLK0 sped up first
 *   in step 3, MS1/CLK1 catches up in step 5). NOT yet independently
 *   re-confirmed with a generator on this specific low-band path -
 *   see ms5351_set_lo_freq_lowband()'s own step-3 comment for the
 *   fuller caveat.
 *
 * PLL FEEDBACK MULTIPLIER: the SI5351 datasheet's nominal range for
 * the PLL feedback multiplier (fVCO/fXTAL) is roughly 15-90. At our
 * 26MHz crystal, every one of the zones below keeps this between
 * ~23 and ~35 across its own range - comfortably nominal, verified
 * numerically for all zones (see LOWF_ZONE_01_HZ..LOWF_ZONE_07_HZ's
 * own derivation history). This used to be a real WARNING here - the
 * OLD 3-zone table (mult=300/600/1800) let the multiplier dip as low
 * as ~6.9 at LOWF_FLOOR_HZ, and - more seriously, found by the project
 * owner via real hardware testing 01/09/2026 - let fVCO itself run
 * completely outside this MS5351 clone's actual VCO range (600-
 * 908MHz, see VCO_MIN_HZ/VCO_MAX_HZ) for large stretches of the
 * claimed zone ranges (e.g. zone A's own mult=300 only kept fVCO in
 * range for roughly 2.0-3.02MHz, NOT the whole 1.5MHz-4.8MHz it
 * claimed to cover) - with NO bounds checking anywhere catching this,
 * so the PLL just got fed a bogus fVCO and produced no usable output.
 * Symptom on real hardware: a generator tone at 4.5MHz (squarely in
 * the old zone A's broken range) showed no signal at all, while
 * nearby 2MHz (in zone A's own narrow actually-valid slice) worked
 * fine. Rederived from scratch as a tiling of zones, each with its OWN
 * multiplier chosen so fVCO stays in [VCO_MIN_HZ, VCO_MAX_HZ] across
 * that zone's entire range, tiling LOWF_FLOOR_HZ..LOWF_HANDOFF_HZ
 * (300kHz-4,8MHz, el cruce con lo_gen_gd32.c) with no gaps.
 *
 * BLOCKING DELAY: LOWF_PHASE_SHIFT_US blocks the whole system - main
 * loop, touch, encoder polling, everything - since this driver has no
 * interrupt-driven timing. This ONLY happens when crossing a zone
 * boundary, not on every retune within a zone - tuning around inside
 * one zone is exactly as responsive as the existing high-band path.
 *
 * EL 27/09/2026 PASARON A 6,25 ms, Y EL 06/10/2026 HAN VUELTO A 62,5.
 * Acortar la espera pedia subir la df diez veces, y eso multiplicaba por
 * diez el error de fase de la maniobra: veinte decibelios menos de
 * rechazo de imagen por debajo de 4,8 MHz, visto en antena por quien
 * abrio la incidencia 32. El porque entero esta en el comentario de
 * LOWF_PHASE_DF_HZ.
 */
/*
 * LA TABLA, REDERIVADA EL 06/10/2026 DESDE EL CRUCE Y NO DESDE 100 kHz.
 *
 * La anterior tenia DIEZ zonas y empezaba en 100 kHz. Cuatro de ellas
 * pedian un divisor de salida mayor que el 2048 del multisynth -7839,
 * 5180, 3423 y 2262- y wr_ms(), que escribe P1 enmascarado a 18 bits, se
 * comia los bits de arriba EN SILENCIO. De 300 a 401 kHz la radio no
 * sintonizaba lo que ponia en pantalla.
 *
 * El arreglo que parecia hacer falta era portar el DIVISOR R (1..128),
 * que el metodo original usa para bajar a 100 kHz y que aqui no se porto.
 * No hace falta: el problema entero era de donde se derivaba la tabla.
 * Por debajo de LO_GEN_CROSSOVER_HZ (300 kHz) este chip NO SE USA -manda
 * lo_gen_gd32.c, ver su cabecera-, asi que las tres primeras zonas eran
 * codigo muerto y su unico efecto era empujar a la cuarta a un divisor
 * imposible.
 *
 * Rederivada desde 300 kHz salen SIETE zonas y TODAS caben:
 *
 *     zona    desde      hasta    divisor   fVCO abajo/arriba       P1
 *      1     300.000    454.000     2000     600,0 / 908,0 MHz    255488
 *      2     454.000    686.838     1322     600,2 / 908,0 MHz    168704
 *      3     686.838  1.038.901      874     600,3 / 908,0 MHz    111360
 *      4   1.038.901  1.570.934      578     600,5 / 908,0 MHz     73472
 *      5   1.570.934  2.376.963      382     600,1 / 908,0 MHz     48384
 *      6   2.376.963  3.588.932      253     601,4 / 908,0 MHz     31872
 *      7   3.588.932  4.800.000      168     602,9 / 806,4 MHz     20992
 *
 * Divisor mayor 2000 contra un tope de 2048; P1 mayor 255.488 contra
 * 262.143; realimentacion del PLL entre 23,1 y 34,9, de lleno en el
 * nominal; y sin huecos, cada zona empieza donde acaba la anterior.
 *
 * EL ANCHO DE CADA ZONA NO ES UNA ELECCION: lo fija el VCO. Una zona
 * cubre como mucho 908/600 = 1,5133 en frecuencia, porque por encima de
 * eso el fVCO se sale por un extremo o por el otro. Por eso siete zonas y
 * no menos, y por eso las zonas nuevas son EXACTAMENTE igual de anchas
 * que las viejas: lo que cambia es donde caen las fronteras, no cuanto se
 * arrastra un enganche dentro de una. Si la prueba de "Cuadratura I/Q"
 * dice que el enganche se pierde al moverse el LO, la mitigacion es
 * partir las zonas en mas trozos -lo que cuesta una maniobra de 62,5 ms
 * mas a menudo-, y eso es otro cambio.
 *
 * Los asertos de debajo son la red que no habia: antes nada comprobaba
 * que un multiplicador cupiera en el multisynth, y por eso cuatro de diez
 * no cabian. Ahora el que meta un numero que no cabe no compila.
 */
#define LOWF_ZONE_01_HZ    300000UL /* = LO_GEN_CROSSOVER_HZ; ver LOWF_FLOOR_HZ */
#define LOWF_ZONE_02_HZ    454000UL
#define LOWF_ZONE_03_HZ    686838UL
#define LOWF_ZONE_04_HZ   1038901UL
#define LOWF_ZONE_05_HZ   1570934UL
#define LOWF_ZONE_06_HZ   2376963UL
#define LOWF_ZONE_07_HZ   3588932UL /* hasta LOWF_HANDOFF_HZ (4,8 MHz) */
#define LOWF_FLOOR_HZ      300000UL /* por debajo se niega: ahi manda
                                      * lo_gen_gd32.c, no este chip */
_Static_assert(LOWF_FLOOR_HZ == MS5351_LOWBAND_FLOOR_HZ,
               "el suelo publicado en ms5351.h y el de aqui se han separado");
#define LOWF_ZONE_01_MULT     2000UL
#define LOWF_ZONE_02_MULT     1322UL
#define LOWF_ZONE_03_MULT      874UL
#define LOWF_ZONE_04_MULT      578UL
#define LOWF_ZONE_05_MULT      382UL
/*
 * ======================================================================
 * *** LA ZONA 6 ES LA UNICA CON MULTIPLICADOR IMPAR, Y ESO TIENE PRECIO.
 * Anotado el 27/10/2026, revision a fondo de espejos y armonicos. ***
 * ======================================================================
 *
 * En banda baja el divisor de salida que se escribe ES este multiplicador
 * (frac_divide con fvco = freq*mult da a = mult, b = 0). El multisynth
 * solo garantiza el 50 % de ciclo de trabajo con divisores enteros PARES;
 * con N impar la relacion queda (N+1)/(2N), aqui 50,1976 %.
 *
 * Y un ciclo desviado es exactamente lo que crea ARMONICOS PARES, que una
 * cuadrada perfecta no tiene. Con 50,1976 % el 2.o armonico sale a -44,1
 * dBc; las otras seis zonas lo tienen NULO.
 *
 *     zona  LO (MHz)        mult   paridad  ciclo      2.o     2*LO (MHz)
 *       1   0,300-0,454     2000   par      50,0000 %  nulo    0,600-0,908
 *       2   0,454-0,687     1322   par      50,0000 %  nulo    0,908-1,374
 *       3   0,687-1,039      874   par      50,0000 %  nulo    1,374-2,078
 *       4   1,039-1,571      578   par      50,0000 %  nulo    2,078-3,142
 *       5   1,571-2,377      382   par      50,0000 %  nulo    3,142-4,754
 *       6   2,377-3,589      253   IMPAR    50,1976 %  -44 dB  4,754-7,178
 *       7   3,589-4,800      178   par      50,0000 %  nulo    7,178-9,600
 *
 * DONDE SE OYE: el 2*LO de la zona 6 cae en 4,754-7,178 MHz, o sea los
 * tropicales, el 49 m, el 41 m y los 40 METROS. Y el dial de 80 metros
 * -3,5 MHz, oscilador 3,476- esta DENTRO de la zona 6: la banda que mas
 * falta hace que rechace 40 m es justo la del unico divisor impar.
 *
 * POR QUE NO SE CAMBIA AQUI. No se puede con esta tabla: las zonas estan
 * empaquetadas a la relacion exacta del VCO (908/600 = 1,5133), asi que en
 * cada zona solo CABE un multiplicador entero. Para la 6, 600e6/2.376.963
 * pide >= 253 y 908e6/3.589.xxx pide <= 253: es 253 o no hay zona. Ponerle
 * 252 obliga a subir la frontera con la zona 5, y entonces la 5 se sale
 * del techo del VCO. Arreglarlo de verdad es rehacer la tabla de zonas
 * entera, y eso se prueba con la radio delante, no a ciegas.
 *
 * Y HAY UNA PREMISA SIN MEDIR: que este clon se comporte como el original
 * con divisor impar es lo que dice la hoja de Silicon Labs, no algo
 * comprobado en esta placa. Se comprueba escuchando: con el dial en 80
 * metros, un fantasma de 40 metros que se mueva al DOBLE de rapido que el
 * mando lo confirma.
 *
 * (La red de asertos de abajo, LOWF_CHK, comprueba el tope del multisynth,
 * los 18 bits de P1 y el fVCO en los dos extremos. NO comprueba la
 * paridad, y es el unico criterio de la tabla que falta; no se añade el
 * aserto porque hoy no compilaria.)
 */
#define LOWF_ZONE_06_MULT      253UL
#define LOWF_ZONE_07_MULT      178UL   /* medido, ver el barrido de abajo */

/*
 * Y EL DE LA ZONA 7 SE MUEVE EN CALIENTE. SOLO EL DE LA ZONA 7.
 *
 * POR QUE HABIA UN 168. Porque era el MINIMO que cabia y se cogio sin mirar
 * nada mas: el criterio con el que se hizo la tabla es que el fVCO quepa en
 * [600, 908] MHz y que el divisor quepa en el multisynth. LA SENSIBILIDAD
 * NUNCA FUE UN CRITERIO. Quien se lo encuentra lo adivina solo, y acierta.
 *
 * LO QUE FALTABA ERA LA MEDIDA, Y EL 19/10/2026 YA ESTA. La hace
 * deepsdr-ui/sim/lo5351.c, que pasa este fichero por un I2C de mentira y
 * deshace la cuenta de los registros. Los 22 valores que caben:
 *
 *     mult   fVCO ini  fVCO fin   marg-   marg+    angulo   espejo
 *     168      602,9M    806,4M    2,9M  101,6M   89,845   57,4 dB
 *     172      617,3M    825,6M   17,3M   82,4M   89,994   86,2 dB
 *     178      638,8M    854,4M   38,8M   53,6M   89,989   80,6 dB
 *     184      660,4M    883,2M   60,4M   24,8M   89,985   77,5 dB
 *     189      678,3M    907,2M   78,3M    0,8M   89,641   50,1 dB
 *
 * (la tabla entera la imprime el banco; aqui van los cinco que deciden)
 *
 * El angulo da vueltas de cuatro en cuatro porque el divisor de la maniobra
 * es fraccionario y cae mejor o peor en el escalon: no es ruido, sale igual
 * cada vez.
 *
 * Y LO QUE DICE. La zona 7 era LA UNICA DE LAS SIETE que no llega al techo
 * del VCO: las otras seis barren los 600-908 MHz enteros y esta se quedaba
 * cien megahercios por debajo, pegada al suelo. Por eso el aviso tiene
 * exactamente la forma de una zona.
 *
 * El 189 observado NO es la respuesta: cambia un extremo por el otro -deja
 * 0,8 MHz hasta el techo- y ademas da el PEOR angulo de la tabla.
 *
 * EL CRITERIO, que esta vez si esta escrito: que el fVCO quede a mas de 20
 * MHz de LOS DOS topes del VCO -para que la zona no viva pegada a ninguno
 * de los dos, que es lo que le pasaba- y, entre los que lo cumplen, el de
 * mejor angulo. Sale el 178, que ademas es el centro geometrico de la zona:
 * 38,8 MHz de margen por abajo y 53,6 por arriba. El banco comprueba las
 * dos cosas, asi que cambiar este numero por uno peor se pone rojo.
 *
 * LO QUE ESTO NO DEMUESTRA, dicho claro. El nivel de salida del VCO, la
 * corriente que le llega al mezclador y el ruido de fase son del chip y no
 * del firmware: de eso ni este fichero ni su banco pueden decir nada. Lo
 * que se ha hecho es quitar la unica anomalia que SI estaba en el firmware
 * -una zona colocada donde no esta ninguna otra- y elegir dentro de lo que
 * se puede medir. Si en antena sigue flojo, el siguiente sitio donde mirar
 * NO es este numero, es el tramo de 4,8 a 7,2 MHz, que arranca igual de
 * bajo (604,8 MHz) y ahi no hay multiplicador que tocar.
 *
 * LA FILA SIGUE. "Mult. zona 7" de Informacion mueve el valor en caliente,
 * un toque por valor, 168..189 y vuelta a empezar. Cada toque rehace la
 * maniobra y vuelve a sintonizar SIN MOVER EL DIAL NI UN HERCIO, asi que se
 * barre el rango entero sobre LA MISMA EMISORA leyendo la sensibilidad en
 * el espectro y el rechazo de imagen en la fila "Espejo I/Q", que esta
 * justo al lado. NO SE GUARDA EN AJUSTES y al arrancar vuelve al valor de
 * la tabla: es una vara de medir, no un ajuste.
 */
#define LOWF_Z7_MULT_MIN      168UL
#define LOWF_Z7_MULT_MAX      189UL
_Static_assert(LOWF_Z7_MULT_MIN == MS5351_Z7_MULT_MIN,
               "el rango publicado en ms5351.h y el de aqui se han separado");
_Static_assert(LOWF_Z7_MULT_MAX == MS5351_Z7_MULT_MAX,
               "el rango publicado en ms5351.h y el de aqui se han separado");
_Static_assert(LOWF_ZONE_07_MULT >= LOWF_Z7_MULT_MIN
               && LOWF_ZONE_07_MULT <= LOWF_Z7_MULT_MAX,
               "el valor por omision de la zona 7 esta fuera de su propio rango");

/*
 * LA RED. Un multiplicador que no cabe en el multisynth, o un fVCO fuera
 * del VCO en cualquiera de los dos extremos de su zona, ahora NO COMPILA.
 * Esto es exactamente lo que no habia cuando se escribio la tabla de diez
 * zonas, y por eso cuatro de ellas escribian un divisor recortado sin que
 * nadie se quejara. MS_DIV_MAX esta definido mas abajo con el resto de la
 * maniobra; aqui se repite el numero a proposito para que el aserto sea
 * legible donde estan los datos que comprueba.
 */
/* LOWF_HANDOFF_HZ se define mucho mas abajo, junto al reparto entre las
 * dos tecnicas. Aqui hace falta YA, para el aserto de la ultima zona, y
 * duplicar un numero sin atarlo es justo como nacen estas averias: el
 * aserto que hay junto a LOWF_HANDOFF_HZ los ata, y si dejan de coincidir
 * no compila. */
#define LOWF_HANDOFF_HZ_CHK 4800000UL

#define LOWF_CHK(mult, lo, hi)                                              \
    _Static_assert((mult) <= 2048UL, "divisor mayor que el multisynth");    \
    _Static_assert(128UL * (mult) - 512UL <= 262143UL, "P1 no cabe en 18 bits"); \
    _Static_assert((uint64_t)(lo) * (mult) >= 600000000ULL, "fVCO bajo");   \
    _Static_assert((uint64_t)(hi) * (mult) <= 908000000ULL, "fVCO alto")

LOWF_CHK(LOWF_ZONE_01_MULT, LOWF_ZONE_01_HZ, LOWF_ZONE_02_HZ);
LOWF_CHK(LOWF_ZONE_02_MULT, LOWF_ZONE_02_HZ, LOWF_ZONE_03_HZ);
LOWF_CHK(LOWF_ZONE_03_MULT, LOWF_ZONE_03_HZ, LOWF_ZONE_04_HZ);
LOWF_CHK(LOWF_ZONE_04_MULT, LOWF_ZONE_04_HZ, LOWF_ZONE_05_HZ);
LOWF_CHK(LOWF_ZONE_05_MULT, LOWF_ZONE_05_HZ, LOWF_ZONE_06_HZ);
LOWF_CHK(LOWF_ZONE_06_MULT, LOWF_ZONE_06_HZ, LOWF_ZONE_07_HZ);
LOWF_CHK(LOWF_ZONE_07_MULT, LOWF_ZONE_07_HZ, LOWF_HANDOFF_HZ_CHK);

/* Y los dos extremos del rango que se puede pedir en caliente: si alguien
 * mueve LOWF_Z7_MULT_MIN/MAX a un numero que no cabe, no compila. La red
 * tiene que cubrir TODO lo que el usuario puede pedir, no solo el valor por
 * omision -que es exactamente el agujero que tenia la tabla de diez zonas-. */
LOWF_CHK(LOWF_Z7_MULT_MIN, LOWF_ZONE_07_HZ, LOWF_HANDOFF_HZ_CHK);
LOWF_CHK(LOWF_Z7_MULT_MAX, LOWF_ZONE_07_HZ, LOWF_HANDOFF_HZ_CHK);

/* El suelo tiene que ser el cruce con el generador del GD32: ni un hueco
 * entre los dos ni un solapamiento. */
_Static_assert(LOWF_FLOOR_HZ == LOWF_ZONE_01_HZ,
               "el suelo y la primera zona tienen que empezar en el mismo sitio");
/*
 * DE 4 Hz A 40, Y DE 62,5 ms A 6,25 - 27/09/2026.
 *
 * La espera no es un retardo de cortesia: es el tiempo EXACTO que tardan
 * los dos relojes en separarse 90 grados, y sale de la propia df:
 *
 *     fase = 360 * df * t     ->     t(90 grados) = 1 / (4 * df)
 *
 * Con df = 4 Hz eso son 62,5 ms. Con df = 40 Hz son 6,25. Es la misma
 * maniobra, el mismo angulo y la misma exactitud: lo unico que cambia es
 * que los relojes se separan diez veces mas deprisa, asi que hay que
 * esperar diez veces menos.
 *
 * POR QUE NO SE HIZO NO BLOQUEANTE, que era lo primero que probe. Habria
 * que rematar la maniobra desde el bucle principal, y el bucle principal
 * va a unos 69 ms por vuelta porque lo marca el repintado del espectro.
 * Esperar "62,5 ms" con una granularidad de 69 no es esperar 62,5: es
 * esperar entre 62 y 131, o sea entre 90 y 190 grados. La maniobra
 * quedaria peor que ahora. Hacerlo bien pedia un temporizador por
 * interrupcion escribiendo I2C a pelo desde la ISR, que es mucho mas
 * aparato del que merece el problema.
 *
 * Esto en cambio es la misma cuenta con otro numero, y ademas el error
 * RELATIVO del divisor fraccionario baja: con c = 0xFFFFF la df de 40 Hz
 * se realiza con unos 1e-5 Hz de error, cuatro ordenes de magnitud por
 * debajo de la propia df.
 *
 * NO ESTA PROBADO EN EL AIRE. La maniobra original decia "matches the
 * reference's df", o sea que el 4 venia copiado de otro sitio, y este
 * fichero ya ha cambiado de opinion tres veces en un dia sobre cual de
 * los dos relojes adelanta. Hay que comprobar por debajo de 4,8 MHz que
 * la imagen de banda lateral contraria no empeora; si empeora, se vuelve
 * a poner 4 aqui y la espera se recalcula sola.
 *
 * ======================================================================
 * SE VUELVE A 4 - 06/10/2026. EMPEORABA, Y AHORA SE SABE POR QUE.
 * ======================================================================
 *
 * *** Incidencia 32 del repositorio: "starting from a frequency of 4800
 * kHz to 400 kHz, the image frequency of the reception began to be poorly
 * suppressed; this problem did not exist in the very first version". Y
 * adrcitea senalando esta misma constante. ***
 *
 * La foto que acompana la incidencia lo dice sin ambiguedad: con el dial
 * en 4.780 y la emisora real ahi, aparece una replica en 4.732. El centro
 * de la pantalla -o sea el oscilador local- esta en 4.756, y las dos
 * puntas caen a 24 kHz exactos a cada lado. Eso no es un espurio del
 * sintetizador: es la IMAGEN, la banda lateral contraria reflejada en el
 * oscilador. Lo que la cancela es que I y Q esten a 90 grados clavados.
 *
 * Y AQUI ESTA EL ERROR DE RAZONAMIENTO QUE COMETI. Yo mire la precision
 * de la df -"con c = 0xFFFFF los 40 Hz se realizan con 1e-5 Hz de error,
 * cuatro ordenes por debajo"- y la del reloj de espera, que es el DWT y
 * es exacto. Las dos mejoran o se quedan igual. Lo que no mire es QUIEN
 * MARCA DE VERDAD LOS DOS EXTREMOS DE LA VENTANA:
 *
 *     paso 3:  wr_ms(REG_MS1_BASE, ...)   <- empieza a contar aqui
 *     paso 4:  delay_us_dwt(...)
 *     paso 5:  wr_ms(REG_MS0_BASE, ...)   <- deja de contar aqui
 *
 * Los extremos son DOS ESCRITURAS I2C, no el DWT. Cada wr_ms son ocho
 * registros, y el instante en que el divisor cambia de verdad cae en
 * algun punto de esa transaccion. Esa incertidumbre es de fracciones de
 * milisegundo y NO se puede quitar con un temporizador mejor.
 *
 * El angulo acumulado es fase = 360 * df * t, asi que el error de angulo
 * es proporcional a df POR el error de tiempo:
 *
 *     df =  4 Hz  ->  1,44 grados por cada ms de incertidumbre
 *     df = 40 Hz  -> 14,4  grados por cada ms
 *
 * Y la imagen que queda sin cancelar, para un error de fase a, es del
 * orden de 20*log10(2/a) con a en radianes:
 *
 *     1,44 grados  ->  unos 38 dB de rechazo
 *    14,4  grados  ->  unos 18 dB
 *
 * VEINTE DECIBELIOS. De una imagen enterrada en el ruido a una imagen que
 * se ve como una emisora. Que es exactamente lo que cuenta la incidencia.
 *
 * O sea que subir la df diez veces para acortar la espera multiplica por
 * diez el error de fase, porque la espera nunca fue la parte imprecisa.
 * Acorte la unica parte exacta de la maniobra y pague con la parte que no
 * lo era.
 *
 * LA LECCION, y vale para todo este fichero: antes de apretar un numero
 * para que la pantalla vaya mas suave, mirar que es lo que de verdad
 * limita la precision de lo que ese numero controla. Aqui el limite eran
 * dos escrituras I2C y yo estaba midiendo la calidad de un cronometro.
 *
 * LO QUE CUESTA VOLVER: la maniobra tarda 62,5 ms otra vez, pero SOLO se
 * ejecuta al cambiar de zona -hay diez por debajo de 4,8 MHz- o al bajar
 * desde la banda alta. Moverse dentro de una zona no la dispara: ahi solo
 * se reajusta el PLL. O sea que el tiron es un hipo al cruzar una
 * frontera, no algo que se note girando el mando. Veinte decibelios de
 * rechazo de imagen valen mucho mas que eso en un receptor.
 */
#define LOWF_PHASE_DF_HZ         4UL /* se probo con 40 y empeoro 20 dB:
                                      * ver el bloque de arriba */
/* = 1e6 / (4*LOWF_PHASE_DF_HZ), see step 4 above for the derivation
 * (the pi cancels out - this is exact, not a trig approximation). */
#define LOWF_PHASE_SHIFT_US  (1000000UL / (4UL * LOWF_PHASE_DF_HZ))

/* Que las dos no se separen nunca: la espera se DERIVA de la df, y
 * escribirla a mano es como se consigue que un dia digan cosas distintas
 * y la maniobra pare en 47 grados sin que nada se queje. */
_Static_assert(LOWF_PHASE_SHIFT_US * 4UL * LOWF_PHASE_DF_HZ == 1000000UL,
               "la espera y la df ya no dicen lo mismo: t = 1/(4*df)");

/* 0 = no low-band zone established yet (forces the phase-alignment
 * maneuver on the next low-band call); 1-7 = one of the seven zones,
 * matching LOWF_ZONE_01_HZ..LOWF_ZONE_07_HZ's ordering (zone 1 =
 * lowest frequencies, zone 7 = just below LOWF_HANDOFF_HZ).
 * Deliberately invalidated (set to 0) by the HIGH-band path too - see
 * ms5351_set_lo_freq() - so crossing back down after having been in
 * high-band always redoes the maneuver rather than trusting stale
 * state. */
static uint8_t s_last_lowf_zone = 0U;

/*
 * TOPE DEL MULTISYNTH DE SALIDA, 06/10/2026.
 *
 * El multisynth de salida llega hasta 2048, y ademas wr_ms() escribe P1
 * enmascarado a 18 bits -`(p1 >> 16) & 0x03`-, que topa en a=2051. Las
 * cuatro primeras zonas de la tabla de aqui arriba piden mas que eso:
 *
 *     zona 1   100-116 kHz   mult 7839   P1 1002880
 *     zona 2   116-175 kHz   mult 5180   P1  662528
 *     zona 3   175-265 kHz   mult 3423   P1  437632
 *     zona 4   265-401 kHz   mult 2262   P1  289024
 *
 * Los bits de arriba se tiraban EN SILENCIO y al chip le llegaba un
 * divisor que no era el calculado. De las cuatro, las tres primeras no se
 * alcanzan -por debajo de LO_GEN_CROSSOVER_HZ (300 kHz) manda
 * lo_gen_gd32.c-, pero el tramo de 300 a 401 kHz SI, y ahi la radio no
 * sintoniza lo que dice sintonizar.
 *
 * Lo que falta para arreglarlo de verdad es el DIVISOR R (1..128), que
 * vive en los bits 6:4 del mismo byte y que wr_ms() deja siempre a cero:
 * el metodo original baja a 100 kHz usando R, y aqui no se porto. Y no es
 * una linea: dividir por R DESPUES del multisynth divide tambien la
 * diferencia de fase, asi que una carrera de 90 grados sale a 45 con R=2
 * y la espera tendria que escalar con R.
 *
 * Mientras tanto esto se NIEGA en vez de mentir. Es peor callarse que dar
 * una frecuencia equivocada sin avisar.
 */
#define MS_DIV_MAX  2048UL

/* Para la fila de diagnostico de Informacion. */
static uint32_t s_lowf_fvco_khz;

/* El multiplicador de la zona 7, que se puede mover desde Informacion. Ver
 * el comentario largo junto a LOWF_ZONE_07_MULT: es una vara de medir, asi que
 * arranca siempre en el valor de la tabla y no se guarda. */
static uint32_t s_lowf_z7_mult = LOWF_ZONE_07_MULT;

/* DWT-cycle-counter busy-wait - genuine hardware-timer precision (this
 * project already relies on DWT->CYCCNT for cycle-accurate timing
 * elsewhere, e.g. demod_am.c's ISR profiling) rather than a NOP-loop
 * guess, which would be a poor way to hit a specific 62.5ms window.
 * Blocking - see this section's BLOCKING DELAY note above for why
 * that's acceptable here. */
/* El reloj de ciclos, listo para usar. Lo comparten delay_us_dwt() y
 * delay_us_dwt_desde(); ver alli por que hacen falta las dos. */
static uint32_t dwt_ahora(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    if ((DWT->CTRL & DWT_CTRL_CYCCNTENA_Msk) == 0U) {
        DWT->CYCCNT = 0U;
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    }
    return DWT->CYCCNT;
}

/*
 * ======================================================================
 * *** ESPERAR DESDE UN INSTANTE DADO, Y NO DESDE "AHORA" - 27/10/2026,
 * cuarta pasada de la revision de espejos y armonicos. ***
 * ======================================================================
 *
 * La maniobra de 90 grados de la banda baja es una CARRERA: se sube MS1 a
 * la frecuencia buena, se deja que MS0 se quede atras, y se sube MS0
 * cuando ha acumulado un cuarto de vuelta. O sea que lo que hay que medir
 * es el tiempo entre que CAMBIA el divisor de MS1 y que CAMBIA el de MS0.
 *
 * Y lo que se media era otra cosa: la espera arrancaba DESPUES de que la
 * transaccion de MS1 hubiera terminado entera, y la de MS0 empezaba
 * DESPUES de la espera. O sea que al cuarto de vuelta se le sumaba una
 * transaccion de I2C COMPLETA -diez bytes a pedal, del orden de uno a dos
 * milisegundos-, y siempre con el mismo signo: el angulo salia SIEMPRE
 * mayor de 90 grados, nunca menor.
 *
 * Con el propio numero de este fichero -4 Hz de diferencia son 1,44 grados
 * por milisegundo- eso son de uno a tres grados de sesgo, que por la
 * formula de aqui arriba pone el techo del rechazo de imagen entre 32 y 38
 * dB en TODA la banda de 300 kHz a 4,8 MHz. Y no era la "incertidumbre
 * irreducible" que se daba por supuesta: es un sesgo determinista.
 *
 * El arreglo no necesita medir cuanto tarda el I2C ni meter ningun numero
 * nuevo: basta con arrancar el cronometro ANTES de escribir MS1 y esperar
 * a que el cuarto de vuelta se cumpla CONTADO DESDE AHI. Como las dos
 * transacciones son el mismo codigo y los mismos nueve registros, el
 * instante en que cada una cambia su divisor cae a la misma distancia de
 * su propio comienzo, y esa distancia se cancela sola.
 *
 * ----------------------------------------------------------------------
 * Y LA CONVERSION DE MICROSEGUNDOS A CICLOS, QUE TAMBIEN ESTABA SESGADA.
 *
 * Ponia `us * (SystemCoreClock / 1000000UL)`, con la division entera
 * PRIMERA: esta radio corre a 199.680.000 Hz -HXTAL de 12,288 MHz, ver
 * reglas.mk-, asi que eso daba **199** y no 199,68. Un 0,34 % de menos,
 * tambien siempre hacia el mismo lado: los 62,5 ms salian 62,2872 y el
 * angulo quedaba en 89,6936 grados. Por si solo, un techo de 51,5 dB.
 *
 * Multiplicando primero en 64 bits no se pierde nada y no cuesta nada:
 * esto corre dos veces por reenganche, no por bloque. El bloque largo de
 * mas arriba argumenta que "el reloj de espera es el DWT y es exacto"; el
 * DWT lo es, la conversion a ciclos que lo alimentaba no.
 */
static void delay_us_dwt_desde(uint32_t start, uint32_t us)
{
    uint32_t cycles = (uint32_t)(((uint64_t)us * (uint64_t)SystemCoreClock)
                                 / 1000000ULL);

    (void)dwt_ahora();
    while ((DWT->CYCCNT - start) < cycles) {
        /* busy-wait */
    }
}


/* Shared fractional-divider math (a + b/c encoded as P1/P2, c=FRAC_C
 * fixed) - factored out here since the low-band maneuver needs it
 * three times (PLLB feedback, MS0/MS1 at freq-df, MS0/MS1 at freq).
 * Identical arithmetic to what ms5351_set_lo_freq()'s high-band path
 * already does inline; not refactored to share this helper, to avoid
 * touching that proven-working code path for this change. */
static void frac_divide(uint64_t num, uint32_t denom, uint32_t *p1, uint32_t *p2)
{
    uint32_t a, b, f128;
    uint64_t rem;

    a = (uint32_t)(num / denom);
    rem = num % denom;
    b = (uint32_t)((rem * FRAC_C) / denom);
    f128 = (uint32_t)(((uint64_t)b * 128U) / FRAC_C);
    *p1 = 128U * a + f128 - 512U;
    *p2 = 128U * b - (uint32_t)FRAC_C * f128;
}

static uint8_t ms5351_set_lo_freq_lowband(uint32_t freq_hz)
{
    uint8_t  zone;
    uint32_t mult;
    uint64_t fvco;
    uint32_t pll_p1, pll_p2;
    uint8_t  ok = 1;

    if (freq_hz < LOWF_FLOOR_HZ) {
        debug_print_dec("ms5351: LO below the low-band floor, Hz", freq_hz);
        return 0;
    }

    if (freq_hz >= LOWF_ZONE_07_HZ) {
        zone = 7U; mult = s_lowf_z7_mult;
    } else if (freq_hz >= LOWF_ZONE_06_HZ) {
        zone = 6U; mult = LOWF_ZONE_06_MULT;
    } else if (freq_hz >= LOWF_ZONE_05_HZ) {
        zone = 5U; mult = LOWF_ZONE_05_MULT;
    } else if (freq_hz >= LOWF_ZONE_04_HZ) {
        zone = 4U; mult = LOWF_ZONE_04_MULT;
    } else if (freq_hz >= LOWF_ZONE_03_HZ) {
        zone = 3U; mult = LOWF_ZONE_03_MULT;
    } else if (freq_hz >= LOWF_ZONE_02_HZ) {
        zone = 2U; mult = LOWF_ZONE_02_MULT;
    } else {
        zone = 1U; mult = LOWF_ZONE_01_MULT;
    }

    if ((uint32_t)mult > MS_DIV_MAX) {
        /* Ver MS_DIV_MAX: la zona pide un divisor que el multisynth no
         * tiene y que wr_ms() no sabe escribir. Antes se escribia
         * recortado a 18 bits y salia una frecuencia cualquiera. */
        debug_print_dec("ms5351: divisor de salida fuera del multisynth, Hz", freq_hz);
        debug_print_dec("ms5351: ...pedia un divisor de", mult);
        return 0;
    }

    fvco = (uint64_t)freq_hz * mult;
    s_lowf_fvco_khz = (uint32_t)(fvco / 1000U);

    debug_print_dec("ms5351: tune Hz (low-band)", freq_hz);
    debug_print_dec("ms5351: low-band zone", zone);

    if (zone != s_last_lowf_zone) {
        /* --- establish the 90-degree relationship, see the big
         * comment above this function for the full derivation --- */
        uint32_t freq_minus_df = freq_hz - (uint32_t)LOWF_PHASE_DF_HZ;
        uint32_t ms_p1, ms_p2;
        uint32_t t_ms1;

        ok &= wr_reg(REG_CLK0_CTRL, CLKCTRL_QUAD_PLLB, "reg16 CLK0 on/PLLB (low-band)");
        ok &= wr_reg(REG_CLK0_CTRL + 1U, CLKCTRL_QUAD_PLLB, "reg17 CLK1 on/PLLB (low-band)");
        /* Re-assert the output-enable mask here too - same gap-fix
         * and same "s_last_lowf_zone gets force-invalidated by
         * ms5351_lo_disable(), so THIS is where a prior disable
         * actually gets undone" reasoning as ms5351_set_lo_freq()'s
         * own high-band reprogram branch - see its comment. Without
         * this, retuning back into the low band after a
         * ms5351_lo_disable() would silently stay Hi-Z even though
         * every other register looks correctly reprogrammed. */
        ok &= wr_reg(REG_OE_CTRL, 0xFCU, "reg3 OE=CLK0|CLK1 (re-assert, low-band)");

        /* Step 1: PLLB feedback for fVCO. The "always" block below
         * redoes this identically right after we return - a harmless
         * no-op THIS call, and the real fine-retune path on every
         * subsequent call within this zone. */
        frac_divide(fvco, s_xtal_hz, &pll_p1, &pll_p2);
        ok &= wr_ms(REG_MSNB_BASE, pll_p1, pll_p2, FRAC_C, "MSNB PLLB fVCO (low-band align)");

        /* Step 2: MS0=MS1=divider for (freq-df), phase registers
         * zeroed, PLLB reset - CLK0/CLK1 start perfectly in phase,
         * running df Hz slow. */
        frac_divide(fvco, freq_minus_df, &ms_p1, &ms_p2);
        ok &= wr_ms(REG_MS0_BASE, ms_p1, ms_p2, FRAC_C, "MS0 (freq-df), phase align");
        ok &= wr_ms(REG_MS1_BASE, ms_p1, ms_p2, FRAC_C, "MS1 (freq-df), phase align");
        ok &= wr_reg(REG_CLK0_PHASE, 0U, "reg165 CLK0 phase=0 (low-band)");
        ok &= wr_reg(REG_CLK1_PHASE, 0U, "reg166 CLK1 phase=0 (low-band)");
        ok &= wr_reg(REG_PLL_RESET, PLL_RESET_B, "reg177 PLLB reset (low-band align)");

        /* Step 3: MS1 (CLK1 only) up to the real freq - CLK1 jumps,
         * CLK0 keeps running slow.
         *
         * *** 01/09/2026, SWAPPED BACK to MS1/CLK1 AGAIN, same day -
         * real hardware A/B test, per the project owner *** - this
         * function has now been swapped THREE times in one day; see
         * its own header comment for the fuller history. Short
         * version: it was swapped to CLK1-leads (this state) based on
         * the PHOFF-register deduction; then swapped BACK to CLK0-
         * leads by analogy with lo_gen_gd32.c's own real-generator
         * finding (a DIFFERENT, unrelated mechanism - a register-
         * offset scheme there, a timed divider-speedup race here);
         * then swapped back to THIS (CLK1-leads) a second time after
         * the project owner directly A/B-tested both at 2MHz and
         * found CLK0-leads produced a STRONGER wrong-sideband image
         * than CLK1-leads did. The analogy with lo_gen_gd32.c was the
         * mistake, not the original PHOFF-based reasoning - two
         * genuinely different physical mechanisms (a register write
         * vs. a timing race between two independent MultiSynths) have
         * no real reason to share one "which clock leads" convention,
         * and assuming they must was what caused this back-and-forth.
         * NOT a fully confirmed fix even now - the project owner's
         * own A/B test was at 2MHz only; still investigating a
         * SEPARATE, likely unrelated issue where 4.5MHz shows no
         * signal at all (not a sideband problem - see this function's
         * own notes elsewhere, or ask before assuming this phase
         * relationship explains that too). */
        frac_divide(fvco, freq_hz, &ms_p1, &ms_p2);
        /* El cronometro arranca ANTES de escribir MS1, no despues: ver
         * delay_us_dwt_desde(), que cuenta por que esa diferencia valia
         * hasta tres grados de sesgo siempre hacia el mismo lado. */
        t_ms1 = dwt_ahora();
        ok &= wr_ms(REG_MS1_BASE, ms_p1, ms_p2, FRAC_C, "MS1 -> freq (low-band align)");

        /* Step 4: wait for exactly 90 degrees of accumulated lag. */
        delay_us_dwt_desde(t_ms1, LOWF_PHASE_SHIFT_US);

        /* Step 5: MS0 (CLK0) catches up to the real freq too - now
         * carrying the 90-degree lag forward (see step 3's comment
         * for why CLK0, not CLK1, is the one left behind now). */
        ok &= wr_ms(REG_MS0_BASE, ms_p1, ms_p2, FRAC_C, "MS0 -> freq (low-band align)");

        if (ok) {
            s_last_lowf_zone = zone;
        }
    }

    /* --- always: fine-retune PLLB feedback for the exact target
     * frequency within the current zone (MS0/MS1's divider ratio,
     * and therefore the 90-degree relationship established above,
     * stays untouched). */
    frac_divide(fvco, s_xtal_hz, &pll_p1, &pll_p2);
    ok &= wr_ms(REG_MSNB_BASE, pll_p1, pll_p2, FRAC_C, "MSNB PLLB (low-band retune)");

    if (ok) {
        s_last_div = 0U; /* invalidate the high-band path's state - see
                           * ms5351_set_lo_freq()'s comment on why. */
        /* R8: LPF selection follows the dial in apply_lo_tune(). */
    }

    return ok;
}

/*
 * Lo que la fila "Cuadratura I/Q" de Informacion necesita saber, y el
 * boton que la rehace. Ver el comentario de ms5351_lowband_reengancha()
 * en ms5351.h para por que esto existe.
 */
uint8_t ms5351_lowband_zona(void)
{
    return s_last_lowf_zone;
}

uint32_t ms5351_lowband_fvco_khz(void)
{
    return s_lowf_fvco_khz;
}

void ms5351_lowband_reengancha(void)
{
    s_last_lowf_zone = 0U;
}

uint32_t ms5351_lowband_z7_mult(void)
{
    return s_lowf_z7_mult;
}

/*
 *
 * La fila ensenaba el multiplicador y el fVCO del dial de ese momento. Eso
 * sirve para barrer, pero NO sirve para elegir: lo que decide si un valor
 * se puede dejar puesto de fabrica no es donde cae el fVCO con el dial
 * donde este, sino LO CERCA QUE PASA DEL BORDE en los dos extremos de la
 * zona entera, que son 3,588932 y 4,8 MHz.
 *
 * Y ahi los dos valores en discusion estan los dos al borde:
 *
 *     168 -> 602,9 .. 806,4 MHz   ->  margen  2 MHz (por ABAJO)
 *     180 -> 646,0 .. 864,0 MHz   ->  margen 44 MHz
 *     185 -> 664,0 .. 888,0 MHz   ->  margen 20 MHz
 *     189 -> 678,3 .. 907,2 MHz   ->  margen  0 MHz (por ARRIBA)
 *
 * Los 600 y los 908 NO son de hoja de caracteristicas: son el rango que el
 * usuario midio en SU clon, en SU radio, a la temperatura que hiciera. Dejar
 * puesto de fabrica un valor que pasa a 0,8 MHz del borde -el 0,09%- es
 * contar con que todos los chips y todas las temperaturas se porten como
 * ese. Un valor puede ganar el barrido y aun asi no poder entregarse, y sin
 * este numero en pantalla eso no se ve.
 *
 * Se devuelve en MHz redondeando HACIA ABAJO, que es el lado prudente.
 */
uint32_t ms5351_lowband_z7_margen_mhz(void)
{
    uint64_t abajo = (uint64_t)LOWF_ZONE_07_HZ * s_lowf_z7_mult;
    uint64_t arriba = (uint64_t)LOWF_HANDOFF_HZ_CHK * s_lowf_z7_mult;
    uint64_t m_abajo, m_arriba;

    /* Fuera de rango no deberia pasar -los asertos y z7_siguiente() lo
     * atan- pero si pasara, cero es la respuesta honrada. */
    if (abajo < (uint64_t)VCO_MIN_HZ || arriba > (uint64_t)VCO_MAX_HZ) {
        return 0UL;
    }
    m_abajo  = abajo - (uint64_t)VCO_MIN_HZ;
    m_arriba = (uint64_t)VCO_MAX_HZ - arriba;
    if (m_arriba < m_abajo) { m_abajo = m_arriba; }
    return (uint32_t)(m_abajo / 1000000U);
}

uint32_t ms5351_lowband_z7_siguiente(void)
{
    /*
     * Un toque, un valor, y al llegar arriba vuelve abajo: asi el barrido
     * entero se hace con el dedo en el mismo sitio y sin poder salirse del
     * rango que los asertos ya han comprobado que cabe.
     *
     * Y deja la zona invalidada: lo siguiente que sintonice rehara la
     * maniobra de los 90 grados con el multiplicador nuevo. Sin esto el
     * numero cambiaria en la pantalla y el oscilador seguiria como estaba,
     * que es la peor forma posible de medir nada.
     */
    s_lowf_z7_mult++;
    if (s_lowf_z7_mult > LOWF_Z7_MULT_MAX) {
        s_lowf_z7_mult = LOWF_Z7_MULT_MIN;
    }
    s_last_lowf_zone = 0U;
    return s_lowf_z7_mult;
}

/* ---- general quadrature tune -------------------------------------- */

/*
 * DISPATCHES to the low-band technique above (ms5351_set_lo_freq_lowband())
 * for freq_hz < LOWF_HANDOFF_HZ - added 31/07/2026, see that function's
 * big comment for how it works and its caveats. LOWF_HANDOFF_HZ (4.8MHz,
 * the phase-offset register scheme's own documented floor) keeps this
 * a clean, non-overlapping split: nothing about the high-band path
 * below changed.
 */
#define LOWF_HANDOFF_HZ 4800000UL
_Static_assert(LOWF_HANDOFF_HZ == LOWF_HANDOFF_HZ_CHK,
               "el reparto y el aserto de la ultima zona dicen cosas distintas");

uint8_t ms5351_set_lo_freq(uint32_t freq_hz)
{
#ifdef SIN_I2C
    /*
     * DIAGNOSTICO - 02/11/2026. Con -DSIN_I2C el firmware hace EXACTAMENTE
     * lo mismo -mismo estado, misma pantalla, mismas cuentas- pero no manda
     * ni un byte al oscilador al RESINTONIZAR. El arranque si lo programa,
     * asi que sigue habiendo señal y sigue habiendo espectro; lo que pasa
     * es que el oscilador se queda donde arranco y lo que se oye no es lo
     * que pone la pantalla.
     *
     * Existe para contestar a una sola pregunta: ¿es el bus quien frena la
     * cascada al girar? No es una version de entrega.
     */
    /*
     * Las PRIMERAS llamadas SI escriben: son las del arranque, y sin ellas
     * no hay oscilador, no hay señal y no hay nada que mirar. A partir de
     * ahi -o sea, en cuanto el mando empieza a mover la frecuencia- se
     * saltan. La radio se queda sintonizada donde arranco, con su señal y
     * su espectro vivos, y el mando hace todo lo demas.
     */
    {
        static uint8_t s_arr;
        if (s_arr >= 4U) { return 1U; }
        s_arr++;
    }
#endif
    {
    uint32_t div;
    uint64_t fvco;
    uint32_t a, b;
    uint64_t rem;
    uint32_t f128;      /* floor(128*b/c) */
    uint32_t pll_p1, pll_p2;
    uint32_t ms_p1;
    uint32_t clave;
    uint8_t  ok = 1;

    if (freq_hz == 0U) {
        return 0;
    }

    if (freq_hz < LOWF_HANDOFF_HZ) {
        return ms5351_set_lo_freq_lowband(freq_hz);
    }
    s_last_lowf_zone = 0U; /* invalidate the low-band path's state - see
                             * ms5351_set_lo_freq_lowband()'s comment on why. */

    /* Largest even divider with fVCO <= VCO_MAX, clamped to what the
     * 7-bit phase register can hold. */
    div = (uint32_t)(VCO_MAX_HZ / freq_hz);
    div &= ~(uint32_t)1U;           /* force even (round down) */
    if (div > DIV_MAX) {
        div = DIV_MAX;
    }
    if (div < DIV_MIN) {
        debug_print_dec("ms5351: LO too high for quadrature, Hz", freq_hz);
        return 0;
    }

    fvco = (uint64_t)freq_hz * div;
    if (fvco < VCO_MIN_HZ) {
        /* Below ~4.8MHz even div=126 can't reach the VCO window; the
         * phase-offset quadrature scheme runs out of road here. */
        debug_print_dec("ms5351: LO too low for quadrature, Hz", freq_hz);
        return 0;
    }

    /* PLLB feedback: fvco / xtal = a + b/c, c = FRAC_C, floor
     * arithmetic throughout (verified bit-exact against the capture
     * for 90.800MHz -> div 10). */
    a   = (uint32_t)(fvco / s_xtal_hz);
    rem = fvco % s_xtal_hz;
    b   = (uint32_t)((rem * FRAC_C) / s_xtal_hz);

    f128   = (uint32_t)(((uint64_t)b * 128U) / FRAC_C);
    pll_p1 = 128U * a + f128 - 512U;
    pll_p2 = 128U * b - (uint32_t)FRAC_C * f128;

    ms_p1 = 128U * div - 512U;

    debug_print_dec("ms5351: tune Hz", freq_hz);
    debug_print_dec("ms5351: divider", div);
    debug_print_hex32("ms5351: PLLB P1", pll_p1);
    debug_print_hex32("ms5351: PLLB P2", pll_p2);

    ok &= wr_ms(REG_MSNB_BASE, pll_p1, pll_p2, FRAC_C, "MSNB PLLB");

    clave = DIV_CLAVE(div, s_arm);

    if (clave != s_last_div) {
        /* Divider (and therefore phase offset) changed - or the harmonic
         * zone did, which swaps the two phase registers and therefore
         * needs the exact same work done (see DIV_CLAVE above): reprogram
         * the output Multisynths and phases, then reset PLLB to latch the
         * 90-degree relationship. Kept out of the common retune path
         * because the PLL reset produces an audible click. This is
         * ALSO the natural place to re-assert the output-enable mask
         * (added 01/09/2026, alongside ms5351_lo_disable() below,
         * fixing a real gap): s_last_div gets force-invalidated to 0
         * both by ms5351_lo_disable() and by the high-band/low-band
         * crossover paths precisely so the NEXT call always lands
         * here - but before this fix, nothing in this branch actually
         * touched REG_OE_CTRL, so a prior ms5351_lo_disable() (which
         * DOES mask the outputs off in reg3) was never actually
         * undone by a plain ms5351_set_lo_freq() call, contradicting
         * ms5351_lo_disable()'s own header comment ("no separate
         * re-enable call needed"). Writing it unconditionally here
         * every time the full reprogram runs makes that claim true
         * without adding any new state to track. */
        /*
         * ==============================================================
         * Y LOS DOS REGISTROS DE FASE, CAMBIADOS EN EL ARMONICO.
         * 07/12/2026.
         * ==============================================================
         *
         * El divisor en el registro de fase de CLK0 y cero en el de CLK1
         * son +90 grados, que es la cuadratura de toda la vida y lo que
         * reproduce la captura de la radio de referencia. Intercambiando
         * los dos registros son -90.
         *
         * Y -90 es lo que hace falta ARRIBA: por el tercer armonico el
         * desfase se multiplica por tres, y 3 x (-90) = -270, que es +90
         * modulo 360. O sea que lo que sale del mezclador en 70 cm queda
         * en la misma cuadratura que en 20 metros, con la banda lateral
         * del lado bueno, y nadie aguas abajo tiene que enterarse de
         * nada. El razonamiento entero esta delante de ms5351_armonico()
         * en ms5351.h.
         *
         * LO DEMAS NO CAMBIA: los dos multisynth siguen siendo el mismo
         * divisor entero, los dos relojes siguen colgando de PLLB y el
         * reinicio de abajo sigue siendo lo que engancha la pareja. Lo
         * unico que se mueve es cual de los dos va retrasado.
         */
        ok &= wr_ms(REG_MS0_BASE, ms_p1, 0UL, 1UL, "MS0");
        ok &= wr_reg(REG_CLK0_CTRL, CLKCTRL_QUAD_PLLB, "reg16 CLK0 on/PLLB");
        ok &= wr_reg(REG_CLK0_PHASE, s_arm ? 0U : (uint8_t)div,
                     "reg165 CLK0 phase");

        ok &= wr_ms(REG_MS1_BASE, ms_p1, 0UL, 1UL, "MS1");
        ok &= wr_reg(REG_CLK0_CTRL + 1U, CLKCTRL_QUAD_PLLB, "reg17 CLK1 on/PLLB");
        ok &= wr_reg(REG_CLK1_PHASE, s_arm ? (uint8_t)div : 0U,
                     "reg166 CLK1 phase");

        ok &= wr_reg(REG_OE_CTRL, 0xFCU, "reg3 OE=CLK0|CLK1 (re-assert)");
        ok &= wr_reg(REG_PLL_RESET, PLL_RESET_B, "reg177 PLLB reset");

        if (ok) {
            s_last_div = clave;
        }
    }

    /* R8: LPF selection follows the dial in apply_lo_tune(). */

    return ok;
    }
}

/*
 * *** IMPLEMENTED 01/09/2026 - was declared in ms5351.h (13/08/2026)
 * but never actually written here until now *** - needed for real
 * this time by lo_gen_gd32.c: PA6/PA7 share the same physical nets as
 * CLK0/CLK1 (through 100-ohm series resistors - see main.c's boot-time
 * Hi-Z comment), so generating the LO via the GD32's own timer instead
 * (below LO_GEN_CROSSOVER_HZ - see lo_gen_gd32.h) requires the MS5351
 * side to be a GENUINE Hi-Z, not just quiet - two drivers on the same
 * node otherwise. Bench-test signal injection (this function's
 * original motivating use case, per its header comment) has the exact
 * same real requirement, which is presumably why it was already
 * documented even before anything called it.
 *
 * OE mask off (reg3) AND PDN bit set (reg16/17) - same "belt and
 * braces" pairing ms5351_init()'s own power-down sequence uses.
 * Invalidates BOTH s_last_div and s_last_lowf_zone (whichever path
 * the next ms5351_set_lo_freq() call takes - high-band or low-band -
 * is what actually re-asserts OE_CTRL again, per the gap-fix
 * described in both of their "div/zone changed" branches above) so
 * that next call is unconditionally a full reprogram, matching this
 * function's own header comment ("no separate re-enable call
 * needed").
 */
/*
 * SOLTAR DE VERDAD, QUE ES LO QUE YA PEDIA EL COMENTARIO DE ARRIBA - 15/12/2026.
 *
 * *** Lo levanto el colaborador que hizo la traduccion rusa, a quien se
 * lo reporto un usuario de su version con el polimetro delante. ***
 *
 * Ahi arriba, en esta misma cabecera, estaba escrito desde el primer dia
 * que el traspaso al temporizador del GD32 "requires the MS5351 side to
 * be a GENUINE Hi-Z, not just quiet". Y lo que hacia esta funcion era
 * justamente lo segundo y no lo primero.
 *
 * El registro 3 solo APAGA la salida. Lo que hace la patilla mientras
 * esta apagada lo dice el registro 24, dos bits por salida, y de fabrica
 * valen 00: EXCITANDO A NIVEL BAJO. O sea que esta funcion devolvia 1,
 * el que llamaba la creia, ponia PA6/PA7 como salidas fijas encima... y
 * el MS5351 seguia tirando de esas mismas mallas hacia abajo.
 *
 * Eso es exactamente el escenario que describe lo_gen_gd32_directo() en
 * lo_gen_gd32.c: dos excitadores sobre el mismo nodo a traves de dos
 * resistencias de 100 ohmios. Y como son 100 ohmios y no un corto, no
 * revienta nada: queda un divisor. Lo que midio ese usuario en muestreo
 * directo fueron unos 2 V donde tenia que haber 3, y el consumo pasando
 * de un miliamperio a siete. Las dos cifras son suyas y no estan
 * repetidas aqui con un polimetro: lo que SI esta comprobado aqui es lo
 * que las explica, que son el valor de fabrica del registro 24 y que
 * nadie lo escribia en todo el arbol.
 *
 * Asi que antes de apagar se le dice al registro 24 que CLK0 y CLK1 se
 * queden en alta impedancia, se relee para confirmarlo, y solo entonces
 * se apagan. Si cualquiera de esos pasos no contesta o no cuadra, esto
 * devuelve CERO y el que llama no pincha el temporizador encima: la
 * radio se queda como estaba, que es lo que ya hacen los dos sitios que
 * llaman aqui.
 *
 * Se preservan los bits de CLK2 y CLK3, que son los de arriba del
 * registro: CLK2 lo usa el reloj de 8 MHz del codec y no es cosa nuestra
 * decidir como se queda cuando se apague.
 *
 * NO HACE FALTA DESHACERLO al volver a encender. El registro 24 solo
 * manda mientras la salida esta apagada; en cuanto el registro 3 la
 * vuelve a abrir, la patilla saca su cuadrada igual que siempre.
 */
static uint8_t rd_reg(uint8_t reg, uint8_t *val, const char *what); /* se define mas abajo */

uint8_t ms5351_lo_disable(void)
{
    uint8_t ok = 1;
    uint8_t est;

    /* 00 bajo, 01 alto, 10 alta impedancia, 11 no se apaga nunca. */
    if (!rd_reg(REG_DIS_STATE, &est, "reg24 leer")) { return 0U; }
    if (!wr_reg(REG_DIS_STATE, (uint8_t)((est & 0xF0U) | 0x0AU),
                "reg24 CLK0|CLK1 alta impedancia")) { return 0U; }
    if (!rd_reg(REG_DIS_STATE, &est, "reg24 releer")) { return 0U; }
    if ((est & 0x0FU) != 0x0AU) { return 0U; }

    ok &= wr_reg(REG_OE_CTRL, 0xFFU, "reg3 OE=all off (lo_disable)");
    ok &= wr_reg(REG_CLK0_CTRL, 0x80U, "reg16 CLK0 power down (lo_disable)");
    ok &= wr_reg(REG_CLK0_CTRL + 1U, 0x80U, "reg17 CLK1 power down (lo_disable)");

    s_last_div = 0U;
    s_last_lowf_zone = 0U;

    /* Y que el apagado se haya quedado puesto, que es lo que el que llama
       cree cuando esto devuelve 1. */
    if (!ok) { return 0U; }
    if (!rd_reg(REG_OE_CTRL, &est, "reg3 releer")) { return 0U; }
    if ((est & 0x03U) != 0x03U) { return 0U; }

    return 1U;
}

/* ---- CLK2 auxiliary 8MHz ------------------------------------------ */

/*
 * REVISION A FONDO DEL 08/10/2026: AQUI HABIA UNA TRAMPA PUESTA.
 *
 * Esta funcion escribia REG_OE_CTRL con valores ENTEROS -0xF8 al
 * encender y 0xFC al apagar-, y en los dos casos eso deja los bits 0 y 1
 * a cero, o sea CLK0 y CLK1 HABILITADOS. Es decir, encender o apagar el
 * reloj auxiliar de 8 MHz deshacia por el camino un ms5351_lo_disable()
 * previo y volvia a sacar el oscilador local por CLK0/CLK1.
 *
 * Y eso no es un detalle cosmetico: CLK0/CLK1 comparten nodo fisico con
 * PA6/PA7 a traves de las resistencias de 100 ohmios (ver el comentario
 * de ms5351_lo_disable() y el del arranque en main.c), asi que por
 * debajo de LO_GEN_CROSSOVER_HZ, con el GD32 generando el oscilador por
 * su temporizador, quedan DOS EXCITADORES sobre el mismo nodo. Hoy no la
 * llama nadie -por eso no ha mordido-, pero una trampa que solo espera a
 * que alguien la use es peor que un fallo que ya se ve.
 *
 * El arreglo es el de siempre con un registro de mascara compartido:
 * leer, tocar SOLO el bit que es de uno -el 2, el de CLK2- y volver a
 * escribir. Si la lectura no sale, no se escribe nada: mas vale no
 * encender el reloj auxiliar que encender de paso el oscilador local.
 */
static uint8_t rd_reg(uint8_t reg, uint8_t *val, const char *what)
{
    if (!wr_buf(&reg, 1, what)) { return 0; }
    if (!i2c_read(MS5351_ADDR, val, 1)) {
        debug_print("ms5351: NACK reading ");
        debug_print(what);
        debug_print("\n");
        return 0;
    }
    return 1;
}

uint8_t ms5351_clk2_8mhz(uint8_t on)
{
    uint8_t ok = 1;
    uint8_t oe = 0;

    if (!rd_reg(REG_OE_CTRL, &oe, "reg3 OE read (clk2_8mhz)")) { return 0; }

    if (on) {
        /* Captured value 0xCC with the PDN bit cleared, then open its
         * gate in the OE mask (clear bit 2). */
        ok &= wr_reg(REG_CLK2_CTRL, 0x4C, "reg18 CLK2 power up");
        ok &= wr_reg(REG_OE_CTRL, (uint8_t)(oe & (uint8_t)~0x04U),
                     "reg3 OE=+CLK2");
    } else {
        ok &= wr_reg(REG_OE_CTRL, (uint8_t)(oe | 0x04U), "reg3 OE=-CLK2");
        ok &= wr_reg(REG_CLK2_CTRL, 0xCC, "reg18 CLK2 power down");
    }
    return ok;
}
