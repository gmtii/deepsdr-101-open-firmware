#include "spi_flash.h"
#include "idioma.h"
#include "zona_alta.h"
#include "gd32f4xx.h"
#include "debug_uart.h"

/* --- pin definitions (per the project owner, 17/08/2026) -----------
 * SCLK/MISO/MOSI are shared with touch.c's XPT2046 bus - see this
 * file's header comment for the full "two devices, one bus, separate
 * CS" reasoning. Only F_CS is unique to this chip. */
#define F_SCLK_PORT  GPIOB
#define F_SCLK_PIN   GPIO_PIN_3
#define F_MISO_PORT  GPIOB
#define F_MISO_PIN   GPIO_PIN_4
#define F_MOSI_PORT  GPIOB
#define F_MOSI_PIN   GPIO_PIN_5
#define F_CS_PORT    GPIOB
#define F_CS_PIN     GPIO_PIN_6

/* Standard SPI NOR opcodes - near-universal across Winbond/
 * GigaDevice/Macronix/ISSI/... (which is exactly why probing with
 * these is safe before the exact chip is even identified). */
#define CMD_JEDEC_ID      0x9FU
#define CMD_UNIQUE_ID     0x4BU
#define CMD_READ          0x03U
#define CMD_WRITE_ENABLE  0x06U
#define CMD_READ_STATUS1  0x05U
#define CMD_PAGE_PROGRAM  0x02U
#define CMD_SECTOR_ERASE_4K 0x20U
/* Borrado de 64 kB. Esta en TODAS las hojas de datos de flash SPI NOR
 * -Winbond, GigaDevice, Macronix, ISSI...- con este mismo numero, igual
 * que 0x20 y 0x03. El de 32 kB (0x52) no es tan universal, y por eso no
 * esta aqui: ver borrado_paso(). */
#define CMD_BLOCK_ERASE_64K 0xD8U

#define FLASH_PAGE_SIZE    256U
#define FLASH_SECTOR_SIZE  4096U /* erase granularity - see spi_flash.h's WRITE support comment */

/*
 * Tope de FAT que sabemos cargar de una vez. Vivia mas abajo, junto al
 * resto de la geometria; subio aqui el 24/09/2026 porque el borrador
 * s_fat[] se declara antes y lo necesita.
 *
 * 02/10/2026: ERA 4096 Y SE QUEDABA CORTO, y el usuario lo noto de la peor
 * manera posible: soldo un W25Q64, formateo los 7 MB con lo que propone
 * Windows por su cuenta -clusters de 2048- y la radio dijo que no.
 * Con 3569 clusters la FAT mide 6144 bytes y no cabia en el borrador.
 *
 * El numero nuevo no se ha elegido "por si acaso", sale del formato:
 * una FAT12 no puede tener mas de 4084 clusters -a partir de ahi ES una
 * FAT16, por definicion-, o sea 4086 entradas contando las dos
 * reservadas, o sea 6129 bytes. 6144 son 4096 entradas justas: MAS QUE
 * CUALQUIER FAT12 QUE PUEDA EXISTIR. Asi que esto ya no es un tope que
 * algun dia haya que volver a subir; es el techo del formato.
 *
 * Cuesta 2 kB de .bss. La alternativa era leer la FAT a trozos en los
 * siete sitios que la recorren, y siete sitios con aritmetica de
 * ventanas es exactamente donde se cuela el fallo que corrompe el
 * volumen por donde entra el firmware.
 */
#define FAT_BYTES_MAX       6144U

/*
 * FORCED -O0, same uncalibrated-NOP-loop reasoning as i2c_bitbang.c's
 * delay_i2c() and touch.c's own delay_us_approx() - see either of
 * those comments for the full story. This is a separate copy rather
 * than sharing touch.c's (which is static to that file) - trivial
 * function, not worth exposing a cross-file dependency for.
 */
__attribute__((optimize("O0")))
static void delay_us_approx(uint32_t us)
{
    volatile uint32_t i;
    for (i = 0; i < us * 20U; i++) {
        __NOP();
    }
}

static inline void f_clk(uint8_t level)
{
    gpio_bit_write(F_SCLK_PORT, F_SCLK_PIN, level ? SET : RESET);
}

static inline void f_mosi(uint8_t level)
{
    gpio_bit_write(F_MOSI_PORT, F_MOSI_PIN, level ? SET : RESET);
}

static inline uint8_t f_miso(void)
{
    return (gpio_input_bit_get(F_MISO_PORT, F_MISO_PIN) == SET) ? 1U : 0U;
}

static inline void f_cs(uint8_t level)
{
    gpio_bit_write(F_CS_PORT, F_CS_PIN, level ? SET : RESET);
}

/* Full-duplex byte transfer, SPI mode 0, MSB first - same bit-bang
 * idiom (MOSI set up while CLK is low, sampled by the slave on the
 * rising edge, MISO sampled by us right around that same rising edge)
 * as touch.c's xpt2046_transfer(), which is already hardware-
 * confirmed to work correctly on this exact GPIOB bus - reused here
 * rather than re-deriving the timing from scratch. Standard SPI NOR
 * flash chips are far more forgiving of exact sample timing than the
 * XPT2046 is, and at this bit-banged rate (~1us/edge, microseconds
 * per bit vs. these chips' typical tens-of-MHz SCLK ratings) there is
 * enormous timing margin either way. */
#ifdef CARGADOR_ARRANQUE
/*
 * EN EL CARGADOR, ESTE BUS VA POR HARDWARE - 01/10/2026.
 *
 * Y la causa es esta funcion. A pelo por las patas son unos 2 us por bit,
 * o sea 16 us por byte: **un sector de 512 bytes tarda 8,2 ms**. La clase
 * de almacenamiento del USB llama a disco_lee() desde la INTERRUPCION del
 * USB, asi que durante esos 8,2 ms el USB no atiende a nada. Y Windows no
 * lee de sector en sector: pide bloques de 8 a 64, o sea entre 65 y 500 ms
 * dentro de la interrupcion. El host da el dispositivo por muerto y lo
 * suelta. "Aparece un instante y luego nada" es justo eso.
 *
 * El de serie no tiene el problema porque usa el SPI por hardware: en
 * 0x08001E56 configura PB3, PB4 y PB5 en funcion alternativa 5, que es
 * SPI0. Son exactamente nuestros tres pines.
 *
 * Aqui se hace igual, y SOLO en el cargador. La aplicacion se queda con el
 * bus a patadas porque alli lo comparte con el tactil (ver la cabecera de
 * este fichero), y eso es lo que no se puede romper. El cargador no usa el
 * tactil, asi que no hay nada que compartir.
 *
 * SPI0 cuelga del APB2, que con el reloj del cargador a 192 MHz son 96.
 * Con divisor 8 salen 12 MHz: 24 veces mas rapido que a patadas, y muy por
 * debajo de los 50 MHz que admite el W25Q16 leyendo con el comando 0x03.
 * Un sector pasa de 8,2 ms a 0,34.
 */
/*
 * CON TOPE, Y AQUI IMPORTA MAS QUE EN NINGUN SITIO - 08/10/2026.
 *
 * Las dos esperas de abajo no tenian salida. Este camino lo recorre el
 * CARGADOR en TODOS los arranques -busca update.bin en la flash SPI-, asi
 * que si SPI0 no contesta -no quedo habilitado, un chip que no responde, un
 * cable- la radio no se reinicia ni avisa: se queda con la pantalla negra
 * para siempre, antes de pintar nada. Es el peor sitio posible para un
 * bucle sin salida, porque no deja ni rastro.
 *
 * Con tope, un byte perdido se convierte en un 0xFF, la cabecera de
 * update.bin no cuadra, y el cargador sigue su camino y ARRANCA LA
 * APLICACION, que es infinitamente mejor que no arrancar.
 *
 * Mismo numero y mismo razonamiento que BATTERY_EOC_VUELTAS.
 */
#define SPI_FLAG_VUELTAS  100000UL

static uint8_t spi_xfer_byte(uint8_t out)
{
    uint32_t guard = SPI_FLAG_VUELTAS;

    while ((RESET == spi_i2s_flag_get(SPI0, SPI_FLAG_TBE)) && (guard != 0U)) {
        guard--;
    }
    if (guard == 0U) { return 0xFFU; }

    spi_i2s_data_transmit(SPI0, (uint16_t)out);

    guard = SPI_FLAG_VUELTAS;
    while ((RESET == spi_i2s_flag_get(SPI0, SPI_FLAG_RBNE)) && (guard != 0U)) {
        guard--;
    }
    if (guard == 0U) { return 0xFFU; }

    return (uint8_t)spi_i2s_data_receive(SPI0);
}
#else
/*
 * ============================================================================
 * EL BUS DE LA FLASH IBA A 600 kHz PORQUE EL RETARDO ERA PARA OTRO CHIP
 * ============================================================================
 * 05/10/2026.
 *
 * Antes de bajar la resolucion conviene mirar por que tarda. Una captura son
 * 768.000 bytes, y a este bus le costaban unos 16 microsegundos por BYTE: la
 * mitad de los veinticinco segundos se iban solo en mover bits.
 *
 * Y ese retardo no es del W25Q: es heredado. Estos tres pines los comparten
 * la flash y el tactil (ver la cabecera de este fichero), el tactil es un
 * XPT2046 que no admite mas de 2 MHz, y de ahi salio el microsegundo por
 * flanco. Pero el XPT2046 lo clavan los retardos de touch.c, que son suyos.
 * Al W25Q le sobran: admite 50 MHz leyendo con el comando 0x03 y 104 con el
 * rapido. Dicho de otra forma, la flash llevaba toda la vida yendo ochenta
 * veces mas despacio de lo que puede por una limitacion de su vecino.
 *
 * Lo que manda ahora es s_rapido. Sin retardo ninguno, lo que tarda un bit es
 * lo que tardan cuatro escrituras a un registro de GPIO: del orden de 100 ns,
 * o sea unos 10 MHz. Los pines pasan a 50 MHz de pendiente (estaban a 2, que
 * es lo que pedia el tactil) porque a esa velocidad un flanco lento ya no es
 * un flanco.
 *
 * Y NO SE DA POR BUENO: se comprueba. spi_flash_init() lee el identificador
 * del chip y un sector entero despacio, lo vuelve a leer deprisa, y compara.
 * Si no cuadra -cableado, otro chip, otra placa- se queda despacio para
 * siempre y lo dice en la ventana de informacion. Un bus que se equivoca en
 * un bit corrompe el volumen entero, asi que esto no es un adorno: es la
 * condicion para poder tocarlo.
 */
static uint8_t s_rapido;          /* 0 = el de siempre, 1 = sin retardo */

static uint8_t spi_xfer_byte(uint8_t out)
{
    uint8_t i;
    uint8_t in = 0U;

    if (s_rapido) {
        for (i = 0; i < 8U; i++) {
            f_mosi((out & 0x80U) ? 1U : 0U);
            out = (uint8_t)(out << 1);
            f_clk(1);
            in = (uint8_t)((in << 1) | f_miso());
            f_clk(0);
        }
        return in;
    }

    for (i = 0; i < 8U; i++) {
        f_mosi((out & 0x80U) ? 1U : 0U);
        out = (uint8_t)(out << 1);
        delay_us_approx(1);
        f_clk(1);
        in = (uint8_t)((in << 1) | f_miso());
        delay_us_approx(1);
        f_clk(0);
    }
    return in;
}

uint8_t spi_flash_bus_rapido(void)
{
    return s_rapido;
}
#endif

/* Quien tiene cogido cada borrador comun. Ver borrador_coge(), mucho mas
 * abajo; viven aqui arriba porque spi_flash_init() los suelta. */
static uint8_t  s_borrador_cogido[2];

void spi_flash_init(void)
{
    /*
     * LOS BORRADORES, SUELTOS - 30/10/2026.
     *
     * En la radio esto es un adorno: un apagon pone .bss a cero y nadie
     * los tiene cogidos al arrancar. Pero inicializar quiere decir "aqui
     * no hay nadie dentro", y el banco del apagon (sim/apagon.c) corta la
     * corriente en mitad de una escritura y vuelve a entrar por aqui: sin
     * esto, el borrador se queda cogido para siempre y lo que falla
     * despues no se parece en nada a su causa.
     */
    s_borrador_cogido[0] = 0U;
    s_borrador_cogido[1] = 0U;

    rcu_periph_clock_enable(RCU_GPIOB);

    /* SCLK/MOSI/MISO: same mode/speed touch_init() already configures
     * these pins with - see this file's header comment for why
     * reconfiguring them again here is harmless. */
#ifdef CARGADOR_ARRANQUE
    /* Los mismos tres pines, pero en alternativa 5 = SPI0, igual que el
     * cargador de serie (0x08001E56 del boot.bin). Ver spi_xfer_byte(). */
    {
        uint32_t pines = F_SCLK_PIN | F_MISO_PIN | F_MOSI_PIN;
        spi_parameter_struct cfg;

        rcu_periph_clock_enable(RCU_SPI0);
        gpio_mode_set(GPIOB, GPIO_MODE_AF, GPIO_PUPD_NONE, pines);
        gpio_output_options_set(GPIOB, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, pines);
        gpio_af_set(GPIOB, GPIO_AF_5, pines);

        spi_i2s_deinit(SPI0);
        spi_struct_para_init(&cfg);
        cfg.trans_mode           = SPI_TRANSMODE_FULLDUPLEX;
        cfg.device_mode          = SPI_MASTER;
        cfg.frame_size           = SPI_FRAMESIZE_8BIT;
        /* Modo 0: reposo en bajo, muestreo en el primer flanco. Es el que
         * imitaba el bit-bang y el que quiere el W25Q16. */
        cfg.clock_polarity_phase = SPI_CK_PL_LOW_PH_1EDGE;
        cfg.nss                  = SPI_NSS_SOFT;   /* el CS es PB6, a mano */
        cfg.prescale             = SPI_PSC_8;      /* 96/8 = 12 MHz */
        cfg.endian               = SPI_ENDIAN_MSB;
        spi_init(SPI0, &cfg);
        spi_enable(SPI0);
    }
#else
    /* 50 MHz de pendiente y no 2: a 2 MHz un flanco de reloj de 100 ns sale
     * redondeado y el chip no ve un flanco, ve una rampa. Es un ajuste de
     * VELOCIDAD DE SUBIDA, no de tension ni de corriente, asi que al tactil
     * -que comparte estos pines y los clava a su propio ritmo- no le cambia
     * nada. Ver spi_xfer_byte(). */
    gpio_mode_set(F_SCLK_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, F_SCLK_PIN);
    gpio_output_options_set(F_SCLK_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, F_SCLK_PIN);
    gpio_mode_set(F_MOSI_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, F_MOSI_PIN);
    gpio_output_options_set(F_MOSI_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, F_MOSI_PIN);
    gpio_mode_set(F_MISO_PORT, GPIO_MODE_INPUT, GPIO_PUPD_NONE, F_MISO_PIN);
#endif

    /* This chip's OWN chip-select (PB6) - deselect FIRST, before
     * anything else on this shared bus, same defensive ordering
     * touch_init() uses for its own CS. */
    gpio_mode_set(F_CS_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, F_CS_PIN);
    gpio_output_options_set(F_CS_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_2MHZ, F_CS_PIN);
    f_cs(1);
#ifndef CARGADOR_ARRANQUE
    f_clk(0);
    f_mosi(0);
#endif

#ifndef CARGADOR_ARRANQUE
    /*
     * Y AHORA SE INTENTA IR DEPRISA, COMPROBANDOLO. Ver spi_xfer_byte().
     *
     * La prueba es la que de verdad importa: leer DATOS, no solo el
     * identificador. Un bus al limite falla primero en los bytes largos
     * -donde el reloj va seguido- y no en los tres bytes del JEDEC, que
     * llevan un hueco de seleccion delante.
     *
     * Se lee el sector cero despacio, se hace su suma, se lee deprisa y se
     * compara. El sector cero es el de arranque del volumen FAT: existe
     * siempre y no se escribe aqui, asi que leerlo dos veces no cuesta nada
     * y no puede estropear nada.
     */
    {
        spi_flash_jedec_id_t id_lento, id_rapido;
        uint32_t suma_lenta = 0U, suma_rapida = 0U;
        uint16_t i;
        uint8_t  trozo[64];
        uint16_t p;

        s_rapido = 0U;
        spi_flash_read_jedec_id(&id_lento);
        for (p = 0U; p < 4096U; p += (uint16_t)sizeof trozo) {
            spi_flash_read(p, trozo, sizeof trozo);
            for (i = 0U; i < (uint16_t)sizeof trozo; i++) {
                suma_lenta = (suma_lenta * 31U) + trozo[i];
            }
        }

        s_rapido = 1U;
        spi_flash_read_jedec_id(&id_rapido);
        for (p = 0U; p < 4096U; p += (uint16_t)sizeof trozo) {
            spi_flash_read(p, trozo, sizeof trozo);
            for (i = 0U; i < (uint16_t)sizeof trozo; i++) {
                suma_rapida = (suma_rapida * 31U) + trozo[i];
            }
        }

        if (suma_lenta != suma_rapida
            || id_lento.manufacturer_id != id_rapido.manufacturer_id
            || id_lento.memory_type     != id_rapido.memory_type
            || id_lento.capacity_code   != id_rapido.capacity_code) {
            s_rapido = 0U;
            debug_print("spi_flash: el bus rapido no cuadra - se queda despacio\n");
        } else {
            debug_print("spi_flash: bus rapido comprobado y puesto\n");
        }
    }
#endif

    debug_print("spi_flash_init: done (bus shared with touch - see header comment)\n");
}

void spi_flash_read_jedec_id(spi_flash_jedec_id_t *out)
{
    f_cs(0);
    delay_us_approx(1);
    (void)spi_xfer_byte(CMD_JEDEC_ID);
    out->manufacturer_id = spi_xfer_byte(0x00U);
    out->memory_type     = spi_xfer_byte(0x00U);
    out->capacity_code   = spi_xfer_byte(0x00U);
    f_cs(1);
}

/*
 * EL NUMERO DE SERIE DEL CHIP - 02/10/2026.
 *
 * Pedido por el usuario. Lo tiene: los W25Q llevan un identificador de 64 bits grabado
 * en fabrica, distinto en cada unidad, y se pide con el comando 0x4B. No
 * es el JEDEC -ese dice el MODELO, y dos chips iguales contestan lo mismo-.
 *
 * El protocolo es 0x4B, CUATRO bytes de relleno y luego los ocho del
 * numero. Los cuatro de relleno no son opcionales ni son "por si acaso":
 * el chip no empieza a sacar el identificador hasta el pulso 32.
 *
 * Devuelve 0 si lo que contesta son ocho bytes todos iguales (0x00 o
 * 0xFF), que es lo que sale de un chip que no conoce el comando: el bus
 * se queda flotando o a cero y la respuesta no significa nada. Mejor
 * decir que no lo dice que enseñar dieciseis efes como si fueran un
 * numero de serie.
 */
uint8_t spi_flash_unique_id(uint8_t out[8])
{
    uint8_t i, iguales = 1U;

    f_cs(0);
    delay_us_approx(1);
    (void)spi_xfer_byte(CMD_UNIQUE_ID);
    for (i = 0U; i < 4U; i++) { (void)spi_xfer_byte(0x00U); }
    for (i = 0U; i < 8U; i++) { out[i] = spi_xfer_byte(0x00U); }
    f_cs(1);

    for (i = 1U; i < 8U; i++) {
        if (out[i] != out[0]) { iguales = 0U; break; }
    }
    return (iguales && (out[0] == 0x00U || out[0] == 0xFFU)) ? 0U : 1U;
}

static uint8_t spi_read_status1(void);
static uint8_t s_async_phase_es_reposo(void);

/*
 * ======================================================================
 * Y NO SE LEE EL CHIP MIENTRAS PROGRAMA - 24/10/2026.
 * ======================================================================
 *
 * Encontrado en la revision a fondo pedida por el usuario.
 *
 * La regla la tenia escrita icao24_db.c -"el chip ignora las lecturas
 * mientras programa o borra"- y la cumplia EL SOLO. Los demas lectores no:
 * la ventana del mapa, los nombres de las emisoras, los rotulos del
 * espectro, la zona alta. Y esos corren en el bucle principal, en cada
 * cuadro.
 *
 * El guardado asincrono deja el chip ocupado ENTRE llamadas a su poll: manda
 * el borrado de 4 kB y vuelve, y el chip tarda unos 45 ms por dentro. Durante
 * ese rato -y durante los dieciseis programados de pagina que vienen detras-
 * cualquier lectura le manda un 0x03 a un chip que solo acepta leer el
 * estado. Lo que devuelve no son los bytes del mapa ni los de la lista de
 * emisoras: es una ventana de costas inventadas, o un nombre que no es.
 *
 * LO QUE SE HACE, Y LO QUE CUESTA, dicho sin adornos. Antes de leer, si hay
 * un guardado a medias, se espera a que el chip quede libre. No es gratis:
 * el borrado son 45 ms y ahi se pierde un cuadro. Pero pasa UNA VEZ por
 * guardado -y un guardado son tres segundos despues de soltar el mando-, y
 * la alternativa es enseñar datos falsos sin avisar.
 *
 * LO QUE NO SE HACE: esperar siempre. Sin guardado a medias esto es una
 * comparacion de un entero y no toca el bus. El camino normal de la radio
 * -que es leer de una flash que no esta haciendo nada- no paga nada.
 *
 * EL PLAZO, CON EL MISMO PATRON QUE spi_wait_busy() Y POR UN MOTIVO.
 *
 * El primer intento de esto contaba VUELTAS DE BUCLE sin retardo dentro -
 * veinte mil-, dando por hecho que eran de sobra. No lo eran: con el bus
 * rapido una mirada al registro de estado son unos tres microsegundos, o
 * sea que el plazo salia de unos SESENTA MILISEGUNDOS, y la hoja de
 * caracteristicas de este chip da el borrado de un sector de 4 kB en 45 ms
 * TIPICOS y 400 ms de MAXIMO. El plazo quedaba por debajo del maximo por un
 * factor de siete: justo en el ejemplar lento -el que mas falta hace- se
 * agotaba y se leia igual, que es lo que esto venia a evitar, y encima en
 * silencio.
 *
 * Asi que se cuenta con un retardo dentro, igual que spi_wait_busy() cuatro
 * funciones mas abajo, y entonces el tope SI es tiempo: 100 us por vuelta y
 * 8.000 vueltas son 0,8 segundos, el doble del peor borrado de la hoja. Si
 * no se libera en eso es que algo va mal de verdad, y salir y leer lo que
 * haya es menos malo que quedarse aqui para siempre: en esta radio un
 * cuelgue no reinicia solo.
 */
static void espera_chip_libre(void)
{
    uint32_t vueltas = 0UL;

    if (s_async_phase_es_reposo()) { return; }
    while ((spi_read_status1() & 0x01U) != 0U) {
        delay_us_approx(100);
        if (++vueltas > 8000UL) { break; }
    }
}

void spi_flash_read(uint32_t addr, uint8_t *buf, uint32_t len)
{
    uint32_t i;

    espera_chip_libre();
    f_cs(0);
    delay_us_approx(1);
    (void)spi_xfer_byte(CMD_READ);
    (void)spi_xfer_byte((uint8_t)(addr >> 16));
    (void)spi_xfer_byte((uint8_t)(addr >> 8));
    (void)spi_xfer_byte((uint8_t)(addr));
    for (i = 0; i < len; i++) {
        buf[i] = spi_xfer_byte(0x00U);
    }
    f_cs(1);
}

/* --- write support --------------------------------------------------
 * See spi_flash.h's WRITE support comment for the erase-before-write
 * mechanics this is all built around. */

static void spi_write_enable(void)
{
    f_cs(0);
    delay_us_approx(1);
    (void)spi_xfer_byte(CMD_WRITE_ENABLE);
    f_cs(1);
}

static uint8_t spi_read_status1(void)
{
    uint8_t s;

    f_cs(0);
    delay_us_approx(1);
    (void)spi_xfer_byte(CMD_READ_STATUS1);
    s = spi_xfer_byte(0x00U);
    f_cs(1);
    return s;
}

/* Status register bit 0 (BUSY/WIP) stays set for the whole duration of
 * an erase or program cycle - typically tens of ms for a 4KB erase,
 * sub-ms for a 256-byte program on real W25Q hardware, but there's no
 * universal guarantee, so this polls rather than using a fixed delay.
 * Guarded against a genuinely stuck chip (wiring fault, wrong opcode
 * for this specific part) rather than hanging forever. */
static void spi_wait_busy(void)
{
    uint32_t guard = 0U;

    while ((spi_read_status1() & 0x01U) != 0U) {
        delay_us_approx(100);
        guard++;
        if (guard > 100000U) { /* ~10s worst case - bail rather than hang the whole radio forever */
            debug_print("spi_flash: spi_wait_busy() gave up after ~10s - chip stuck or not responding?\n");
            break;
        }
    }
}

void spi_flash_sector_erase_4k(uint32_t addr)
{
    spi_write_enable();
    f_cs(0);
    delay_us_approx(1);
    (void)spi_xfer_byte(CMD_SECTOR_ERASE_4K);
    (void)spi_xfer_byte((uint8_t)(addr >> 16));
    (void)spi_xfer_byte((uint8_t)(addr >> 8));
    (void)spi_xfer_byte((uint8_t)(addr));
    f_cs(1);
    spi_wait_busy();
}

void spi_flash_page_program(uint32_t addr, const uint8_t *data, uint32_t len)
{
    uint32_t i;

    spi_write_enable();
    f_cs(0);
    delay_us_approx(1);
    (void)spi_xfer_byte(CMD_PAGE_PROGRAM);
    (void)spi_xfer_byte((uint8_t)(addr >> 16));
    (void)spi_xfer_byte((uint8_t)(addr >> 8));
    (void)spi_xfer_byte((uint8_t)(addr));
    for (i = 0; i < len; i++) {
        (void)spi_xfer_byte(data[i]);
    }
    f_cs(1);
    spi_wait_busy();
}

/* Send-only (no write-enable-then-wait) half of a page program - used
 * by the async block writer below, which needs to issue the command
 * and then return to the caller immediately instead of blocking on
 * spi_wait_busy(). Always exactly FLASH_PAGE_SIZE bytes (unlike
 * spi_flash_page_program()'s variable len) since that is the only
 * size the async path ever uses. */
static void spi_page_program_send(uint32_t addr, const uint8_t *data)
{
    uint32_t i;

    spi_write_enable();
    f_cs(0);
    delay_us_approx(1);
    (void)spi_xfer_byte(CMD_PAGE_PROGRAM);
    (void)spi_xfer_byte((uint8_t)(addr >> 16));
    (void)spi_xfer_byte((uint8_t)(addr >> 8));
    (void)spi_xfer_byte((uint8_t)(addr));
    for (i = 0; i < FLASH_PAGE_SIZE; i++) {
        (void)spi_xfer_byte(data[i]);
    }
    f_cs(1);
}

/*
 * ¿ESTE BLOQUE YA ESTA BORRADO? - 05/10/2026.
 *
 * Un borrado de sector son unos 45 ms de los 130 que cuesta escribir un
 * bloque, y una captura de pantalla son 189 bloques: ocho segundos y medio
 * solo borrando. Pero un bloque que ya esta a 0xFF no hace falta borrarlo -
 * programar solo puede bajar bits, y eso es exactamente lo que garantiza un
 * borrado-. Y en un pendrive con sitio libre, los bloques que se reservan
 * estan a 0xFF casi siempre.
 *
 * Se sale en el PRIMER byte que no sea 0xFF, asi que en un bloque usado
 * esto cuesta una lectura de 64 bytes y ya. Solo paga la lectura entera
 * cuando de verdad se va a ahorrar el borrado.
 *
 * Es seguro por construccion: si contesta que si y se equivocara, lo que
 * saldria es un bloque con bits de mas a cero, y eso lo caza el CRC de
 * quien lo lea. Pero no puede equivocarse: 0xFF en los 4.096 bytes ES
 * estar borrado.
 */
static uint8_t bloque_ya_borrado(uint32_t addr)
{
    uint8_t  t[64];
    uint32_t off;
    uint16_t i;

    for (off = 0U; off < FLASH_SECTOR_SIZE; off += (uint32_t)sizeof t) {
        spi_flash_read(addr + off, t, (uint32_t)sizeof t);
        for (i = 0U; i < (uint16_t)sizeof t; i++) {
            if (t[i] != 0xFFU) { return 0U; }
        }
    }
    return 1U;
}

/*
 * BORRAR DE 64 kB EN 64 kB - 05/10/2026.
 *
 * Los 10 s eran 189 bloques a 53 ms, y 45 de esos 53 son el borrado del
 * sector: OCHO SEGUNDOS Y MEDIO borrando y uno y medio escribiendo. Y no
 * es el bus -ese ya va rapido- sino el chip: un sector de 4 kB tarda 45 ms
 * TIPICOS en borrarse, por dentro, y durante ese rato no se puede hacer
 * otra cosa con el.
 *
 * Pero el borrado no cuesta por byte, cuesta por operacion: el MISMO chip
 * borra 64 kB de golpe en 150 ms. Dieciseis sectores sueltos son 720 ms;
 * el bloque entero, 150. Casi cinco veces menos por la misma superficie.
 *
 * Asi que la captura ya no borra bloque a bloque segun escribe: borra TODA
 * la zona reservada antes de empezar, en trozos lo mas grandes que quepan,
 * y luego solo programa. 768 kB son once o doce borrados de 64 kB mas los
 * sectores sueltos de los dos bordes, porque la zona no tiene por que
 * empezar ni acabar en un limite de 64 kB.
 *
 * EL BORDE ES LO QUE IMPORTA Y POR ESO NO SE REDONDEA: un borrado de 64 kB
 * se lleva por delante los 64 kB enteros, y si la zona reservada empieza a
 * la mitad de uno, la otra mitad es de otro fichero. Por eso un trozo
 * grande solo se usa cuando CABE ENTERO dentro de lo nuestro, y los bordes
 * van sector a sector.
 */
static const struct {
    uint32_t tam;
    uint8_t  cmd;
} k_borra[] = {
    { 65536U, CMD_BLOCK_ERASE_64K },
    {  4096U, CMD_SECTOR_ERASE_4K },
};

static void borrado_manda(uint8_t cmd, uint32_t addr)
{
    spi_write_enable();
    f_cs(0);
    delay_us_approx(1);
    (void)spi_xfer_byte(cmd);
    (void)spi_xfer_byte((uint8_t)(addr >> 16));
    (void)spi_xfer_byte((uint8_t)(addr >> 8));
    (void)spi_xfer_byte((uint8_t)(addr));
    f_cs(1);
    spi_wait_busy();
}

/* ¿Esta ya a 0xFF toda esta zona? Se sale en el primer byte que no lo
 * este, asi que en una zona usada cuesta una lectura de 64 bytes. Solo
 * paga la lectura entera cuando de verdad se va a ahorrar el borrado -y
 * leer 64 kB rapido son unos 26 ms contra los 150 del borrado-. */
static uint8_t zona_ya_borrada(uint32_t addr, uint32_t tam)
{
    uint8_t  t[64];
    uint32_t off;
    uint16_t i;

    for (off = 0U; off < tam; off += (uint32_t)sizeof t) {
        spi_flash_read(addr + off, t, (uint32_t)sizeof t);
        for (i = 0U; i < (uint16_t)sizeof t; i++) {
            if (t[i] != 0xFFU) { return 0U; }
        }
    }
    return 1U;
}

uint8_t spi_flash_borrado_paso(uint32_t *cursor, uint32_t fin)
{
    uint32_t a;
    uint8_t  k;

    if (cursor == 0 || *cursor >= fin) { return 0U; }

    /*
     * HACIA ARRIBA, NUNCA HACIA ABAJO. 20/10/2026.
     *
     * *** Aqui ponia `a = *cursor & ~(SECTOR-1)`, o sea REDONDEAR HACIA
     * ABAJO. Y eso borra POR DEBAJO del cursor: memoria que no es de quien
     * llama. ***
     *
     * Le borro a un usuario el CONFIG.CSV entero -1.536 bytes a 0xFF, con
     * su entrada de directorio intacta, que es la firma inconfundible de
     * un borrado de sector por direccion-.
     *
     * Por que no saltaba a la vista: todo lo que llamaba a esto hasta hoy
     * trabajaba sobre zonas alineadas a 4 kB, asi que el redondeo no movia
     * nada. Pero una reserva de fichero empieza donde empiece su CLUSTER, y
     * la zona de datos de un volumen formateado por Windows no tiene por
     * que caer en un limite de 4 kB. Con la reserva desalineada, el
     * redondeo hacia abajo se sale por el principio - y si ademas ese
     * limite inferior cae en un multiplo de 64 kB, se lleva SESENTA Y
     * CUATRO KILOBYTES del vecino de un golpe.
     *
     * Redondeando hacia arriba no se puede salir: lo que quede por debajo
     * del primer limite simplemente no se borra, y quien escriba ahi usara
     * su camino normal, que lee, borra y reescribe el sector entero sin
     * tocar lo de al lado.
     */
    a = (*cursor + (uint32_t)(FLASH_SECTOR_SIZE - 1U))
        & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);
    if (a >= fin) { *cursor = fin; return 0U; }
    for (k = 0U; k < (uint8_t)(sizeof k_borra / sizeof k_borra[0]); k++) {
        uint32_t tam = k_borra[k].tam;

        if ((a % tam) != 0U)   { continue; }   /* no empieza en su limite */
        if ((a + tam) > fin)   { continue; }   /* se saldria de lo nuestro */
        if (!zona_ya_borrada(a, tam)) {
            borrado_manda(k_borra[k].cmd, a);
        }
        *cursor = a + tam;
        return 1U;
    }

    /* No cabe ni un sector entero: lo que queda es menos de 4 kB, que no
     * se puede borrar por separado. No deberia pasar -las reservas van por
     * bloques de 4 kB- pero si pasara, se da por hecho. */
    *cursor = fin;
    return 0U;
}

/* Programa un bloque DANDO POR HECHO que esta borrado, sin comprobarlo ni
 * borrarlo. Es para quien ya ha preparado la zona entera con
 * spi_flash_borrado_paso(): comprobar los 4.096 bytes de cada bloque otra
 * vez serian 4 ms por bloque, casi un segundo en una captura. */
void spi_flash_write_block_4k_borrado(uint32_t block_addr, const uint8_t *data4k)
{
    uint32_t off;
    uint32_t aligned = block_addr & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);

    for (off = 0U; off < FLASH_SECTOR_SIZE; off += FLASH_PAGE_SIZE) {
        spi_flash_page_program(aligned + off, data4k + off, FLASH_PAGE_SIZE);
    }
}

/*
 * ESCRIBE 4 kB EN block_addr, ESTE ALINEADO O NO. 20/10/2026.
 *
 * *** Aqui ponia `aligned = block_addr & ~(SECTOR-1)` y despues BORRABA Y
 * ESCRIBIA ese sector. O sea que con una direccion no alineada borraba el
 * sector de MAS ABAJO -hasta 4 kB del vecino- y ademas dejaba los datos
 * corridos. ***
 *
 * Es el mismo fallo que le borro el CONFIG.CSV a un usuario esta tarde, y
 * estaba tambien aqui, en el escritor principal. No habia saltado porque
 * los sitios que lo llaman con una direccion de FICHERO -la cabecera de una
 * foto de SSTV, la de una captura- estaban alineados por casualidad: lo
 * estan cuando la zona de datos del volumen empieza en un multiplo de
 * 4 kB, y eso depende de COMO LO FORMATEARA WINDOWS. En un volumen cuya
 * zona de datos no cae en ese limite, cada cierre de foto se llevaba por
 * delante un trozo del vecino.
 *
 * Ahora: si viene alineada, el camino de siempre. Si no, se parte en los
 * DOS sectores que toca y cada uno se arregla leyendo, empalmando en
 * memoria y reescribiendo, que es lo que ya hacia
 * spi_flash_block_read_modify_write() y nadie usaba aqui.
 */
void spi_flash_write_block_4k(uint32_t block_addr, const uint8_t *data4k)
{
    uint32_t off;
    uint32_t aligned = block_addr & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);
    uint32_t dentro  = block_addr - aligned;

    if (dentro != 0U) {
        uint32_t primera = FLASH_SECTOR_SIZE - dentro;

        /* Lo que cae en el sector de abajo, empalmado sin tocar el resto. */
        spi_flash_block_read_modify_write(aligned, dentro, data4k, primera);
        /* Y lo que sobra, al principio del siguiente. */
        spi_flash_block_read_modify_write(aligned + FLASH_SECTOR_SIZE, 0U,
                                          data4k + primera,
                                          FLASH_SECTOR_SIZE - primera);
        return;
    }

    if (!bloque_ya_borrado(aligned)) {
        spi_flash_sector_erase_4k(aligned);
    }
    for (off = 0U; off < FLASH_SECTOR_SIZE; off += FLASH_PAGE_SIZE) {
        spi_flash_page_program(aligned + off, data4k + off, FLASH_PAGE_SIZE);
    }
}

/* =====================================================================
 * LOS DOS BORRADORES DE 4 kB. 24/09/2026.
 * =====================================================================
 * Aqui habia SIETE buffers de 4 kB declarados dentro de funciones, o
 * sea en la PILA. El comentario que los justificaba decia que la pila
 * vive en los 64 kB del TCM y que ahi un buffer de 4 kB no molesta.
 *
 * La primera mitad era verdad. La segunda no. De esos 64 kB, el DSP y
 * el dibujo tienen apartados 61.076 bytes en variables fijas; para
 * pila quedan 4.456. Y estos buffers se anidan: al guardar los ajustes
 * la cadena real era
 *
 *   main -> tune_encoder_poll -> ajuste_accion -> settings_save_now
 *        -> spi_flash_write_or_update_file
 *        -> write_file_data_and_entry            (4.136 de marco)
 *        -> fat_write_chain
 *        -> spi_flash_block_read_modify_write    (4.120 mas)
 *
 * 10.752 bytes de pila con 4.456 disponibles. La pila se salia 6,3 kB
 * por debajo y pisaba las variables del TCM. Sin fallo, sin aviso: se
 * sobrescribia y el programa seguia. Es un candidato serio a explicar
 * el ZONAALTA.BIN que desaparecio sin que nadie lo borrara.
 *
 * COMO SE COLO: mirando el TAMANO de la region (64 kB) en vez de lo que
 * QUEDABA LIBRE en ella (4,3 kB). El mismo error exacto que el de la
 * geometria de la FAT: dar por supuesto en lugar de medir.
 *
 * LA SOLUCION. Dos borradores estaticos, uno por cada papel distinto:
 *
 *   s_sector[]  la imagen de un sector de 4 kB de la flash, para leer,
 *               modificar y volver a escribir.
 *   s_fat[]     la copia en memoria de la tabla de asignacion.
 *
 * Dos y no uno porque se anidan de verdad: reserva() tiene la FAT
 * cargada mientras llama a lo que usa el sector. Y dos y no siete
 * porque los del mismo papel NUNCA estan vivos a la vez - eso ya no es
 * una promesa, se comprueba de dos maneras:
 *
 *   1. En cada compilacion. "make comprueba" calcula el peor caso de
 *      pila del binario entero recorriendo el grafo de llamadas, y
 *      falla si no cabe. Ver tools/pila.py.
 *   2. En marcha. Cada borrador lleva un cerrojo; si alguna vez alguien
 *      lo pide estando cogido, la operacion se aborta en vez de
 *      corromper, y el contador de choques sale en la ventana de
 *      informacion. Deberia ser cero para siempre.
 *
 * COSTE: 8.192 bytes de .bss. Libres en la SRAM principal quedan
 * 11.596, asi que caben. No es gratis y es el precio correcto: 8 kB de
 * memoria fija a cambio de dejar de pisar la pila.
 */
#define BORRADOR_SECTOR  0U
#define BORRADOR_FAT     1U

static uint8_t  s_sector[FLASH_SECTOR_SIZE];
static uint8_t  s_fat[FAT_BYTES_MAX];
/* Declarados arriba, antes de spi_flash_init(), que los suelta. */
static uint16_t s_borrador_choques;

/* Devuelve 0 si el borrador ya estaba cogido: el que llama TIENE que
 * abortar, no seguir. Cada pareja coge/suelta va en la misma funcion. */
static uint8_t borrador_coge(uint8_t cual)
{
    if (s_borrador_cogido[cual]) {
        if (s_borrador_choques < 0xFFFFU) {
            s_borrador_choques++;
        }
        return 0U;
    }
    s_borrador_cogido[cual] = 1U;
    return 1U;
}

static void borrador_suelta(uint8_t cual)
{
    s_borrador_cogido[cual] = 0U;
}

/* Para la ventana de informacion: cuantas veces se pidio un borrador ya
 * cogido desde el arranque. Si esto no es 0, hay un camino nuevo que
 * anida dos usos del mismo borrador y hay que mirarlo. */
uint16_t spi_flash_choques_borrador(void)
{
    return s_borrador_choques;
}

/*
 * ESCRIBE LOS DATOS DE UN FICHERO SIN TOCAR A LOS VECINOS - 30/09/2026.
 *
 * Aqui estaban los dos fallos mas serios que ha tenido este fichero, y los
 * dos salian de la misma linea: rellenar 4 kB de 0xFF, copiar encima los
 * datos y llamar a spi_flash_write_block_4k().
 *
 * 1. SE LLEVABA POR DELANTE A LOS VECINOS. Un bloque son 4 kB, o sea OCHO
 *    clusters de 512. CONFIG.CSV ocupa tres. Los otros cinco se borraban y
 *    se reprogramaban a 0xFF en cada guardado, aunque la FAT dijera que
 *    eran de otro fichero. Reproducido con CHANNEL.CSV, que viene de
 *    fabrica en el volumen: sus 1024 bytes pasaban a 0xFF tras un solo
 *    guardado, y el guardado informaba de que habia ido bien.
 *
 *    La cabecera decia "the whole confirmed-free block becomes this file's
 *    data", y eso solo es cierto en el instante de crearlo: la FAT marca
 *    los clusters USADOS, asi que nada impide que otro tome los de al lado
 *    despues -por ejemplo copiando un fichero desde el PC por USB-.
 *    icao24_db.c ya se protegia con un relleno de 4 kB, pero era un apaño
 *    local a ese fichero.
 *
 * 2. SI EL FICHERO NO EMPEZABA EN FRONTERA DE BLOQUE, ESCRIBIA EN OTRO
 *    SITIO. spi_flash_write_block_4k() hace `& ~4095`, asi que los datos
 *    iban al PRINCIPIO del bloque y los clusters de verdad del fichero se
 *    quedaban a 0xFF. Pasa siempre que (cluster-2) % 8 != 0, o sea con
 *    probabilidad 7/8 en cuanto alguien edita o restaura CONFIG.CSV desde
 *    el PC. Y el sintoma es el peor: cada guardado dice que ha ido bien y
 *    cada arranque lee 0xFF. Ajustes perdidos en silencio.
 *
 * Esto escribe en la direccion DE VERDAD, conserva lo que haya alrededor
 * dentro de cada bloque de 4 kB, y parte el trabajo si el fichero cruza una
 * frontera. Cuesta una lectura de 4 kB mas por bloque; el borrado, que es
 * lo que de verdad tarda, ya estaba.
 */
static void escribe_datos_fichero(uint32_t addr, const uint8_t *data, uint32_t len)
{
    while (len > 0U) {
        uint32_t off = addr & (uint32_t)(FLASH_SECTOR_SIZE - 1U);
        uint32_t trozo = (uint32_t)FLASH_SECTOR_SIZE - off;

        if (trozo > len) { trozo = len; }
        spi_flash_block_read_modify_write(addr, off, data, trozo);
        addr += trozo;
        data += trozo;
        len  -= trozo;
    }
}

/* El respaldo del directorio raiz vive mas abajo, con el resto de lo que
 * necesita la geometria del volumen. Aqui solo las tres que usa
 * spi_flash_block_read_modify_write(); el porque entero esta delante de
 * respaldo_guarda(). */
static uint8_t respaldo_hace_falta(const uint8_t *bloque, uint32_t salta_off);
static uint8_t respaldo_guarda(uint32_t destino, const uint8_t *contenido4k);
static void    respaldo_anula(void);
static uint8_t respaldo_es_raiz(uint32_t block_addr);

/* Donde esta RESPALDO.BIN, en bytes del chip. 0 = no se sabe todavia o no
 * hay. Viven aqui arriba porque spi_flash_geo_olvida() las borra y esa
 * esta antes en el fichero que el resto del respaldo. */
static uint32_t s_respaldo_addr;
static uint8_t  s_respaldo_mirado;

void spi_flash_block_read_modify_write(uint32_t any_addr_in_block,
                                        uint32_t modify_offset_in_block,
                                        const uint8_t *new_bytes,
                                        uint32_t new_len)
{
    /* Ver el comentario gordo de arriba: esto era un uint8_t de 4 kB en
     * la pila y por eso la pila se salia. Ahora es el borrador comun. */
    uint32_t block_addr = any_addr_in_block & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);
    uint32_t i;

    /*
     * QUE NO SE SALGA DEL BORRADOR - 02/10/2026. Esto escribe en
     * s_sector[modify_offset_in_block + i] sin mirar, y el que llama pone
     * los dos numeros a mano. Mientras el area de datos empezaba siempre
     * en frontera de 4 kB nadie se pasaba; al admitir volumenes donde no
     * es asi, un trozo a caballo de dos bloques si se pasaria, y se
     * llevaria por delante lo que haya detras del borrador en .bss.
     * Los que pueden cruzar frontera pasan ahora por
     * escribe_datos_fichero(), que parte el trabajo; esto es la red por
     * si queda alguno sin convertir, y se queja en vez de callarse.
     */
    if ((modify_offset_in_block + new_len) > (uint32_t)FLASH_SECTOR_SIZE) {
        debug_print("spi_flash_block_read_modify_write: el trozo se sale del bloque - recortado\n");
        if (modify_offset_in_block >= (uint32_t)FLASH_SECTOR_SIZE) { return; }
        new_len = (uint32_t)FLASH_SECTOR_SIZE - modify_offset_in_block;
    }

    if (!borrador_coge(BORRADOR_SECTOR)) {
        return;
    }
    spi_flash_read(block_addr, s_sector, FLASH_SECTOR_SIZE);
    for (i = 0U; i < new_len; i++) {
        s_sector[modify_offset_in_block + i] = new_bytes[i];
    }
    /*
     * ==================================================================
     * Y SI ESTO ES EL DIRECTORIO RAIZ, CON RED - 30/10/2026.
     * ==================================================================
     *
     * La linea de abajo BORRA 4 kB y los vuelve a grabar. Entre una cosa
     * y la otra hay unas decenas de milisegundos en los que el bloque no
     * existe, y en esos 4 kB caben 128 entradas de directorio que son de
     * otros ficheros. Un usuario apago la radio justo ahi y perdio 124
     * nombres; la imagen de su disco esta contada entera delante de
     * respaldo_guarda().
     *
     * Asi que antes de borrar se guarda lo que va a quedar, y despues se
     * anula la copia. Si la corriente se va en medio, el arranque
     * siguiente lo repara -ver spi_flash_respaldo_repara()-.
     *
     * Solo para el directorio, y solo si hay entradas ajenas que perder:
     * en un disco recien formateado esto no cuesta nada. Y si no hay
     * donde guardar la copia, se sigue igual que antes: sin red, pero sin
     * romper nada.
     */
    {
        uint8_t con_red = 0U;

        if (respaldo_es_raiz(block_addr) &&
            respaldo_hace_falta(s_sector, modify_offset_in_block)) {
            con_red = respaldo_guarda(block_addr, s_sector);
        }
        spi_flash_write_block_4k(block_addr, s_sector);
        if (con_red) { respaldo_anula(); }
    }
    borrador_suelta(BORRADOR_SECTOR);
}

/* Copies up to (out_size-1) bytes from a raw (non-null-terminated)
 * buffer region into a null-terminated string, replacing anything
 * outside printable ASCII with '.' - for dumping boot-sector text
 * fields (OEM name, FAT type string) that may not actually contain
 * text at all if this isn't really a FAT volume, without risking
 * debug_print() running off the end of raw flash contents looking for
 * a '\0' that isn't there. */
static void ascii_field_to_str(const uint8_t *src, uint8_t len, char *out, uint8_t out_size)
{
    uint8_t i;
    uint8_t n = (uint8_t)((len < (uint8_t)(out_size - 1U)) ? len : (uint8_t)(out_size - 1U));

    for (i = 0; i < n; i++) {
        uint8_t c = src[i];
        out[i] = ((c >= 0x20U) && (c < 0x7FU)) ? (char)c : '.';
    }
    out[n] = '\0';
}

void spi_flash_probe_dump(void)
{
    spi_flash_jedec_id_t id;
    uint8_t sector0[512];
    char field[16];
    uint16_t bytes_per_sector;
    (void)bytes_per_sector;
    uint8_t sectors_per_cluster;
    (void)sectors_per_cluster;
    uint16_t reserved_sectors;
    (void)reserved_sectors;
    uint32_t i;

    debug_print("\n--- spi_flash_probe_dump: DIAGNOSTIC ONLY, read-only, no writes ---\n");

    spi_flash_read_jedec_id(&id);
    debug_print_hex16("  JEDEC manufacturer_id", id.manufacturer_id);
    debug_print_hex16("  JEDEC memory_type", id.memory_type);
    debug_print_hex16("  JEDEC capacity_code", id.capacity_code);
    debug_print("  (0xFF/0x00 on all three usually means nothing answered - check wiring/CS before trusting anything below)\n");

    spi_flash_read(0, sector0, sizeof(sector0));

    debug_print("  --- LBA 0, first 512 bytes (possible boot sector / MBR) ---\n");

    ascii_field_to_str(&sector0[3], 8, field, sizeof(field));
    debug_print("  OEM name field (offset 3, 8 bytes): ");
    debug_print(field);
    debug_print("\n");

    bytes_per_sector    = (uint16_t)(sector0[11] | ((uint16_t)sector0[12] << 8));
    sectors_per_cluster = sector0[13];
    reserved_sectors    = (uint16_t)(sector0[14] | ((uint16_t)sector0[15] << 8));
    debug_print_dec("  bytes_per_sector (offset 11)", bytes_per_sector);
    debug_print_dec("  sectors_per_cluster (offset 13)", sectors_per_cluster);
    debug_print_dec("  reserved_sectors (offset 14)", reserved_sectors);

    if ((sector0[510] == 0x55U) && (sector0[511] == 0xAAU)) {
        debug_print("  boot signature 0x55AA at offset 510/511: PRESENT\n");
    } else {
        debug_print_hex16("  boot signature offset 510 (expected 0x55)", sector0[510]);
        debug_print_hex16("  boot signature offset 511 (expected 0xAA)", sector0[511]);
        debug_print("  -> NOT a standard boot sector, or this isn't LBA 0 of the volume\n");
    }

    ascii_field_to_str(&sector0[54], 8, field, sizeof(field));
    debug_print("  FAT12/16 type string (offset 54, 8 bytes): ");
    debug_print(field);
    debug_print("\n");
    ascii_field_to_str(&sector0[82], 8, field, sizeof(field));
    debug_print("  FAT32 type string (offset 82, 8 bytes): ");
    debug_print(field);
    debug_print("\n");

    debug_print("  --- raw hex, first 96 bytes (BPB lives in here on both FAT16 and FAT32) ---\n");
    for (i = 0; i < 96U; i++) {
        char label[16];
        (void)label;
        uint8_t n = 0U;
        uint32_t v = i;
        char tmp[6];
        uint8_t tn = 0U;

        /* Manual formatting, no sprintf - same policy as main.c's own
         * itoa (see its calib_height_ruler_draw() comment) - builds
         * "byte NN" so each hex value in the dump below is labeled
         * with its offset. */
        label[n++] = 'b'; label[n++] = 'y'; label[n++] = 't'; label[n++] = 'e'; label[n++] = ' ';
        if (v == 0U) {
            tmp[tn++] = '0';
        } else {
            while (v > 0U) { tmp[tn++] = (char)('0' + (v % 10U)); v /= 10U; }
        }
        while (tn > 0U) { label[n++] = tmp[--tn]; }
        label[n] = '\0';

        debug_print_hex16(label, sector0[i]);
    }

    debug_print("--- spi_flash_probe_dump: done ---\n\n");
}

/*
 * Root directory dump - confirmed 17/08/2026 from
 * spi_flash_probe_dump()'s output on real hardware: this chip
 * (Winbond W25Q16, JEDEC EF/40/15 - 2MB total) holds a completely
 * standard FAT12 volume at LBA 0, formatted with an ordinary tool
 * (textbook BPB, "MSDOS5.0" OEM string, "NO NAME" label) - BUT that
 * FAT12 volume's own BPB_TotSec16 field says it's only 2048 sectors =
 * 1MiB, HALF the chip's actual 2MB capacity. What (if anything) lives
 * in the other 1MiB (byte offset 0x100000-0x1FFFFF) is unknown -
 * possibly where update4.bin's raw image itself lives, entirely
 * OUTSIDE this filesystem (which would explain why a 1MiB volume was
 * enough for whatever THIS is actually for).
 *
 * This function reads that confirmed volume's FIRST root-directory
 * sector to check whether update4.bin - or anything else
 * recognizable - lives in there as a normal FAT file:
 *   root dir LBA = reserved_sectors(4) + num_fats(2)*sectors_per_fat(6)
 *               = 16
 *   root dir size = root_entries(512) * 32 bytes / 512 bytes/sector
 *                 = 32 sectors (this function only reads the first -
 *                   16 entries is plenty to see what's actually in
 *                   here; extend if a real directory turns out to
 *                   have more entries than that).
 * All numbers above are taken directly from the BPB fields
 * spi_flash_probe_dump() already printed, not re-derived here - if
 * they ever come out different on a different unit, this function's
 * LBA needs updating to match, same as any other hand-measured
 * hardware constant in this project (see e.g. touch_init()'s
 * calibration comment for the general pattern).
 *
 * Still entirely read-only - see this file's header comment.
 */
/*
 * ======================================================================
 * LA GEOMETRIA DEL VOLUMEN SE LEE, NO SE SUPONE - 24/09/2026
 * ======================================================================
 *
 * Estas cinco cifras estaban escritas a fuego, deducidas del hardware hace
 * meses. Y eran correctas... para el volumen que traia la radio de
 * fabrica. En cuanto alguien formatea el pendrive desde un PC, el sistema
 * operativo elige SU distribucion -para un volumen de 1 MB lo normal es 1
 * sector reservado en vez de 4- y entonces el codigo sigue escribiendo
 * donde dicen las constantes, que ya no es donde esta la FAT.
 *
 * Eso no avisa. No falla al formatear: falla la primera vez que la radio
 * guarda algo, y lo que se lleva por delante es el sector de arranque del
 * volumen por donde entra el firmware.
 *
 * Es el mismo fallo que llevo todo el dia cazando en otros sitios -dar algo
 * por supuesto en vez de medirlo- y lo tenia en el sitio mas peligroso de
 * todos sin verlo. FatFs, que es lo que usa el gestor de arranque, lleva
 * haciendolo bien desde siempre: lee el sector de arranque.
 *
 * ASI QUE AHORA SE LEE. Y sobre todo: SE COMPRUEBA. Este driver no sabe
 * manejar cualquier FAT12 -da por hecho sectores de 512 bytes y dos
 * copias de la FAT- asi que lo que hace es mirar si la que hay es una de
 * las que sabe. Si lo es, escribe. Si no, NO ESCRIBE y lo dice.
 *
 * El cluster SI puede ser de 512, 1024, 2048 o 4096 bytes desde el
 * 02/10/2026, que es cuando el usuario soldo un chip de 8 MB y Windows
 * eligio 2048 por su cuenta. Lo unico que se le pide es que divida al
 * bloque de borrado y que el area de datos empiece en un numero entero
 * de clusters -ver CLUSTER_ALI-.
 *
 * Un driver que se niega es reparable. Uno que corrompe en silencio, no.
 */

/* FAT_BYTES_MAX esta arriba, junto a FLASH_SECTOR_SIZE: lo necesita el
 * borrador s_fat[], que se declara antes que esto. */
#define SECTOR_BYTES        512U    /* lo unico que este driver sabe manejar */

typedef struct {
    uint8_t  vale;        /* 1 = leida y de las que sabemos manejar */
    uint16_t bps;         /* bytes por sector */
    uint8_t  spc;         /* sectores por cluster */
    uint16_t res;         /* sectores reservados = LBA de la primera FAT */
    uint8_t  nfat;        /* cuantas copias de la FAT */
    uint16_t fat_sec;     /* sectores que ocupa cada copia */
    uint16_t raiz_ent;    /* entradas del directorio raiz */
    uint32_t sectores;    /* sectores totales del volumen */
    uint32_t raiz_lba;
    uint32_t datos_lba;
    uint32_t clusters;
    uint32_t c_ali;       /* primer cluster que cae en frontera de 4 kB */
    uint8_t  porque;      /* si no vale, cual de las comprobaciones fallo */
    uint8_t  lee;         /* 1 = se puede LEER aunque no se pueda escribir */
    uint8_t  mirado;      /* 1 = ya se ha leido el sector de arranque */
} fat_geo_t;

static fat_geo_t s_geo;

static uint8_t geo_lee(void);

/* ---------------------------------------------------------------------
 * LA GEOMETRIA, IMPOSIBLE DE USAR SIN HABERLA LEIDO. 25/09/2026.
 * ---------------------------------------------------------------------
 * Ayer se metio geo_lee() -leer la distribucion real del volumen en vez de
 * darla por supuesta- en los tres caminos NUEVOS: anadir trozo, reservar y
 * recortar. Y se quedaron fuera los que ya estaban, entre ellos
 * spi_flash_write_or_update_file(), que es por donde se guardan LOS
 * AJUSTES.
 *
 * Lo que pasaba entonces: s_geo todo a ceros, DATA_CLUSTER_COUNT = 0, el
 * driver creia que el volumen no tiene ni un cluster libre y abortaba con
 * "no free block". En silencio. O sea que CONFIG.CSV no se guardaba nunca,
 * salvo que antes se hubiera entrado en alguna pantalla que si leyera la
 * geometria -y entonces funcionaba hasta apagar-. El usuario lo noto como
 * ajustes que no se guardaban, y llevaba asi desde que se introdujo
 * geo_lee().
 *
 * EL ARREGLO NO ES ANADIR LA LLAMADA EN VEINTE SITIOS: eso es exactamente
 * el error que se acaba de cometer, y el siguiente que anada una funcion lo
 * repetira. Los macros de geometria pasan a leer por AQUI, y aqui se lee el
 * volumen si todavia no se ha leido. Asi no hay forma de usar la geometria
 * sin tenerla.
 *
 * Los caminos de escritura siguen llamando a geo_lee() ellos mismos al
 * entrar, y eso NO sobra: esto la lee si falta, pero ellos la vuelven a
 * leer SIEMPRE, que es lo que hace falta cuando el volumen puede haber
 * cambiado por USB entre una operacion y la siguiente. Y ademas es lo que
 * permite fallar con un motivo claro cuando la distribucion no es de las
 * que sabemos manejar, en vez de seguir con ceros.
 */
static const fat_geo_t *geo(void)
{
    /* `vale` quiere decir "se puede escribir". Desde que leer y escribir
     * se deciden por separado (06/10/2026), un volumen legible-pero-no-
     * escribible tiene vale=0 y lee=1, y preguntar solo por `vale` volvia
     * a releer el sector de arranque en CADA llamada - 64 bytes por un bus
     * a patadas, en el bucle que recorre el directorio raiz. Se mira si ya
     * se ha mirado. */
    if (!s_geo.mirado) {
        (void)geo_lee();
    }
    return &s_geo;
}

/*
 * Por que se ha rechazado una geometria. Sale a la pantalla de Informacion,
 * asi que hay que poder distinguirlas: "no escribo" sin decir por que es lo
 * mismo que no decir nada.
 */
enum {
    GEO_OK = 0,
    GEO_SIN_LEER,     /* todavia no se ha mirado */
    GEO_NO_ES_FAT,    /* el sector 0 no tiene pinta de sector de arranque */
    GEO_SECTOR,       /* sectores que no son de 512 bytes */
    GEO_CLUSTER,      /* mas de un sector por cluster */
    GEO_COPIAS,       /* no son dos copias de la FAT */
    GEO_FAT_GRANDE,   /* mas clusters de los que cabe una FAT12 */
    GEO_FAT_CORTA,    /* la FAT declarada no da para los clusters que hay */
    GEO_DESALINEADO,  /* ningun cluster cae en frontera de bloque de borrado */
    GEO_MAS_GRANDE    /* el BPB declara mas sectores de los que tiene el disco */
};

/* Las constantes de antes, ahora mirando a lo que se leyo. Se mantienen los
 * mismos nombres a proposito: asi el resto del fichero no cambia ni una
 * linea, y lo unico que se mueve es de donde salen los numeros. */
#define FAT1_LBA            (geo()->res)
#define FAT_SECTORS         (geo()->fat_sec)
#define FAT_BYTES           ((uint32_t)geo()->fat_sec * geo()->bps)
/*
 * LO QUE DE VERDAD SE USA DE LA FAT, QUE NO ES LO MISMO - 02/10/2026.
 *
 * *** Encontrado probando que chip mas grande se le puede poner a la
 * radio: con 15 MB y clusters de 4 kB, un volumen FAT12 perfectamente
 * legal, el driver contestaba "FAT demasiado grande" y se negaba. ***
 *
 * El fallo era mio, de esta misma mañana. Dimensione el borrador por el
 * maximo que una FAT12 NECESITA -4084 clusters, 6.129 bytes- y luego
 * comprobe contra el tamaño que el volumen DECLARA. Y no son lo mismo: el
 * que formatea puede reservar mas sectores de FAT de los que hacen falta,
 * y es legal. mkfs.fat, en ese volumen, reserva 8.192 bytes para una tabla
 * que solo usa 5.750. El resto son ceros que no describen ningun cluster
 * porque no hay tantos clusters.
 *
 * Asi que lo que se mide es esto: los bytes que ocupan las entradas que
 * EXISTEN -los clusters del volumen mas las dos reservadas, a dos entradas
 * por cada tres bytes-. Eso es lo que se lee al borrador y lo que se
 * vuelca; de lo que haya detras no depende nada, y sobre todo no se toca.
 *
 * Con el tope de 4084 clusters que se comprueba en geo_lee(), esto no
 * puede pasar de 6.129 bytes NUNCA, mida lo que mida la tabla declarada.
 */
#define FAT_UTIL            ((((uint32_t)geo()->clusters + 2UL) * 3UL + 1UL) / 2UL)
#define DATA_START_SECTOR   (geo()->datos_lba)
#define DATA_CLUSTER_COUNT  (geo()->clusters)
/* Cuantos clusters entran en un bloque de borrado de 4 kB. Con clusters de
 * 512 son 8, con los de 4096 es 1. geo_lee() ya ha comprobado que la
 * division es exacta, asi que esto nunca vale cero. */
#define CLUSTER_BYTES       ((uint32_t)geo()->spc * geo()->bps)
#define CLUSTERS_PER_BLOCK  (FLASH_SECTOR_SIZE / CLUSTER_BYTES)
/* El sector donde empieza el cluster `c`. Un solo sitio, porque antes esta
 * cuenta estaba escrita a mano en ocho y todas daban por hecho spc = 1. */
#define SECTOR_DE_CLUSTER(c)  (DATA_START_SECTOR + (((uint32_t)(c) - 2UL) * geo()->spc))
/*
 * EL PRIMER CLUSTER QUE CAE EN FRONTERA DE BLOQUE DE BORRADO - 02/10/2026.
 *
 * Esto reserva de bloque en bloque: un grupo de CLUSTERS_PER_BLOCK
 * clusters seguidos que ademas ocupe un bloque de 4 kB JUSTO, porque el
 * borrado va por bloques y porque spi_flash_write_block_4k() hace
 * `& ~4095` -o sea que si el grupo no empieza en frontera, los bytes se
 * van al bloque de al lado-.
 *
 * Hasta ahora el primer cluster era SIEMPRE el 2, porque se exigia que el
 * area de datos empezara en frontera. Formateando 7 MB con lo que Windows
 * elige por su cuenta no empieza: los datos arrancan en el byte 30.720,
 * que es frontera de 2 kB y no de 4. Pero eso NO quiere decir que no haya
 * grupos alineados; quiere decir que el primero no es el cluster 2, es el
 * 3. A partir de ahi, uno de cada CLUSTERS_PER_BLOCK.
 *
 * O sea que el arreglo no es relajar la regla del borrado -eso si
 * corrompe-: es dejar de dar por hecho DONDE empieza el primer grupo. El
 * bucle de reserva es el mismo, cambiando el 2 por esto.
 */
#define CLUSTER_ALI           (geo()->c_ali)

/* El directorio raiz tambien sale del sector de arranque - ver geo_lee(). */
#define ROOT_DIR_LBA           (geo()->raiz_lba)
/* Se queda FIJO en 512: dimensiona buffers de pila y geo_lee() se niega a
 * trabajar con cualquier otro tamaño de sector. */
#define ROOT_DIR_SECTOR_BYTES  SECTOR_BYTES

/*
 * EL DIRECTORIO RAIZ ENTERO, NO SU PRIMER SECTOR - 05/10/2026.
 *
 * Y era mentira. Todos los recorridos del directorio raiz de este fichero
 * leian UN sector -dieciseis entradas- y daban por hecho que ahi se acababa
 * la raiz. Pero el sector de arranque dice cuantas entradas tiene, y lo que
 * pone Windows al formatear son 224 o 512: catorce o treinta y dos
 * sectores. Estabamos mirando una treintaidosava parte del directorio y
 * diciendo "lleno" cuando se acababa ESA.
 *
 * Con un volumen recien formateado no se notaba -los huecos caen en el
 * primer sector-, y con un volumen con historia se nota de la peor manera:
 * "directorio lleno" con un fichero dentro.
 *
 * raiz_ent sale del sector de arranque y geo_lee() ya lo lee. El minimo de
 * uno es por si un volumen raro dijera cero: mejor mirar un sector que
 * ninguno.
 */
static uint32_t raiz_sectores(void);
#define ROOT_DIR_SECTORS       raiz_sectores()
#define ROOT_DIR_BYTES         (raiz_sectores() * ROOT_DIR_SECTOR_BYTES)
/* Donde empieza la raiz en el chip. RAIZ_OFF, mas abajo, es lo mismo; vive
 * alli por historia y se deja para no tocar sus usos. */
#define RAIZ_ABS               (ROOT_DIR_LBA * ROOT_DIR_SECTOR_BYTES)

/*
 * Sectores por cluster del volumen. 0 si no se ha podido leer.
 *
 * Va aparte y no dentro de spi_flash_geometria() para no cambiarle la
 * firma a una funcion que llaman el cargador, la pantalla del arranque y
 * dos bancos. Lo necesita User/cargador.c, que recorre la cadena de
 * clusters por su cuenta.
 */
uint8_t spi_flash_spc(void)
{
    const fat_geo_t *g = geo();

    /*
     * `lee` Y NO `vale` - 08/10/2026, de la revision a fondo de ese dia.
     *
     * Esto se vio arreglando lo de que el BPB puede declarar mas sectores
     * de los que tiene el disco (ver GEO_MAS_GRANDE en geo_lee()): esa
     * comprobacion va del lado de ESCRIBIR, o sea que deja vale=0 y lee=1
     * ... y aun asi el cargador se quedaba sin poder leer el volumen.
     *
     * El motivo es este `vale`. Es un resto del dia que se partio geo_lee()
     * en dos preguntas (06/10/2026, ver su comentario gordo): se cambio
     * spi_flash_geometria_lectura() para mirar `lee` y esta se quedo
     * mirando `vale`. Y como User/cargador.c llama a las DOS y se queda con
     * la peor -"if (s_spc == 0U) { s_geo_ok = 0U; }"-, la mas estricta
     * manda: el cargador seguia exigiendo que el volumen fuera ESCRIBIBLE
     * para leerlo. O sea la misma pescadilla que se creia muerta, viva en
     * una funcion de tres lineas.
     *
     * Y el que la use es justo el que SOLO LEE: esta funcion existe para
     * cargador.c, que recorre la cadena de clusters por su cuenta y
     * necesita saber cuantos sectores tiene cada uno. Para eso basta con
     * que el volumen se pueda leer, que es lo que dice `lee`.
     */
    if (g == (const fat_geo_t *)0 || !g->lee) { return 0U; }
    return g->spc;
}

uint8_t spi_flash_geometria(uint32_t *fat1_lba, uint32_t *raiz_lba,
                            uint32_t *datos_lba, uint32_t *clusters)
{
    const fat_geo_t *g = geo();

    if (g == (const fat_geo_t *)0 || !g->vale) { return 0U; }
    if (fat1_lba)  { *fat1_lba  = g->res; }
    if (raiz_lba)  { *raiz_lba  = g->raiz_lba; }
    if (datos_lba) { *datos_lba = g->datos_lba; }
    if (clusters)  { *clusters  = g->clusters; }
    return 1U;
}


static uint32_t raiz_sectores(void)
{
    uint32_t ent = (uint32_t)geo()->raiz_ent;
    uint32_t n = (ent * 32UL + (ROOT_DIR_SECTOR_BYTES - 1UL)) / ROOT_DIR_SECTOR_BYTES;

    return (n == 0UL) ? 1UL : n;
}

void spi_flash_probe_root_dir(void)
{
    uint8_t buf[ROOT_DIR_SECTOR_BYTES];
    uint32_t i;

    debug_print("\n--- spi_flash_probe_root_dir: first root-directory sector (LBA 16) ---\n");
    spi_flash_read(ROOT_DIR_LBA * ROOT_DIR_SECTOR_BYTES, buf, sizeof(buf));

    for (i = 0; i < (sizeof(buf) / 32U); i++) {
        const uint8_t *entry = &buf[i * 32U];
        char name[13];
        (void)name;
        uint8_t n = 0U, j;
        uint16_t first_cluster;
        (void)first_cluster;
        uint32_t file_size;
        (void)file_size;

        if (entry[0] == 0x00U) {
            debug_print("  (end of directory)\n");
            break;
        }
        if (entry[0] == 0xE5U) {
            continue; /* deleted entry */
        }
        if (entry[11] == 0x0FU) {
            continue; /* long-filename fragment, not a real 8.3 entry - the short-name entry it belongs to follows separately */
        }
        if ((entry[11] & 0x08U) != 0U) {
            /* Volume label entry, not a file. */
            for (j = 0U; j < 11U; j++) { if (entry[j] != ' ') { name[n++] = (char)entry[j]; } }
            name[n] = '\0';
            debug_print("  [VOLUME LABEL] ");
            debug_print(name);
            debug_print("\n");
            continue;
        }

        for (j = 0U; j < 8U; j++) { if (entry[j] != ' ') { name[n++] = (char)entry[j]; } }
        if (entry[8] != ' ') {
            name[n++] = '.';
            for (j = 8U; j < 11U; j++) { if (entry[j] != ' ') { name[n++] = (char)entry[j]; } }
        }
        name[n] = '\0';

        first_cluster = (uint16_t)(entry[26] | ((uint16_t)entry[27] << 8));
        file_size = (uint32_t)entry[28] | ((uint32_t)entry[29] << 8)
                  | ((uint32_t)entry[30] << 16) | ((uint32_t)entry[31] << 24);

        debug_print(((entry[11] & 0x10U) != 0U) ? "  [DIR]  " : "  [FILE] ");
        debug_print(name);
        debug_print("\n");
        debug_print_dec("    first_cluster", first_cluster);
        debug_print_dec("    file_size (bytes)", file_size);
    }

    debug_print("--- spi_flash_probe_root_dir: done ---\n\n");
}


/*
 * Lee el sector de arranque y decide si esta es una FAT12 de las que este
 * driver sabe manejar.
 *
 * Las cuatro exigencias no son capricho, cada una sujeta codigo concreto:
 *
 *   sectores de 512      dimensiona todos los buffers de pila del fichero
 *   cluster de 512 a     Pedido por el usuario, 02/10/2026.
 *
 *                        Lo que de verdad sujeta esto es que un bloque de
 *                        borrado de 4 kB sea un numero ENTERO de clusters,
 *                        para que reservar un bloque sea reservar clusters
 *                        completos y borrarlo no se lleve al vecino. Eso lo
 *                        cumplen 512, 1024, 2048 y 4096 - no solo 512-.
 *
 *                        Y 4096 es ademas el caso bonito: un cluster = un
 *                        bloque de borrado, o sea que dos ficheros no
 *                        pueden compartir bloque nunca. Es el que elige
 *                        Windows para los volumenes grandes.
 *
 *                        De paso sube el techo: con clusters de 4 kB, una
 *                        FAT12 llega a 16 MB. Con los de 512 se quedaba en
 *                        1,3 MB, que es lo que hizo falta descubrir a base
 *                        de que no cupiera un disco de 7.
 *   2 copias de la FAT   fat_vuelca() escribe exactamente dos
 *   datos alineados a    spi_flash_reserva() entrega direcciones de bloque
 *   4 kB                 de borrado; si el area de datos no empieza en una
 *                        frontera, un "bloque" del fichero caeria a caballo
 *                        de dos y borrar uno se llevaria al vecino
 *
 * Se relee cada vez que se pide en vez de cachear: formatear el pendrive
 * desde el PC no pasa por aqui, asi que un valor cacheado se quedaria
 * describiendo un volumen que ya no existe. Cuesta una lectura de 512
 * bytes, unos 8 ms por este bus.
 */
static uint8_t geo_lee(void)
{
    uint8_t  bs[64];
    uint32_t datos_ent;

    s_geo.vale = 0U;
    s_geo.lee = 0U;
    s_geo.mirado = 1U;
    s_geo.porque = GEO_NO_ES_FAT;

    spi_flash_read(0UL, bs, sizeof bs);

    s_geo.bps      = (uint16_t)((uint16_t)bs[11] | ((uint16_t)bs[12] << 8));
    s_geo.spc      = bs[13];
    s_geo.res      = (uint16_t)((uint16_t)bs[14] | ((uint16_t)bs[15] << 8));
    s_geo.nfat     = bs[16];
    s_geo.raiz_ent = (uint16_t)((uint16_t)bs[17] | ((uint16_t)bs[18] << 8));
    s_geo.fat_sec  = (uint16_t)((uint16_t)bs[22] | ((uint16_t)bs[23] << 8));
    s_geo.sectores = (uint32_t)bs[19] | ((uint32_t)bs[20] << 8);
    if (s_geo.sectores == 0UL) {
        s_geo.sectores = (uint32_t)bs[32] | ((uint32_t)bs[33] << 8)
                       | ((uint32_t)bs[34] << 16) | ((uint32_t)bs[35] << 24);
    }

    /* Lo minimo para que esto sea un sector de arranque y no ruido. */
    if (s_geo.bps == 0U || s_geo.spc == 0U || s_geo.res == 0U ||
        s_geo.nfat == 0U || s_geo.fat_sec == 0U || s_geo.sectores == 0UL) {
        return 0U;
    }
    if (s_geo.sectores > (1UL << 24)) { return 0U; }

    /* Y ahora, si es una de las que sabemos. */
    if (s_geo.bps != SECTOR_BYTES)          { s_geo.porque = GEO_SECTOR;   return 0U; }
    /*
     * El cluster tiene que ser potencia de dos, no pasar del bloque de
     * borrado y dividirlo exacto. Se comprueba sobre el TAMAÑO en bytes y
     * no sobre spc, que es lo que de verdad importa: con sectores de 512
     * son spc de 1, 2, 4 u 8.
     */
    {
        uint32_t cl = (uint32_t)s_geo.spc * s_geo.bps;

        /* Para LEER basta que sea potencia de dos: es lo unico que la
         * cadena de clusters necesita. Lo de que divida al bloque de
         * borrado se mira mas abajo, con el resto de lo de escribir. */
        if (cl == 0UL || (cl & (cl - 1UL)) != 0UL) {
            s_geo.porque = GEO_CLUSTER;
            return 0U;
        }
    }
    s_geo.raiz_lba  = (uint32_t)s_geo.res + ((uint32_t)s_geo.nfat * s_geo.fat_sec);
    datos_ent       = ((uint32_t)s_geo.raiz_ent * 32UL + s_geo.bps - 1UL) / s_geo.bps;
    s_geo.datos_lba = s_geo.raiz_lba + datos_ent;
    if (s_geo.datos_lba >= s_geo.sectores) { return 0U; }
    s_geo.clusters  = (s_geo.sectores - s_geo.datos_lba) / s_geo.spc;
    if (s_geo.clusters == 0UL) { return 0U; }

    /*
     * Y QUE SEA FAT12 DE VERDAD - 02/10/2026. Hasta ahora esto no se
     * miraba: lo tapaba sin querer el tope del borrador, que con clusters
     * de 512 saltaba antes. Con clusters grandes ya no, asi que se dice
     * explicitamente. Por encima de 4084 clusters el formato ES OTRO
     * -FAT16, entradas de 16 bits- y leer una FAT16 como si fuera FAT12
     * no da error: da clusters equivocados. Mejor negarse.
     */
    if (s_geo.clusters > 4084UL) {
        s_geo.porque = GEO_FAT_GRANDE;      return 0U;
    }
    /*
     * Y AHORA SI, EL TAMAÑO: sobre lo que las entradas OCUPAN, no sobre lo
     * que el volumen declara. Ver FAT_UTIL - esta distincion es la que me
     * faltaba esta mañana y por la que un volumen de 15 MB legal se
     * rechazaba.
     *
     * Con el tope de 4084 clusters de arriba esto no puede saltar. Se deja
     * porque las dos cuentas son independientes: si alguien toca una, la
     * otra lo caza en vez de desbordar el borrador en silencio.
     */
    {
        uint32_t util = ((s_geo.clusters + 2UL) * 3UL + 1UL) / 2UL;

        if (util > FAT_BYTES_MAX) {
            s_geo.porque = GEO_FAT_GRANDE;  return 0U;
        }
        /* Y al reves: una FAT declarada MAS CORTA de lo que hacen falta
         * para sus propios clusters es un volumen que no cuadra consigo
         * mismo. Reservar de mas es legal; reservar de menos, no. */
        if (((uint32_t)s_geo.fat_sec * s_geo.bps) < util) {
            s_geo.porque = GEO_FAT_CORTA;   return 0U;
        }
    }

    /*
     * ===================================================================
     * HASTA AQUI, LO QUE HACE FALTA PARA LEER - 06/10/2026.
     * ===================================================================
     *
     * Son el mismo fallo: cargador_busca_update() empieza con
     * `if (!geo()) { return 0U; }`, asi que un volumen rechazado deja el
     * fichero sin buscar. Y lo que estaba mal de fondo es que esta funcion
     * contestaba a DOS preguntas distintas con un solo si o no.
     *
     * EL CORTE NO ES DONDE PARECE, y lo primero que hice estaba mal: puse
     * el tope de 4084 clusters del lado de escribir, y es del lado de
     * LEER. Por encima de 4084 el formato ES OTRO -FAT16, entradas de 16
     * bits- y recorrer esa tabla como si fuera FAT12 no da error: da
     * clusters equivocados y lee basura. Lo mismo con la FAT corta: una
     * cadena que se sale de su tabla no se lee, se inventa.
     *
     * La regla de verdad es esta:
     *
     *   DEL FORMATO (y por tanto, para LEER):
     *     sector de 512, cluster potencia de dos, FAT12 y no FAT16, y que
     *     la tabla declarada llegue para sus propios clusters.
     *
     *   DE ESTE DRIVER Y SU BORRADO POR BLOQUES (solo para ESCRIBIR):
     *     dos copias de la FAT -hay que actualizar las dos-, cluster que
     *     quepa en el bloque de 4 kB y lo divida exacto, y area de datos
     *     en numero entero de clusters. Nada de eso lo exige FAT12: lo
     *     exige el ciclo leer-borrar-escribir de 4 kB de este chip.
     *
     * Un volumen perfectamente legal y legible puede no pasar las
     * segundas - y el cargador, que SOLO LEE, se quedaba sin poder
     * arreglar una radio que no arranca, con la pantalla pidiendole que
     * copiara un fichero a un disco donde no se puede copiar. Pescadilla.
     *
     * Lo ata sim/geo_lectura.c, que comprueba las dos cosas y, sobre todo,
     * que la negativa a ESCRIBIR sigue intacta: lo que se aflojo fue la
     * pregunta de leer.
     */
    s_geo.lee = 1U;

    /*
     * Y QUE EL VOLUMEN QUEPA DE VERDAD EN EL DISCO - 08/10/2026, de la
     * revision a fondo de ese dia.
     *
     * Lo que estaba mal: de `s_geo.sectores` solo se comprobaba que no
     * pasara de 1<<24, que son 8 GB. Eso no acota NADA aqui: es el techo
     * de lo que cabe en el campo del BPB, no el tamaño del disco que este
     * driver gobierna. Y `sectores` lo escribe el PC: puede venir de haber
     * formateado el volumen en un chip mas grande, de un apagon mientras
     * se formateaba, o directamente de ruido en el sector 0.
     *
     * Con `sectores` de mas, TODO lo que sale de el crece con el:
     * clusters = (sectores - datos_lba) / spc, y de los clusters salen
     * las direcciones de SECTOR_DE_CLUSTER(). O sea direcciones POR
     * ENCIMA del final del disco USB, que es exactamente donde vive la
     * zona alta - las bases de datos de aviones y emisoras-. Y los
     * caminos de escritura de este fichero no leen esas direcciones: les
     * BORRAN el bloque de 4 kB y lo regraban. Un BPB con el numero
     * inflado se lleva por delante BD.BIN sin que nada se queje.
     *
     * POR QUE ESTA DEL LADO DE ESCRIBIR Y NO DEL DE LEER, que es lo
     * primero que hice y estaba mal: mirese la regla que parte esta
     * funcion en dos (el comentario gordo de arriba, del 06/10/2026). "El
     * volumen dice medir mas que el chip" NO es una condicion del formato
     * -una FAT12 asi es perfectamente legal, solo que describe otro
     * disco-: es una condicion de ESTE driver y de ESTE chip, igual que
     * las dos copias de la FAT o el bloque de borrado de 4 kB. Y del lado
     * de leer hace daño: el cargador, que SOLO LEE, se quedaria otra vez
     * sin poder sacar un update.bin de un disco al que no le pasa nada
     * -la pescadilla que se arreglo ese dia-, y leer de mas en una flash
     * SPI NOR no destruye nada: las direcciones dan la vuelta y se lee
     * basura, que es lo que las sumas de comprobacion de la zona alta
     * pillan.
     *
     * El tope es el mismo numero que el disco USB anuncia por USB: lo que
     * mide el chip menos el ultimo mega que se reserva la zona alta. Se
     * calcula aqui en vez de llamar a disco_bloques() de disco.c -que es
     * esta misma cuenta- a proposito: disco.c no se enlaza en los bancos
     * de host que prueban ESTE fichero (sim/fatanade.c,
     * sim/fat_troceado.c), y la cuenta es una division. Ver
     * ZA_BYTES_REGION en zona_alta.h, que es de donde sale el mega.
     *
     * Un volumen que declare EXACTAMENTE lo que mide el disco pasa, que
     * es lo que hace un formateo normal - y como estan dimensionados los
     * .img de los bancos.
     */
    if (s_geo.sectores >
        (za_disco_de(spi_flash_capacidad()) / SECTOR_BYTES)) {
        s_geo.porque = GEO_MAS_GRANDE;      return 0U;
    }

    /* Y a partir de aqui, lo de escribir. Dos copias de la FAT: al
     * escribir hay que actualizar las dos, y un volumen con una sola -o
     * con tres- no es algo que este driver sepa mantener coherente. Para
     * LEER da igual: se lee la primera, que es la que hay. */
    if (s_geo.nfat != 2U)                   { s_geo.porque = GEO_COPIAS;   return 0U; }

    /*
     * Que ALGUN cluster caiga en frontera de bloque de borrado. Antes se
     * exigia que cayera el primero -o sea que el area de datos empezara
     * en frontera-, y eso dejaba fuera el formato que Windows propone
     * solo para 7 MB. Lo que de verdad hace falta es mas flojo: como el
     * cluster divide al bloque, hay alineados si y solo si el area de
     * datos empieza en un numero entero de clusters. Ver CLUSTER_ALI.
     */
    {
        uint32_t cl = (uint32_t)s_geo.spc * s_geo.bps;

        /* La otra mitad de la comprobacion del cluster: para ESCRIBIR
         * tiene que caber en el bloque de borrado y dividirlo exacto, o el
         * ciclo leer-borrar-escribir de 4 kB se lleva por delante clusters
         * vecinos. Para leer no importa. */
        if (cl > FLASH_SECTOR_SIZE || (FLASH_SECTOR_SIZE % cl) != 0UL) {
            s_geo.porque = GEO_CLUSTER;     return 0U;
        }
    }
    if ((s_geo.datos_lba % s_geo.spc) != 0U) {
        s_geo.porque = GEO_DESALINEADO;     return 0U;
    }
    {
        uint32_t c;
        uint32_t cpb = (uint32_t)FLASH_SECTOR_SIZE / ((uint32_t)s_geo.spc * s_geo.bps);

        s_geo.c_ali = 0UL;
        for (c = 2UL; c < (2UL + cpb); c++) {
            uint32_t by = (s_geo.datos_lba + ((c - 2UL) * s_geo.spc)) * s_geo.bps;
            if ((by & (uint32_t)(FLASH_SECTOR_SIZE - 1U)) == 0U) { s_geo.c_ali = c; break; }
        }
        /* La comprobacion de arriba dice que tiene que haberlo; si no lo
         * hay es que me he equivocado en la cuenta, y entonces no se
         * escribe. */
        if (s_geo.c_ali == 0UL) { s_geo.porque = GEO_DESALINEADO; return 0U; }
    }

    s_geo.porque = GEO_OK;
    s_geo.vale = 1U;
    return 1U;
}

/*
 * ¿Se puede LEER este volumen? Mas flojo que spi_flash_geometria(), que
 * contesta si se puede ESCRIBIR - ver el corte dentro de geo_lee().
 *
 * Lo usa el cargador, que solo lee: con esto puede sacar un update.bin de
 * un disco que el firmware no se atreveria a tocar. Devuelve los mismos
 * cuatro numeros.
 */
/*
 * Olvidar lo leido: el siguiente que pregunte vuelve a mirar el sector de
 * arranque. Hace falta cuando el volumen puede haber cambiado por debajo
 * -el disco USB lo escribe el PC- y en los bancos, que cargan un volumen
 * distinto en cada caso.
 */
void spi_flash_geo_olvida(void)
{
    s_geo.mirado = 0U;
    s_geo.vale   = 0U;
    s_geo.lee    = 0U;
    /* Y donde esta RESPALDO.BIN, que se calculo de ESTA geometria: con el
     * volumen cambiado por USB, su direccion ya no tiene por que valer.
     * Ver respaldo_donde(). */
    s_respaldo_addr   = 0UL;
    s_respaldo_mirado = 0U;
}

uint8_t spi_flash_geometria_lectura(uint32_t *fat1_lba, uint32_t *raiz_lba,
                                    uint32_t *datos_lba, uint32_t *clusters)
{
    const fat_geo_t *g = geo();

    if (g == (const fat_geo_t *)0 || !g->lee) { return 0U; }
    if (fat1_lba)  { *fat1_lba  = g->res; }
    if (raiz_lba)  { *raiz_lba  = g->raiz_lba; }
    if (datos_lba) { *datos_lba = g->datos_lba; }
    if (clusters)  { *clusters  = g->clusters; }
    return 1U;
}

const char *spi_flash_geo_txt(void)
{
    (void)geo_lee();
    switch (s_geo.porque) {
    case GEO_OK:          return tr("se puede escribir", "writable");
    case GEO_NO_ES_FAT:   return tr("no es un FAT12", "not a FAT12");
    case GEO_SECTOR:      return tr("sector no es de 512", "sector is not 512");
    case GEO_CLUSTER:     return tr("cluster que no vale", "bad cluster size");
    case GEO_COPIAS:      return tr("no hay 2 copias FAT", "no 2 FAT copies");
    case GEO_FAT_GRANDE:  return tr("FAT demasiado grande", "FAT too large");
    case GEO_FAT_CORTA:   return tr("la FAT se queda corta", "FAT too short");
    case GEO_DESALINEADO: return tr("datos sin alinear", "data not aligned");
    case GEO_MAS_GRANDE:  return tr("volumen mas grande que el disco", "volume larger than the disk");
    default:              return tr("sin mirar", "not checked");
    }
}

uint8_t spi_flash_puede_escribir(void)
{
    return geo_lee();
}

/* FAT12 entries are packed 2-per-3-bytes - the standard unpack
 * algorithm, same as every other FAT12 implementation. */
static uint16_t fat12_entry(const uint8_t *fat, uint32_t cluster)
{
    uint32_t off = cluster + (cluster / 2U);
    uint16_t val = (uint16_t)(fat[off] | ((uint16_t)fat[off + 1U] << 8));

    return (cluster & 1U) ? (uint16_t)(val >> 4) : (uint16_t)(val & 0x0FFFU);
}

void spi_flash_probe_fat_scan(spi_flash_fat_scan_t *out);
static void probe_fat_scan_interno(spi_flash_fat_scan_t *out);

void spi_flash_probe_fat_scan(spi_flash_fat_scan_t *out)
{
    if (!borrador_coge(BORRADOR_FAT)) {
        out->found_free_block = 0;
        return;
    }
    probe_fat_scan_interno(out);
    borrador_suelta(BORRADOR_FAT);
}

/* El borrador comun, con el nombre corto que usaba la variable local que
 * habia aqui. Es un #define y no un "uint8_t *fat = s_fat" A PROPOSITO:
 * con el puntero, los sizeof(fat) que hay dentro de la funcion pasan de
 * valer 4096 a valer 4, la FAT se lee entera en 4 bytes, el driver se cree
 * que el volumen esta vacio y escribe encima de lo que haya. Lo hice asi
 * primero y eso es exactamente lo que paso: el banco de FAT lo cazo con
 * "se ha estropeado ZONAALTABIN" y el compilador no dijo ni mu. Con el
 * #define, el nombre sigue siendo un array y no hay nada que recordar. */
#define fat s_fat
static void probe_fat_scan_interno(spi_flash_fat_scan_t *out)
{
    /* El buffer de 4 kB que habia aqui vive ahora en .bss - ver el
     * comentario gordo de los borradores, arriba. La envoltura de
     * debajo es la que coge y suelta el cerrojo, y existe justo para
     * no tener que soltarlo en cada uno de los return de esta
     * funcion, que es donde se olvida uno. */
    uint32_t cluster;
    uint32_t block_idx;
    uint8_t fat_is_blank;

    out->total_data_clusters = DATA_CLUSTER_COUNT;
    out->free_data_clusters = 0U;
    out->found_free_block = 0U;
    out->free_block_first_cluster = 0U;
    out->free_block_byte_addr = 0U;

    spi_flash_read(FAT1_LBA * ROOT_DIR_SECTOR_BYTES, fat, FAT_UTIL);

    /*
     * *** 01/09/2026, added alongside dir_find_end_marker_offset()'s
     * fix - same "genuinely blank chip" bug, different spot *** - a
     * cluster is normally "free" when its FAT12 entry reads 0x000, but
     * on NOR flash that has NEVER been formatted at all, every entry
     * reads back as 0xFFF (all bits from the erased 0xFF bytes) - the
     * SAME bit pattern FAT12 also uses for a real file's legitimate
     * end-of-chain marker on its last cluster. Unlike the directory
     * fix above, 0xFFF can't just be treated as "also free"
     * everywhere - that would risk mistaking a real file's actual last
     * cluster for free space once at least one real file exists.
     * Instead, detect the unambiguous special case directly: if the
     * ENTIRE FAT1 copy just read back is 0xFF (i.e. nothing has EVER
     * been written to this volume's FAT at all, not even one file),
     * every cluster genuinely is free, full stop - fat_is_blank makes
     * that case bypass the normal per-entry check below instead of
     * redefining what 0xFFF means in general.
     */
    fat_is_blank = 1U;
    for (cluster = 0U; cluster < FAT_UTIL; cluster++) {
        if (fat[cluster] != 0xFFU) {
            fat_is_blank = 0U;
            break;
        }
    }

    for (cluster = 2U; cluster < (2U + DATA_CLUSTER_COUNT); cluster++) {
        if (fat_is_blank || (fat12_entry(fat, cluster) == 0x000U)) {
            out->free_data_clusters++;
        }
    }

    debug_print("\n--- spi_flash_probe_fat_scan: FAT12 free-space scan ---\n");
    debug_print_dec("  total_data_clusters", out->total_data_clusters);
    debug_print_dec("  free_data_clusters", out->free_data_clusters);
    if (fat_is_blank) {
        debug_print("  FAT1 copy read back entirely 0xFF - treating volume as never-formatted, "
                     "every cluster counted free\n");
    }

    /*
     * Grupos de CLUSTERS_PER_BLOCK clusters seguidos que ocupan un bloque
     * de borrado JUSTO. Aqui ponia 2U, porque el area de datos empezaba
     * siempre en frontera de 4 kB y entonces el primer grupo es el que
     * empieza en el cluster 2. Con el formato que Windows propone para
     * 7 MB no empieza ahi, pero haber hay: el primero es el que dice
     * CLUSTER_ALI, y a partir de el uno de cada CLUSTERS_PER_BLOCK, igual
     * que siempre. Ver el comentario de CLUSTER_ALI.
     */
    /*
     * Y LA RESTA NO PUEDE DAR LA VUELTA - 08/10/2026, de la revision a
     * fondo de ese dia.
     *
     * (DATA_CLUSTER_COUNT + 2 - CLUSTER_ALI) es una resta de uint32_t, y
     * no hay nada que garantice que el minuendo sea el mayor: CLUSTER_ALI
     * vale entre 2 y 2 + CLUSTERS_PER_BLOCK - 1 -o sea hasta 9 con
     * clusters de 512-, y DATA_CLUSTER_COUNT solo tiene que ser distinto
     * de cero para que geo_lee() acepte el volumen. Un volumen diminuto
     * -pocos clusters y el area de datos desalineada, que es la que empuja
     * CLUSTER_ALI hacia arriba- hace que 2 + clusters sea MENOR que
     * CLUSTER_ALI.
     *
     * Y entonces la resta no da un numero negativo: da 4.294.967.2xx. El
     * bucle se pone a dar 536 millones de vueltas indexando fat12_entry()
     * sobre s_fat[], que mide 6.144 bytes, o sea leyendo .bss entero y
     * mas alla. De ahi sale un "bloque libre" en cualquier parte, y a ese
     * bloque se le escribe.
     *
     * No se arregla con un tope dentro del bucle: lo que esta mal es la
     * resta, asi que se comprueba ANTES de hacerla. Si 2 + clusters no
     * pasa de CLUSTER_ALI es que no hay ni un grupo alineado entero, o
     * sea cero bloques, y el bucle no debe dar ninguna vuelta -que es lo
     * que dice la condicion-. found_free_block se queda a 0 y abajo ya se
     * cuenta ese caso.
     */
    for (block_idx = 0U;
         ((DATA_CLUSTER_COUNT + 2U) > CLUSTER_ALI) &&
         (block_idx < ((DATA_CLUSTER_COUNT + 2U - CLUSTER_ALI) / CLUSTERS_PER_BLOCK));
         block_idx++) {
        uint32_t first_cluster = CLUSTER_ALI + (block_idx * CLUSTERS_PER_BLOCK);
        uint8_t all_free = 1U;
        uint32_t c;

        for (c = first_cluster; c < (first_cluster + CLUSTERS_PER_BLOCK); c++) {
            if (!fat_is_blank && (fat12_entry(fat, c) != 0x000U)) {
                all_free = 0U;
                break;
            }
        }
        if (all_free) {
            uint32_t first_data_sector = SECTOR_DE_CLUSTER(first_cluster);
            out->found_free_block = 1U;
            out->free_block_first_cluster = first_cluster;
            out->free_block_byte_addr = first_data_sector * ROOT_DIR_SECTOR_BYTES;
            break;
        }
    }

    if (out->found_free_block) {
        debug_print_dec("  first entirely-free 4KB block: starts at cluster", out->free_block_first_cluster);
        debug_print_hex32("  first entirely-free 4KB block: byte address", out->free_block_byte_addr);
    } else {
        debug_print("  no entirely-free 4KB block found in the scanned range\n");
    }
    debug_print("--- spi_flash_probe_fat_scan: done ---\n\n");
}
#undef fat

/* --- write-path bring-up self-test ----------------------------------
 * See spi_flash.h's comment - only call with a `scan` whose
 * found_free_block is 1, from the SAME run that produced it. */
void spi_flash_probe_write_selftest(const spi_flash_fat_scan_t *scan)
{
    static const uint8_t k_pattern[] = "DEEPSDR spi_flash write self-test - if you can read this back, erase+program works.";
    uint8_t readback[sizeof(k_pattern)];
    uint8_t ok;
    uint32_t i;

    if (!scan->found_free_block) {
        debug_print("spi_flash_probe_write_selftest: skipped - no confirmed-free block from this run\n");
        return;
    }

    debug_print("\n--- spi_flash_probe_write_selftest: WRITE test (confirmed-free block only) ---\n");
    debug_print_hex32("  target block byte address", scan->free_block_byte_addr);

    spi_flash_block_read_modify_write(scan->free_block_byte_addr, 0U, k_pattern, sizeof(k_pattern));
    spi_flash_read(scan->free_block_byte_addr, readback, sizeof(readback));

    ok = 1U;
    for (i = 0U; i < sizeof(k_pattern); i++) {
        if (readback[i] != k_pattern[i]) {
            ok = 0U;
            break;
        }
    }

    if (ok) {
        debug_print("  PASS - readback matches exactly. erase+program path confirmed working.\n");
    } else {
        debug_print("  *** FAIL - readback does NOT match what was written *** - do not trust the write path yet\n");
        debug_print_dec("  first mismatching byte offset", i);
    }
    debug_print("--- spi_flash_probe_write_selftest: done ---\n\n");
}

/* --- CONFIG.CSV: minimal FAT12 file create + read - see spi_flash.h's comment --- */

/* Sets one FAT12 entry to `value` within `existing` (a copy of the
 * packed bytes already covering that entry), respecting the shared
 * nibble with whichever OTHER entry packs into the same byte -
 * standard FAT12 packing, see fat12_entry()'s comment. `byte_off` is
 * the entry's offset (cluster + cluster/2) relative to the START of
 * `existing`, not to the FAT table. */
static void fat12_pack_entry(uint8_t *existing, uint32_t byte_off, uint32_t cluster, uint16_t value)
{
    uint16_t packed = (uint16_t)(existing[byte_off] | ((uint16_t)existing[byte_off + 1U] << 8));

    if (cluster & 1U) {
        packed = (uint16_t)((packed & 0x000FU) | ((value & 0x0FFFU) << 4));
    } else {
        packed = (uint16_t)((packed & 0xF000U) | (value & 0x0FFFU));
    }
    existing[byte_off] = (uint8_t)(packed & 0xFFU);
    existing[byte_off + 1U] = (uint8_t)((packed >> 8) & 0xFFU);
}

/* Chains `num_clusters` starting at `first_cluster` into an EOC-
 * terminated FAT12 chain, in the FAT copy starting at `fat_start_lba`
 * (call once for FAT1's LBA, once for FAT2's, to keep both copies
 * consistent - see this function's caller). All entries for one
 * allocation are guaranteed to land in a SINGLE 4KB FAT block here
 * (num_clusters <= CLUSTERS_PER_BLOCK, and first_cluster always comes
 * from a spi_flash_probe_fat_scan() block boundary), but the FAT itself
 * does not have to start on one, so the write goes through
 * escribe_datos_fichero() in case those few bytes straddle two. */
static void fat_write_chain(uint32_t fat_start_lba, uint32_t first_cluster, uint32_t num_clusters)
{
    uint8_t buf[32]; /* de sobra: CLUSTERS_PER_BLOCK son 8 como mucho (clusters de 512), o sea 13 bytes */
    uint32_t first_entry_off = first_cluster + (first_cluster / 2U);
    uint32_t last_cluster = first_cluster + num_clusters - 1U;
    uint32_t last_entry_off = last_cluster + (last_cluster / 2U) + 1U; /* +1: include the 2nd byte of the last entry's packed pair */
    uint32_t span_bytes = last_entry_off - first_entry_off + 1U;
    uint32_t abs_addr = (fat_start_lba * ROOT_DIR_SECTOR_BYTES) + first_entry_off;
    uint32_t i;

    spi_flash_read(abs_addr, buf, span_bytes);
    for (i = 0U; i < num_clusters; i++) {
        uint32_t cluster = first_cluster + i;
        uint16_t value = ((i + 1U) < num_clusters) ? (uint16_t)(cluster + 1U) : 0x0FFFU; /* EOC on the last cluster of the chain */
        fat12_pack_entry(buf, (cluster + cluster / 2U) - first_entry_off, cluster, value);
    }
    /* Por escribe_datos_fichero() y no por block_read_modify_write() a
     * secas: trece bytes son pocos, pero pueden caer a caballo de dos
     * bloques de borrado -la FAT no empieza en frontera-, y entonces el
     * read-modify-write escribiria fuera del borrador. Esto lo parte. */
    escribe_datos_fichero(abs_addr, buf, span_bytes);
}

/* Finds the first end-of-directory marker in the root directory's
 * FIRST sector - see spi_flash.h's comment on why only the first
 * sector is handled. Returns 1 and sets *out_offset (byte offset
 * within that sector) and *out_needs_terminator if found.
 *
 * *** 01/09/2026, fixed for the "CONFIG.CSV never gets created on a
 * genuinely blank chip" bug *** - a real end-of-directory marker
 * (name[0]==0x00) is what a proper FAT12 format (mkfs.fat) leaves
 * behind, since a formatter explicitly ZEROES the unused tail of the
 * root directory area. But a chip that has NEVER been formatted at
 * all - no CHANNEL.CSV, no CONFIG.CSV, nothing ever written here -
 * reads back as the NOR flash's own erased state, 0xFF, everywhere,
 * not 0x00. The project owner confirmed this exact split: CONFIG.CSV
 * gets created fine once at least one other file already exists on
 * the volume (which only happens because THAT file's own creation,
 * at some point in this volume's history, established a real 0x00
 * terminator after it), but never on a truly virgin chip. In this
 * project's own write path (write_file_data_and_entry()), the byte at
 * a directory slot's offset 0 is NEVER deliberately left at 0xFF for
 * any real entry - every entry this driver ever writes gets a real
 * 8.3 name or an explicit 0x00 terminator - so seeing 0xFF here can
 * only mean "genuinely never written," making it just as valid an
 * insertion point as a real 0x00 terminator, with no ambiguity to
 * worry about (unlike the FAT free-cluster scan below, where 0xFFF
 * is also the legitimate EOC value for a real file's last cluster).
 *
 * *** 01/09/2026, second fix, same day - real hardware log from the
 * project owner *** - the 0x00/0xFF fix above still isn't enough on a
 * volume that has real history: a directory entry gets marked 0xE5
 * ("deleted") when a file is removed, but nothing about deletion ever
 * restores a 0x00 terminator afterward (that's not how FAT deletion
 * works - see e.g. spi_flash_probe_root_dir()'s own comment on
 * skipping 0xE5 silently). A volume previously touched by a PC/Mac
 * (this project's own hardware log shows leftover UNTITL~1/TRASH-~1
 * entries - classic macOS volume litter) can easily end up with every
 * one of the first sector's 16 slots consumed at some point in its
 * history, with several later deleted (0xE5) but the sector never
 * getting a fresh 0x00 anywhere - "root directory full" was the
 * genuinely correct answer for the STRICT 0x00/0xFF definition, but
 * wrong in spirit, since 0xE5 slots ARE free for reuse, just without
 * the strong "everything after this is also unused" guarantee 0x00
 * carries. So: still prefer a real 0x00/0xFF (a bigger, safer
 * contiguous free region, when one exists) via a first pass, but fall
 * back to the FIRST 0xE5 slot seen if no 0x00/0xFF exists anywhere in
 * the sector - reusing a hole needs no fresh terminator afterward
 * (whatever already follows it, terminator or more real entries, is
 * unaffected and still correct), hence *out_needs_terminator. */
static int dir_find_end_marker_offset(uint32_t *out_offset, uint8_t *out_needs_terminator)
{
    uint8_t sector[ROOT_DIR_SECTOR_BYTES];
    uint32_t i, sec;
    uint32_t deleted_offset = 0U;
    uint8_t have_deleted = 0U;
    uint32_t nsec = ROOT_DIR_SECTORS;

    /* La raiz ENTERA, sector a sector. Ver ROOT_DIR_SECTORS. Los offsets que
     * salen de aqui son desde el principio de la raiz, no desde el principio
     * del sector, que es lo que esperan los que escriben en RAIZ_OFF + off. */
    for (sec = 0U; sec < nsec; sec++) {
    spi_flash_read((ROOT_DIR_LBA + sec) * ROOT_DIR_SECTOR_BYTES, sector, sizeof(sector));
    for (i = 0U; i < (sizeof(sector) / 32U); i++) {
        if ((sector[i * 32U] == 0x00U) || (sector[i * 32U] == 0xFFU)) {
            /*
             * *** 24/09/2026: el terminador SOLO si detras no hay nada ***
             *
             * write_file_data_and_entry() escribe 64 bytes cuando
             * *out_needs_terminator vale 1: la entrada de 32 y otros 32 de
             * ceros detras, como marca de fin de directorio. Hasta hoy eso
             * se daba por seguro con el argumento de que una ranura a 0x00
             * o a 0xFF solo puede significar que detras tampoco hay nada.
             *
             * El banco sim/fatanade.c monto un directorio con las ranuras
             * 0..5 ocupadas, la 6 a 0xFF y un fichero real en la 7, y esos
             * 32 ceros se llevaron el fichero de la 7 por delante. El
             * argumento era bueno para los directorios que escribe este
             * driver; no para cualquiera que pueda llegar aqui.
             *
             * Se puede discutir si un volumen llega a esa forma en la vida
             * real. Da igual: el coste de comprobarlo es una lectura de un
             * byte que ya esta en `sector`, y lo que se juega es un fichero
             * del usuario -o el update4.bin, que es el unico camino que hay
             * para meter firmware en esta radio-. A ese precio no se apuesta.
             */
            uint32_t aqui = (sec * ROOT_DIR_SECTOR_BYTES) + (i * 32U);
            uint32_t sig = (i + 1U) * 32U;
            uint8_t  b;
            uint8_t  libre_detras;

            if (sig < sizeof(sector)) {
                b = sector[sig];
            } else if ((aqui + 32U) >= ROOT_DIR_BYTES) {
                b = 0x00U;                 /* no hay "detras": es el final */
            } else {
                /* La entrada siguiente cae en el sector siguiente. Un byte
                 * suelto y no otro sector entero: esto pasa una vez por
                 * busqueda, y solo cuando el hueco cae justo en el borde. */
                spi_flash_read(RAIZ_ABS + aqui + 32U, &b, 1U);
            }
            libre_detras = (uint8_t)((b == 0x00U) || (b == 0xFFU) || (b == 0xE5U));

            *out_offset = aqui;
            *out_needs_terminator = (uint8_t)(libre_detras ? 1U : 0U);
            return 1;
        }
        if ((sector[i * 32U] == 0xE5U) && !have_deleted) {
            deleted_offset = (sec * ROOT_DIR_SECTOR_BYTES) + (i * 32U);
            have_deleted = 1U;            /* el PRIMERO: misma preferencia de
                                           * "la ranura mas temprana" que el
                                           * resto del driver */
        }
    }
    }
    if (have_deleted) {
        *out_offset = deleted_offset;
        *out_needs_terminator = 0U;
        return 1;
    }
    return 0;
}

/* Finds an existing entry by 8.3 name in the root directory's first
 * sector. Returns 1 and fills *out_dir_off (byte offset within that
 * sector), *out_first_cluster and *out_size (straight from the entry,
 * for the caller to free the old chain with) if found. */
static int dir_find_entry(const char name8[8], const char ext3[3],
                           uint32_t *out_dir_off, uint16_t *out_first_cluster, uint32_t *out_size)
{
    uint8_t sector[ROOT_DIR_SECTOR_BYTES];
    uint32_t i, sec;
    uint32_t nsec = ROOT_DIR_SECTORS;

    /* La raiz ENTERA. Ver ROOT_DIR_SECTORS. */
    for (sec = 0U; sec < nsec; sec++) {
    spi_flash_read((ROOT_DIR_LBA + sec) * ROOT_DIR_SECTOR_BYTES, sector, sizeof(sector));
    for (i = 0U; i < (sizeof(sector) / 32U); i++) {
        const uint8_t *e = &sector[i * 32U];
        uint8_t match;
        uint32_t j;

        if (e[0] == 0x00U) {
            return 0;
        }
        if ((e[0] == 0xE5U) || (e[11] == 0x0FU) || ((e[11] & 0x18U) != 0U)) {
            continue;
        }
        match = 1U;
        for (j = 0U; j < 8U; j++) {
            if (e[j] != (uint8_t)name8[j]) { match = 0U; break; }
        }
        for (j = 0U; match && (j < 3U); j++) {
            if (e[8U + j] != (uint8_t)ext3[j]) { match = 0U; break; }
        }
        if (!match) {
            continue;
        }
        *out_dir_off = (sec * ROOT_DIR_SECTOR_BYTES) + (i * 32U);
        *out_first_cluster = (uint16_t)(e[26] | ((uint16_t)e[27] << 8));
        *out_size = (uint32_t)e[28] | ((uint32_t)e[29] << 8) | ((uint32_t)e[30] << 16) | ((uint32_t)e[31] << 24);
        return 1;
    }
    }
    return 0;
}

/* Un-chains `num_clusters` starting at `first_cluster` back to free
 * (0x000) in the FAT copy starting at `fat_start_lba` - the inverse of
 * fat_write_chain(), same single-4KB-block assumption (see that
 * function's comment). Call once per FAT copy, same as
 * fat_write_chain(). */
static void fat_free_chain(uint32_t fat_start_lba, uint32_t first_cluster, uint32_t num_clusters)
{
    uint8_t buf[32];
    uint32_t first_entry_off = first_cluster + (first_cluster / 2U);
    uint32_t last_cluster = first_cluster + num_clusters - 1U;
    uint32_t last_entry_off = last_cluster + (last_cluster / 2U) + 1U;
    uint32_t span_bytes = last_entry_off - first_entry_off + 1U;
    uint32_t abs_addr = (fat_start_lba * ROOT_DIR_SECTOR_BYTES) + first_entry_off;
    uint32_t i;

    spi_flash_read(abs_addr, buf, span_bytes);
    for (i = 0U; i < num_clusters; i++) {
        uint32_t cluster = first_cluster + i;
        fat12_pack_entry(buf, (cluster + cluster / 2U) - first_entry_off, cluster, 0x0000U);
    }
    escribe_datos_fichero(abs_addr, buf, span_bytes);   /* ver fat_write_chain() */
}

/*
 * EL SELLO DE FECHA Y HORA. Ver spi_flash_sello_pon() en spi_flash.h: lo
 * pone main.c desde el reloj, y hasta que lo haga vale el relleno de
 * siempre -el 1 de enero de 2026 a las 0:00-.
 */
static uint16_t s_sello_fecha = 0x5C21U;
static uint16_t s_sello_hora  = 0x0000U;

void spi_flash_sello_pon(uint16_t fecha, uint16_t hora)
{
    if (fecha == 0U) {
        s_sello_fecha = 0x5C21U;
        s_sello_hora  = 0x0000U;
    } else {
        s_sello_fecha = fecha;
        s_sello_hora  = hora;
    }
}

/*
 * Lo escribe en una entrada de directorio ya montada: creacion (14..17),
 * ultimo acceso (18..19, que no lleva hora) y escritura (22..25).
 *
 * UNA SOLA COPIA, y no es manía: eran TRES sitios con las mismas seis
 * lineas, y los tres se quedaron con el relleno porque cambiar uno no
 * cambiaba los otros. Lo que hace que esto no vuelva a pasar es que ya no
 * haya tres sitios.
 */
static void sello_pega(uint8_t *e)
{
    e[14] = (uint8_t)(s_sello_hora & 0xFFU);
    e[15] = (uint8_t)(s_sello_hora >> 8);
    e[16] = (uint8_t)(s_sello_fecha & 0xFFU);
    e[17] = (uint8_t)(s_sello_fecha >> 8);
    e[18] = (uint8_t)(s_sello_fecha & 0xFFU);
    e[19] = (uint8_t)(s_sello_fecha >> 8);
    e[22] = (uint8_t)(s_sello_hora & 0xFFU);
    e[23] = (uint8_t)(s_sello_hora >> 8);
    e[24] = (uint8_t)(s_sello_fecha & 0xFFU);
    e[25] = (uint8_t)(s_sello_fecha >> 8);
}

/* Shared tail for both spi_flash_write_new_file() and
 * spi_flash_write_or_update_file(): chains both FAT copies, writes the
 * file data (the whole confirmed-free block, this file owns all of
 * it), and writes the 32-byte directory entry at `dir_off` - plus a
 * fresh 32-byte terminator right after it if `write_terminator` is
 * set (a BRAND NEW entry needs one; an entry being overwritten in
 * place does not, since whatever terminator already followed it is
 * still correct). */
/*
 * UN CLUSTER YA NO SON 512 BYTES - 02/10/2026.
 *
 * Todas estas cuentas decian ROOT_DIR_SECTOR_BYTES, que vale 512, porque
 * hasta ahora el driver exigia un sector por cluster y las dos cosas
 * coincidian. Al admitir clusters de 1, 2 y 4 kB dejan de coincidir, y
 * una cuenta de clusters hecha con 512 no falla con estruendo: escribe
 * CUATRO VECES mas clusters de los que el fichero ocupa, encadenandolos
 * encima de los del vecino. Cada sitio lleva ahora CLUSTER_BYTES.
 */
/*
 * ======================================================================
 * ¿HACE FALTA TOCAR LA ENTRADA? - 30/10/2026, DESPUES DE PERDER 124
 * NOMBRES DE UN USUARIO.
 * ======================================================================
 *
 * LO QUE PASO, con la imagen del disco delante. El directorio raiz de ese
 * volumen son 256 entradas en DOS bloques de borrado de 4 kB. El bloque 0
 * aparecio con 3.968 de sus 4.096 bytes a 0xFF -flash recien borrada y
 * nunca regrabada- y el bloque 1 intacto. Las cuatro entradas que si
 * habia en el bloque 0 eran POSTERIORES: el CONFIG.CSV que escribio la
 * radio al arrancar sin ajustes y lo que puso Windows despues.
 *
 * O sea: se borro el bloque para actualizar UNA entrada, se apago la
 * radio en esa ventana, y se fueron por delante las 124 entradas de los
 * demas ficheros que vivian en el mismo bloque de borrado.
 *
 * Y LA VENTANA SE ABRIA EN CADA GUARDADO DE AJUSTES. El camino rapido de
 * spi_flash_write_or_update_file() ya se ahorra la FAT -misma cadena,
 * mismo cluster- y aun asi reescribia la entrada, porque sello_pega() le
 * mete la hora y la hora cambia siempre. Un campo cosmetico costaba un
 * borrado de 4 kB del directorio cada vez.
 *
 * LO QUE SE HACE AHORA: si la entrada que hay YA DICE lo mismo -mismo
 * nombre, misma extension, mismo primer cluster y mismo tamaño- no se
 * toca. Ni se borra el bloque ni se reprograma. El guardado de ajustes
 * pasa de dos borrados a UNO, y el que se quita es justamente el que se
 * lleva por delante los nombres de los demas.
 *
 * LO QUE SE PIERDE, Y SE DICE: la fecha y la hora de la entrada se quedan
 * en las de la primera vez que se creo el fichero. Para CONFIG.CSV, que
 * es quien pasa por aqui en cada guardado, eso es un adorno; lo otro era
 * perder ficheros ajenos.
 *
 * Esto NO es toda la red. El resto de caminos -crear, borrar, y el
 * tamaño de un fichero que crece a trozos- siguen teniendo que tocar el
 * directorio, y para esos esta el respaldo: ver respaldo_guarda().
 */
static uint8_t entrada_ya_dice_lo_mismo(uint32_t dir_off,
                                        const char name8[8], const char ext3[3],
                                        uint32_t first_cluster, uint32_t len)
{
    uint8_t e[32];
    uint32_t i;

    if ((dir_off + 32U) > ROOT_DIR_BYTES) { return 0U; }
    spi_flash_read(RAIZ_ABS + dir_off, e, 32U);

    for (i = 0U; i < 8U; i++) {
        if (e[i] != (uint8_t)name8[i]) { return 0U; }
    }
    for (i = 0U; i < 3U; i++) {
        if (e[8U + i] != (uint8_t)ext3[i]) { return 0U; }
    }
    /* El atributo tambien: si alguien la marco de solo lectura o de
     * sistema, escribirla otra vez como 0x20 SI seria un cambio. */
    if (e[11] != 0x20U) { return 0U; }
    if (e[26] != (uint8_t)(first_cluster & 0xFFU))          { return 0U; }
    if (e[27] != (uint8_t)((first_cluster >> 8) & 0xFFU))   { return 0U; }
    if (e[28] != (uint8_t)(len & 0xFFU))                    { return 0U; }
    if (e[29] != (uint8_t)((len >> 8) & 0xFFU))             { return 0U; }
    if (e[30] != (uint8_t)((len >> 16) & 0xFFU))            { return 0U; }
    if (e[31] != (uint8_t)((len >> 24) & 0xFFU))            { return 0U; }
    return 1U;
}

static int write_file_data_and_entry(uint32_t dir_off, uint8_t write_terminator, uint8_t write_fat_chain,
                                      const spi_flash_fat_scan_t *scan,
                                      const char name8[8], const char ext3[3],
                                      const uint8_t *data, uint32_t len)
{
    uint32_t num_clusters = (len + (CLUSTER_BYTES - 1U)) / CLUSTER_BYTES;
    uint32_t first_cluster = scan->free_block_first_cluster;
    uint8_t entry_buf[64];
    uint32_t entry_write_len = write_terminator ? 64U : 32U;
    uint32_t i;

    if (num_clusters == 0U) {
        num_clusters = 1U;
    }

    if (write_fat_chain) {
        fat_write_chain(FAT1_LBA, first_cluster, num_clusters);
        fat_write_chain(FAT1_LBA + FAT_SECTORS, first_cluster, num_clusters);
    }

    /* Los datos, en su direccion de verdad y sin tocar a los vecinos: ver
     * el comentario de escribe_datos_fichero(). El borrador lo coge y lo
     * suelta cada paso de ahi dentro, asi que aqui ya no se coge - antes se
     * cogia aqui y se llenaba de 0xFF a mano, que era el fallo. */
    escribe_datos_fichero(scan->free_block_byte_addr, data, len);

    for (i = 0U; i < entry_write_len; i++) {
        entry_buf[i] = 0x00U;
    }
    for (i = 0U; i < 8U; i++) {
        entry_buf[i] = (uint8_t)name8[i];
    }
    for (i = 0U; i < 3U; i++) {
        entry_buf[8U + i] = (uint8_t)ext3[i];
    }
    entry_buf[11] = 0x20U; /* ATTR_ARCHIVE */
    sello_pega(entry_buf);   /* fecha y hora de verdad; ver sello_pega() */
    entry_buf[26] = (uint8_t)(first_cluster & 0xFFU);
    entry_buf[27] = (uint8_t)((first_cluster >> 8) & 0xFFU);
    entry_buf[28] = (uint8_t)(len & 0xFFU);
    entry_buf[29] = (uint8_t)((len >> 8) & 0xFFU);
    entry_buf[30] = (uint8_t)((len >> 16) & 0xFFU);
    entry_buf[31] = (uint8_t)((len >> 24) & 0xFFU);
    /* entry_buf[32..63] (if included) stays all-zero: the fresh end-of-directory terminator. */

    /*
     * Y SOLO SI HACE FALTA. Ver entrada_ya_dice_lo_mismo(): un guardado
     * que no cambia ni el cluster ni el tamaño no tiene por que borrar
     * 4 kB del directorio, y ese borrado es el que costo 124 nombres.
     *
     * El terminador NO entra en el trato: si hay que escribirlo es que la
     * entrada es nueva, y entonces nada de lo de arriba cuadra.
     */
    if (!write_terminator &&
        entrada_ya_dice_lo_mismo(dir_off, name8, ext3, first_cluster, len)) {
        debug_print("write_file_data_and_entry: la entrada ya dice lo mismo - no se toca el directorio\n");
        return 1;
    }

    escribe_datos_fichero((ROOT_DIR_LBA * ROOT_DIR_SECTOR_BYTES) + dir_off,
                          entry_buf, entry_write_len);
    return 1;
}

int spi_flash_write_new_file(const spi_flash_fat_scan_t *scan,
                              const char name8[8], const char ext3[3],
                              const uint8_t *data, uint32_t len)
{
    uint32_t dir_off;
    uint8_t needs_terminator;

    if (!scan->found_free_block) {
        debug_print("spi_flash_write_new_file: no confirmed-free block in `scan` - aborting\n");
        return 0;
    }
    if (len > FLASH_SECTOR_SIZE) {
        debug_print("spi_flash_write_new_file: file too big for one confirmed-free block (4096 bytes max right now) - aborting\n");
        return 0;
    }
    if (!dir_find_end_marker_offset(&dir_off, &needs_terminator)) {
        debug_print("spi_flash_write_new_file: root directory's first sector has no end-of-directory marker AND no reusable deleted (0xE5) slot either - genuinely full - aborting\n");
        return 0;
    }
    /* A reused 0xE5 slot only needs room for the entry itself (32
     * bytes) - the fresh terminator (needs_terminator) is what
     * pushes this to 64. */
    if ((dir_off + (needs_terminator ? 64U : 32U)) > ROOT_DIR_BYTES) {
        debug_print("spi_flash_write_new_file: not enough room in the root directory's first sector for the new entry - aborting\n");
        return 0;
    }

    if (!write_file_data_and_entry(dir_off, needs_terminator, 1U, scan, name8, ext3, data, len)) {
        return 0;
    }
    debug_print("spi_flash_write_new_file: done\n");
    return 1;
}

/* Definida mas abajo; la necesita el camino rapido de
 * spi_flash_write_or_update_file() para no fiarse de la cadena. */
static uint8_t cadena_ultimo(uint32_t primero, uint32_t *ultimo, uint32_t *cuantos,
                             uint32_t *saltos);

int spi_flash_write_or_update_file(const char name8[8], const char ext3[3],
                                    const uint8_t *data, uint32_t len)
{
    uint32_t dir_off;
    uint16_t old_cluster;
    uint32_t old_size;
    uint32_t new_num_clusters;
    spi_flash_fat_scan_t scan;

    /* La geometria, SIEMPRE y de nuevo en cada operacion: el volumen puede
     * haber cambiado por USB desde la anterior. geo() la leeria sola si
     * faltara, pero solo una vez; esto la refresca y ademas permite fallar
     * con un motivo en vez de seguir con lo que hubiera. Ver el comentario
     * de geo(). */
    if (!geo_lee()) {
        debug_print("spi_flash_write_or_update_file: la distribucion del volumen no es de las que sabemos - no se escribe\n");
        return 0;
    }
    if (len > FLASH_SECTOR_SIZE) {
        debug_print("spi_flash_write_or_update_file: data too big for one block (4096 bytes max right now) - aborting\n");
        return 0;
    }
    new_num_clusters = (len + (CLUSTER_BYTES - 1U)) / CLUSTER_BYTES;
    if (new_num_clusters == 0U) {
        new_num_clusters = 1U;
    }

    if (dir_find_entry(name8, ext3, &dir_off, &old_cluster, &old_size)) {
        uint32_t old_num_clusters = (old_size + (CLUSTER_BYTES - 1U)) / CLUSTER_BYTES;

        if (old_num_clusters == 0U) {
            old_num_clusters = 1U;
        }
        if (old_num_clusters > CLUSTERS_PER_BLOCK) {
            debug_print("spi_flash_write_or_update_file: existing entry's chain is bigger than this driver handles - aborting rather than risk it\n");
            return 0;
        }

        /* ---------------------------------------------------------
         * ¿SIGUE SIENDO BUENA LA CADENA? 25/09/2026.
         * ---------------------------------------------------------
         * El camino rapido de aqui abajo escribe los datos y la entrada y
         * SE SALTA LA FAT ENTERA, porque da por hecho que la cadena de la
         * vez anterior sigue valiendo. Casi siempre es verdad. Pero si no
         * lo es -un volumen que ha pasado por un PC, un apagon a medias, un
         * formateo raro- pasa justo lo que el usuario reporto: el guardado
         * dice que ha ido bien (encuentra la entrada, escribe los datos,
         * actualiza el tamano) y al arrancar no se lee nada, porque la
         * lectura SI sigue la cadena y la cadena no lleva a ninguna parte.
         * "1 ok, 0 mal" por un lado y "0 claves" por el otro, los dos
         * ciertos.
         *
         * Asi que se comprueba antes de fiarse: la cadena tiene que
         * recorrerse entera y tener exactamente los eslabones que dice la
         * entrada. Si no, el camino rapido NO vale y se reconstruye todo.
         * Cuesta leer la FAT una vez por guardado, que al lado de un
         * borrado de 4 kB no es nada.
         */
        {
            uint32_t ultimo = 0U, cuantos = 0U, saltos = 0U;
            uint8_t  buena = cadena_ultimo((uint32_t)old_cluster, &ultimo, &cuantos, &saltos);

            /*
             * Y SEGUIDA, NO SOLO DE LA LONGITUD BUENA - 08/10/2026, de la
             * revision a fondo de ese dia.
             *
             * Lo que faltaba: aqui se contaban los eslabones y se daba por
             * bueno el camino rapido si salian los de la entrada. Pero el
             * camino rapido de abajo NO sigue la cadena al escribir: coge
             * la direccion del PRIMER cluster y escribe `len` bytes
             * SEGUIDOS a partir de ahi. Eso solo vale si los clusters del
             * fichero son contiguos, y de eso no se comprobaba nada.
             *
             * Con el fichero fragmentado -que es lo normal en un volumen
             * con historia: un PC reutiliza los huecos que dejaron otros-
             * la cuenta de eslabones cuadra perfectamente y los bytes se
             * escriben encima de los clusters que hay fisicamente detras
             * del primero, QUE SON DE OTRO FICHERO. Corrupcion de un
             * fichero ajeno cada vez que se guardan los ajustes, y sin un
             * solo mensaje de error: desde aqui el guardado "ha ido bien".
             *
             * cadena_ultimo() ya devolvia `saltos` y `ultimo` y nadie los
             * miraba. Los dos juntos dicen exactamente "contigua":
             *
             *   saltos == 0                 ningun eslabon va hacia atras,
             *                               o sea todos hacia delante;
             *   ultimo == primero + n - 1   y como cada paso hacia delante
             *                               suma al menos 1, la igualdad
             *                               solo se da si TODOS suman
             *                               exactamente 1.
             *
             * Hacen falta las dos: `saltos` solo cuenta los saltos hacia
             * atras (ver cadena_ultimo_interno(), y es lo que promete
             * spi_flash.h), asi que por si sola dejaria pasar una cadena
             * como 5 -> 9 -> 10, que va toda hacia delante y no es
             * seguida.
             *
             * Si no es seguida, el camino rapido no vale y se cae al lento
             * de abajo, que si reconstruye la cadena. Que es lo que ya
             * pasaba con la cadena rota, y por el mismo motivo.
             */
            if (!buena || (cuantos != old_num_clusters) || (saltos != 0U) ||
                (ultimo != ((uint32_t)old_cluster + cuantos - 1U))) {
                debug_print("spi_flash_write_or_update_file: la cadena de la entrada no cuadra - se reconstruye en vez de usar el camino rapido\n");
                /* Y NO se libera la vieja: si la cadena no se entiende, no
                 * se sabe que clusters son suyos, y liberar a ciegas es
                 * como se pierde lo de al lado. Se deja donde esta -unos
                 * clusters perdidos, que un chkdsk recupera- y el fichero
                 * se escribe entero en sitio bueno. */
                spi_flash_probe_fat_scan(&scan);
                if (!scan.found_free_block) {
                    debug_print("spi_flash_write_or_update_file: cadena rota y ademas no hay bloque libre - abortando\n");
                    return 0;
                }
                if (!write_file_data_and_entry(dir_off, 0U, 1U, &scan, name8, ext3, data, len)) {
                    return 0;
                }
                debug_print("spi_flash_write_or_update_file: entrada reconstruida con cadena nueva\n");
                return 1;
            }
        }

        if (old_num_clusters == new_num_clusters) {
            /*
             * FAST PATH - same cluster count as before, so the
             * existing FAT chain (same length, same EOC position) is
             * already byte-for-byte correct and does not need to be
             * touched at all: skip freeing it, skip re-scanning for a
             * free block, skip rewriting it. Just overwrite the SAME
             * data block in place and update the directory entry's
             * size field.
             *
             * This matters a lot in practice, not just in theory: this
             * driver's one real caller (settings.c's CONFIG.CSV) is a
             * small FIXED-SIZE CSV - 1536 bytes, o sea TRES clusters de
             * 512, no uno: hasta el 30/09/2026 aqui ponia "a single
             * 512-byte cluster... (both 1)", y de esa frase salia el dar
             * por hecho que el bloque entero era de este fichero, que es
             * el fallo que se arreglo ese dia (ver
             * escribe_datos_fichero()) - so old_num_clusters ==
             * new_num_clusters on essentially every save - meaning THIS path,
             * not the slow one below, is what actually runs almost
             * every time. Added 17/08/2026 after the project owner
             * noticed each save visibly froze the spectrum/waterfall
             * for a moment (both share the main loop with this call;
             * audio didn't glitch, being DMA/ISR-driven and
             * independent of it - see s_settings_ready_for_autosave's
             * comment in main.c for the debounce this is paired
             * with): the slow path below does up to SIX separate 4KB
             * erase+reprogram cycles per save (free FAT1+FAT2, rescan,
             * write FAT1+FAT2, data, entry); this fast path does just
             * TWO (data, entry) - a big enough cut in blocking time to
             * take it from a clearly-noticeable stall down to a brief
             * one, without needing to restructure the low-level
             * primitives themselves to be interruptible.
             */
            spi_flash_fat_scan_t synth;
            uint32_t first_data_sector = SECTOR_DE_CLUSTER(old_cluster);

            synth.total_data_clusters = 0U; /* unused below */
            synth.free_data_clusters = 0U;  /* unused below */
            synth.found_free_block = 1U;
            synth.free_block_first_cluster = old_cluster;
            synth.free_block_byte_addr = first_data_sector * ROOT_DIR_SECTOR_BYTES;

            if (!write_file_data_and_entry(dir_off, 0U, 0U /* skip FAT rewrite entirely */, &synth, name8, ext3, data, len)) {
                return 0;
            }
            debug_print("spi_flash_write_or_update_file: fast path (unchanged cluster count) - updated data+entry only\n");
            return 1;
        }

        /* SLOW PATH - cluster count actually changed (grew or shrank),
         * so the old chain genuinely needs freeing and a fresh one
         * needs allocating. */
        fat_free_chain(FAT1_LBA, old_cluster, old_num_clusters);
        fat_free_chain(FAT1_LBA + FAT_SECTORS, old_cluster, old_num_clusters);

        spi_flash_probe_fat_scan(&scan);
        if (!scan.found_free_block) {
            debug_print("spi_flash_write_or_update_file: no free block after freeing the old chain - aborting\n");
            return 0;
        }
        if (!write_file_data_and_entry(dir_off, 0U, 1U, &scan, name8, ext3, data, len)) {
            return 0;
        }
        debug_print("spi_flash_write_or_update_file: updated existing entry in place (slow path, cluster count changed)\n");
        return 1;
    }

    spi_flash_probe_fat_scan(&scan);
    if (!scan.found_free_block) {
        debug_print("spi_flash_write_or_update_file: no free block - aborting\n");
        return 0;
    }
    {
    uint8_t needs_terminator;

    if (!dir_find_end_marker_offset(&dir_off, &needs_terminator)) {
        debug_print("spi_flash_write_or_update_file: root directory full (no end-of-directory marker AND no reusable deleted (0xE5) slot) - aborting\n");
        return 0;
    }
    if ((dir_off + (needs_terminator ? 64U : 32U)) > ROOT_DIR_BYTES) {
        debug_print("spi_flash_write_or_update_file: not enough room for the new entry - aborting\n");
        return 0;
    }
    if (!write_file_data_and_entry(dir_off, needs_terminator, 1U, &scan, name8, ext3, data, len)) {
        return 0;
    }
    }
    debug_print("spi_flash_write_or_update_file: created new entry\n");
    return 1;
}

/* Aqui dentro habia un "uint8_t fat[FAT_BYTES]": un array de tamano
 * VARIABLE, porque FAT_BYTES sale de la geometria leida del volumen. Eso
 * son hasta 4 kB de pila que gcc marca como "dynamic" en el .su y que
 * tools/pila.py NO puede acotar - o sea, justo el tipo de gasto que la
 * comprobacion de pila no ve venir. Pasa al borrador comun.
 *
 * El #define en vez de un puntero: ver la explicacion en
 * probe_fat_scan_interno. Con puntero, sizeof(fat) valdria 4.
 *
 * Y los sizeof(fat) de dentro pasan a decir FAT_BYTES a proposito: el
 * borrador mide 4096 siempre, pero la FAT de verdad suele ser mas corta, y
 * leer de mas en un bus a 16 us por byte se nota. */
#define fat s_fat
static uint32_t read_file_by_name_interno(const char name8[8], const char ext3[3],
                                          uint8_t *out_buf, uint32_t out_buf_size);

uint32_t spi_flash_read_file_by_name(const char name8[8], const char ext3[3],
                                     uint8_t *out_buf, uint32_t out_buf_size)
{
    uint32_t n;

    if (!borrador_coge(BORRADOR_FAT)) {
        return 0U;
    }
    n = read_file_by_name_interno(name8, ext3, out_buf, out_buf_size);
    borrador_suelta(BORRADOR_FAT);
    return n;
}

static uint32_t read_file_by_name_interno(const char name8[8], const char ext3[3],
                                          uint8_t *out_buf, uint32_t out_buf_size)
{
    uint8_t sector[ROOT_DIR_SECTOR_BYTES];
    uint32_t i, sec;
    uint32_t nsec = ROOT_DIR_SECTORS;

    /* La raiz ENTERA. Ver ROOT_DIR_SECTORS. */
    for (sec = 0U; sec < nsec; sec++) {
    spi_flash_read((ROOT_DIR_LBA + sec) * ROOT_DIR_SECTOR_BYTES, sector, sizeof(sector));

    for (i = 0U; i < (sizeof(sector) / 32U); i++) {
        const uint8_t *e = &sector[i * 32U];
        uint8_t match;
        uint32_t j;

        if (e[0] == 0x00U) {
            return 0U; /* end of directory */
        }
        if ((e[0] == 0xE5U) || (e[11] == 0x0FU) || ((e[11] & 0x18U) != 0U)) {
            continue; /* deleted / long-filename fragment / volume-label / directory */
        }

        match = 1U;
        for (j = 0U; j < 8U; j++) {
            if (e[j] != (uint8_t)name8[j]) { match = 0U; break; }
        }
        for (j = 0U; match && (j < 3U); j++) {
            if (e[8U + j] != (uint8_t)ext3[j]) { match = 0U; break; }
        }
        if (!match) {
            continue;
        }

        {
            uint16_t cluster = (uint16_t)(e[26] | ((uint16_t)e[27] << 8));
            uint32_t size = (uint32_t)e[28] | ((uint32_t)e[29] << 8)
                           | ((uint32_t)e[30] << 16) | ((uint32_t)e[31] << 24);
            uint32_t remaining = (size < out_buf_size) ? size : out_buf_size;
            uint32_t written = 0U;

            spi_flash_read(FAT1_LBA * ROOT_DIR_SECTOR_BYTES, fat, FAT_UTIL);
            /*
             * 0xFF8 NO ES EL TOPE DEL VOLUMEN - 08/10/2026, de la revision
             * a fondo de ese dia.
             *
             * 0xFF8 es el valor a partir del cual una entrada de FAT12
             * significa "fin de cadena" -lo dice el FORMATO-. Lo que NO
             * dice es que el numero sea un cluster que exista: un volumen
             * de 200 clusters tiene clusters del 2 al 201, y los 3.886
             * numeros que quedan por debajo de 0xFF8 no son ninguno.
             *
             * Con la FAT sana da igual, porque las cadenas solo llevan a
             * clusters de verdad. Pero la FAT la escribe el PC, y una FAT
             * a medias -apagon mientras Windows la actualiza- o un volumen
             * que ya no es el que se formateo llevan a cualquier numero. Y
             * entonces SECTOR_DE_CLUSTER() da una direccion por encima del
             * final del disco, o sea LA ZONA ALTA, que es donde viven las
             * bases de datos. Aqui solo se leeria basura; en
             * vol_lee_fichero() -mismo fallo, mismo dia- esa basura se
             * COPIA.
             *
             * El arreglo es acotar tambien por arriba, con la misma cota
             * que ya usan cadena_ultimo_interno() y fichero_busca_interno()
             * para el PRIMER cluster: 2 + DATA_CLUSTER_COUNT. Una cadena
             * que se sale se corta ahi, y lo que se haya leido hasta
             * entonces es lo que se devuelve - que es lo que ya pasaba con
             * una cadena que acababa antes de tiempo.
             */
            while ((cluster >= 2U) && (cluster < 0xFF8U)
                   && ((uint32_t)cluster < (2U + DATA_CLUSTER_COUNT))
                   && (remaining > 0U)) {
                uint32_t data_sector = SECTOR_DE_CLUSTER(cluster);
                uint32_t chunk = (remaining < CLUSTER_BYTES) ? remaining : CLUSTER_BYTES;

                spi_flash_read(data_sector * ROOT_DIR_SECTOR_BYTES, out_buf + written, chunk);
                written += chunk;
                remaining -= chunk;
                cluster = fat12_entry(fat, cluster);
            }
            return written;
        }
    }
    }
    return 0U; /* not found */
}
#undef fat

/* --- async (non-blocking) block write - see spi_flash.h's comment --- */

typedef enum {
    ABLK_ERASE_SEND = 0,
    ABLK_ERASE_WAIT,
    ABLK_PROGRAM_SEND,
    ABLK_PROGRAM_WAIT,
    ABLK_DONE,
} ablk_phase_t;

typedef struct {
    uint8_t  active;
    uint8_t  phase; /* ablk_phase_t */
    uint32_t block_addr;
    const uint8_t *data4k;
    uint32_t page_index;
} spi_flash_async_block_t;

__attribute__((noinline))
static void spi_flash_async_write_block_start(spi_flash_async_block_t *op, uint32_t block_addr, const uint8_t *data4k)
{
    op->active = 1U;
    op->block_addr = block_addr & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);
    op->data4k = data4k;
    op->page_index = 0U;
    op->phase = (uint8_t)ABLK_ERASE_SEND;
}

/* Advances `op` by one small step - a single status-register check
 * (cheap), or one ~4ms page-program transfer, or issuing the erase
 * command itself (also cheap - just 4 command/address bytes, the
 * actual erase happens in the chip's own background circuitry AFTER
 * this returns, which is exactly what ABLK_ERASE_WAIT then polls for
 * instead of blocking on). NEVER blocks for the tens-to-hundreds-of-ms
 * erase/program time itself - see spi_flash.h's comment. Returns 1
 * once the whole block is done. */
static uint8_t spi_flash_async_write_block_poll(spi_flash_async_block_t *op)
{
    if (!op->active) {
        return 1U;
    }

    switch ((ablk_phase_t)op->phase) {
    case ABLK_ERASE_SEND:
        spi_write_enable();
        f_cs(0);
        delay_us_approx(1);
        (void)spi_xfer_byte(CMD_SECTOR_ERASE_4K);
        (void)spi_xfer_byte((uint8_t)(op->block_addr >> 16));
        (void)spi_xfer_byte((uint8_t)(op->block_addr >> 8));
        (void)spi_xfer_byte((uint8_t)(op->block_addr));
        f_cs(1);
        op->phase = (uint8_t)ABLK_ERASE_WAIT;
        return 0U;

    case ABLK_ERASE_WAIT:
        if ((spi_read_status1() & 0x01U) != 0U) {
            return 0U; /* still busy - try again next poll, no blocking wait */
        }
        op->phase = (uint8_t)ABLK_PROGRAM_SEND;
        return 0U;

    case ABLK_PROGRAM_SEND:
        spi_page_program_send(op->block_addr + (op->page_index * FLASH_PAGE_SIZE),
                               op->data4k + (op->page_index * FLASH_PAGE_SIZE));
        op->phase = (uint8_t)ABLK_PROGRAM_WAIT;
        return 0U;

    case ABLK_PROGRAM_WAIT:
        if ((spi_read_status1() & 0x01U) != 0U) {
            return 0U;
        }
        op->page_index++;
        if (op->page_index >= (FLASH_SECTOR_SIZE / FLASH_PAGE_SIZE)) {
            op->phase = (uint8_t)ABLK_DONE;
        } else {
            op->phase = (uint8_t)ABLK_PROGRAM_SEND;
        }
        return 0U;

    case ABLK_DONE:
    default:
        op->active = 0U;
        return 1U;
    }
}

/* --- async (non-blocking) file save, fast path only - see spi_flash.h's comment --- */

typedef enum {
    ASAVE_IDLE = 0,
    ASAVE_DATA_BLOCK,
    ASAVE_ENTRY_BLOCK,
} asave_phase_t;

/* Module-global, single-outstanding-operation state - see
 * spi_flash.h's comment on why only one async save can be in flight
 * at a time. s_async_scratch is the only extra static RAM this adds
 * (4KB, permanent - the block image has to live somewhere across many
 * poll() calls, and this project avoids heap allocation entirely -
 * see e.g. spi_flash_block_read_modify_write()'s comment on why its
 * OWN 4KB scratch buffer is stack-local instead: that one is a single
 * blocking call with no need to persist across ticks, this one is the
 * opposite case). Reused for BOTH phases (data block, then entry
 * block) one at a time, never both simultaneously. */
static uint8_t s_async_scratch[FLASH_SECTOR_SIZE];
static spi_flash_async_block_t s_async_block_op;
static uint8_t s_async_phase = (uint8_t)ASAVE_IDLE;

/* Lo pregunta espera_chip_libre(), alla arriba, que no puede ver ni esta
 * variable ni este enumerado porque se declaran aqui. Ver su comentario. */
static uint8_t s_async_phase_es_reposo(void)
{
    return (uint8_t)(s_async_phase == (uint8_t)ASAVE_IDLE);
}
static uint32_t s_async_dir_off;
static uint16_t s_async_cluster;
static char s_async_name8[8];
static char s_async_ext3[3];
static uint32_t s_async_data_len;

/*
 * ======================================================================
 * ¿LA CADENA DE ESTE FICHERO ES SEGUIDA? - 01/11/2026.
 * ======================================================================
 *
 * EL PORQUE, con el cronometro del usuario delante. Su fila "Vuelta del
 * bucle" marcaba `max 200 pol 176`: la peor vuelta, 200 ms, y 176 en el
 * bloque de polls. Ahi lo unico que puede durar eso es guardar
 * CONFIG.CSV.
 *
 * El guardado normal va a trocitos -una pagina de 256 bytes por vuelta,
 * ver spi_flash_async_save_poll()- y no se nota. Pero el camino rapido
 * se NIEGA si la cadena de clusters no es seguida, porque escribe `len`
 * bytes de corrido desde el primer cluster, y entonces settings_poll()
 * cae al BLOQUEANTE: borrar 4 kB y regrabarlos de una sentada por un SPI
 * a patadas a 16 us por byte, mas el bloque del directorio. Son los 176
 * ms, y la cuenta cuadra al milisegundo.
 *
 * Y una cadena rota NO SE ARREGLA SOLA: se queda rota para siempre, asi
 * que todos los guardados pasan a ser bloqueantes. Como apply_lo_tune()
 * marca los ajustes sucios en cada clic del mando, sale un paron cada
 * pocos segundos mientras se sintoniza.
 *
 * Esto es la pregunta suelta, para que settings.c pueda arreglarlo AL
 * ARRANCAR -donde 176 ms no se ven- en vez de pagarlos cada vez. Es
 * exactamente la misma comprobacion que hace el camino rapido ahi abajo,
 * escrita una sola vez y llamada desde los dos sitios.
 */
/*
 * ======================================================================
 * *** Y LOS CLUSTERS SE CUENTAN EN CLUSTERS, NO EN SECTORES - 10/11/2026,
 * avisado por un usuario: los ajustes dejaron de guardarse. ***
 * ======================================================================
 *
 * Esta funcion y spi_flash_async_save_start() median cuantos clusters
 * ocupa el fichero DIVIDIENDO POR 512, mientras que cadena_ultimo(), con
 * la que comparan, cuenta clusters DE VERDAD. Mientras el volumen tuvo un
 * sector por cluster las dos cuentas daban lo mismo y nadie lo noto.
 *
 * Pero el formateador de la propia radio pone clusters de 4 kB desde el
 * 06/10/2026 -ver formato.c, y ahi esta explicado por que-. En un disco
 * formateado por la radio:
 *
 *     CONFIG.CSV mide 2.048 -> ocupa UN cluster, y la cuenta decia CUATRO
 *     MEM.CSV    mide ~300  -> ocupa UN cluster, y la cuenta decia UNO
 *
 * O sea que para CONFIG.CSV la comparacion NO PODIA CUADRAR NUNCA, y para
 * MEM.CSV cuadraba siempre. Esa es, entera, la averia que conto el
 * usuario: las memorias se guardan y los ajustes no. Cualquier fichero de
 * 512 bytes o menos se libra; los demas no.
 *
 * Lo que arrastraba:
 *
 *   - el camino suave se negaba SIEMPRE, asi que cada guardado de ajustes
 *     eran 176 ms bloqueando el bucle principal. El 01/11/2026 eso se leyo
 *     como "su cadena esta rota" y se curo subiendo el antirrebote de 3 a
 *     30 segundos. La cadena no estaba rota: la prueba estaba mal;
 *   - y settings_cadena_repara() borraba y reescribia CONFIG.CSV en CADA
 *     arranque de CADA radio con el disco formateado por ella misma,
 *     porque la condicion que mira no podia ser cierta jamas.
 *
 * Ningun banco lo veia: sim/ajustes_flash.c corre sobre fat12_vacio.img,
 * que tiene un sector por cluster. Lo fija ahora sim/cadena_spc.c, que
 * formatea con el formateador de la radio antes de preguntar.
 */
uint8_t spi_flash_cadena_seguida(const char name8[8], const char ext3[3])
{
    uint32_t dir_off, old_size, cuantos, ultimo, saltos, n;
    uint16_t old_cluster;

    if (!geo_lee()) {
        return 0U;   /* volumen que no sabemos escribir: no hay nada que decir */
    }
    if (!dir_find_entry(name8, ext3, &dir_off, &old_cluster, &old_size)) {
        return 0U;   /* no esta: que lo cree quien toque, por el camino normal */
    }
    n = (old_size + (CLUSTER_BYTES - 1U)) / CLUSTER_BYTES;
    if (n == 0U) { n = 1U; }

    if (!cadena_ultimo((uint32_t)old_cluster, &ultimo, &cuantos, &saltos)) {
        return 0U;
    }
    return (uint8_t)((cuantos == n) && (saltos == 0U)
                     && (ultimo == ((uint32_t)old_cluster + cuantos - 1U)));
}

uint8_t spi_flash_async_save_start(const char name8[8], const char ext3[3],
                                    const uint8_t *data, uint32_t len)
{
    uint32_t dir_off;
    uint16_t old_cluster;
    uint32_t old_size;
    uint32_t new_num_clusters;
    uint32_t old_num_clusters;
    uint32_t i;
    uint32_t first_data_sector;

    /* CLUSTER_BYTES y no 512: ver el comentario de
     * spi_flash_cadena_seguida(), que llevaba la misma cuenta mal. Y la
     * geometria se relee aqui, que es donde se usa, porque el volumen
     * puede haber cambiado por USB desde el guardado anterior. */
    if (!geo_lee()) {
        return 0U;
    }
    new_num_clusters = (len + (CLUSTER_BYTES - 1U)) / CLUSTER_BYTES;
    if (new_num_clusters == 0U) {
        new_num_clusters = 1U;
    }
    if (len > FLASH_SECTOR_SIZE) {
        return 0U; /* too big for the fast path (and for the slow one too, for that matter) */
    }
    if (!dir_find_entry(name8, ext3, &dir_off, &old_cluster, &old_size)) {
        return 0U; /* no existing entry - not the fast path, caller should create one the normal (blocking) way first */
    }
    old_num_clusters = (old_size + (CLUSTER_BYTES - 1U)) / CLUSTER_BYTES;
    if (old_num_clusters == 0U) {
        old_num_clusters = 1U;
    }
    if (old_num_clusters != new_num_clusters) {
        return 0U; /* cluster count would change - not the fast path, see spi_flash.h's comment */
    }

    /*
     * LA CADENA, QUE AQUI NO SE MIRABA EN ABSOLUTO - 08/10/2026, de la
     * revision a fondo de ese dia.
     *
     * Este camino escribe `len` bytes SEGUIDOS a partir de la direccion
     * del primer cluster (ver el bloque de abajo: lee el bloque de 4 kB,
     * empalma los datos y lo regraba). O sea que da por hecho dos cosas:
     * que la cadena del fichero sigue siendo la de la vez anterior y que
     * sus clusters son CONTIGUOS. De la primera se enteraba por las malas
     * -lo mismo que le paso al camino bloqueante el 25/09/2026: guardado
     * "correcto" y cero claves al arrancar, porque la lectura si sigue la
     * cadena-; de la segunda, ni eso: con el fichero fragmentado los
     * bytes van encima de los clusters que hay fisicamente detras del
     * primero, que son DE OTRO FICHERO.
     *
     * Y aqui no habia ni una llamada a cadena_ultimo(), mientras que
     * spi_flash_write_or_update_file() -que hace lo MISMO, solo que
     * bloqueando- si la tenia desde el 25/09/2026. Se pone la misma
     * comprobacion, con las dos condiciones de contiguidad explicadas
     * alli: saltos == 0 y ultimo == primero + n - 1.
     *
     * Decir que no es barato: devolver 0 manda a quien llama al camino
     * bloqueante (ver settings_poll()), que sabe reconstruir la cadena.
     * Lo unico que se pierde es el guardado suave de esa vez. Cuesta leer
     * la FAT, que al lado de los dos borrados de 4 kB que viene detras no
     * es nada.
     */
    {
        uint32_t ultimo = 0U, cuantos = 0U, saltos = 0U;

        if (!cadena_ultimo((uint32_t)old_cluster, &ultimo, &cuantos, &saltos) ||
            (cuantos != old_num_clusters) || (saltos != 0U) ||
            (ultimo != ((uint32_t)old_cluster + cuantos - 1U))) {
            debug_print("spi_flash_async_save_start: la cadena de la entrada no cuadra o no es seguida - que lo haga el camino bloqueante\n");
            return 0U;
        }
    }

    /*
     * EL CAMINO ASINCRONO, CON LAS DOS MISMAS CORRECCIONES - 30/09/2026.
     * Ver el comentario de escribe_datos_fichero(): aqui habia exactamente
     * la misma linea, y por tanto los mismos dos fallos.
     *
     * Aqui no se puede partir el trabajo en dos bloques como alli, porque
     * esta maquina de estados escribe UN bloque y luego la entrada de
     * directorio. Asi que si el fichero cruza una frontera de 4 kB, este
     * camino DICE QUE NO (devuelve 0) y quien llama se va al bloqueante,
     * que si sabe partirlo. Decir que no es barato: con CONFIG.CSV pasa en
     * dos de las ocho posiciones posibles dentro del bloque, y lo unico que
     * se pierde es el guardado rapido de esa vez.
     */
    {
        uint32_t addr = (uint32_t)SECTOR_DE_CLUSTER(old_cluster)
                        * ROOT_DIR_SECTOR_BYTES;
        uint32_t bloque = addr & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);
        uint32_t off = addr - bloque;

        if ((off + len) > (uint32_t)FLASH_SECTOR_SIZE) {
            return 0U;   /* cruza de bloque: que lo haga el camino lento */
        }

        /* Se LEE el bloque antes de tocarlo, para conservar lo que haya de
         * los vecinos, y los datos se colocan en su sitio dentro de el. */
        spi_flash_read(bloque, s_async_scratch, FLASH_SECTOR_SIZE);
        for (i = 0U; i < len; i++) {
            s_async_scratch[off + i] = data[i];
        }
        spi_flash_async_write_block_start(&s_async_block_op, bloque, s_async_scratch);
        first_data_sector = 0U;   /* ya no se usa: la direccion la manda `bloque` */
        (void)first_data_sector;
    }

    s_async_dir_off = dir_off;
    s_async_cluster = old_cluster;
    for (i = 0U; i < 8U; i++) { s_async_name8[i] = name8[i]; }
    for (i = 0U; i < 3U; i++) { s_async_ext3[i] = ext3[i]; }
    s_async_data_len = len;
    s_async_phase = (uint8_t)ASAVE_DATA_BLOCK;
    return 1U;
}

/*
 * ======================================================================
 * PREGUNTAR SIN AVANZAR - 24/10/2026.
 * ======================================================================
 *
 * Encontrado en la revision a fondo pedida por el usuario, y es de los que
 * se llevan por delante algo que el usuario SI nota.
 *
 * spi_flash_async_save_poll() NO es una consulta: avanza la maquina de
 * estados y devuelve DONE o ERROR UNA SOLA VEZ -despues deja la fase en
 * reposo y todo el que pregunte vera IDLE-. Su cabecera lo dice: "llamalo
 * una vez por vuelta del bucle principal".
 *
 * Y tenia DOS dueños. icao24_db.c lo usaba como si fuera un predicado sin
 * efectos, solo para saber si la flash esta ocupada antes de leerla:
 *
 *     if (spi_flash_async_save_poll() == SPI_FLASH_ASYNC_BUSY) { return; }
 *
 * Compara unicamente contra BUSY. Si esa llamada es justo la que TERMINA el
 * guardado, se lleva el DONE y lo tira. Y entonces settings.c, que mira la
 * misma funcion mas abajo en la misma vuelta, recibe IDLE: no casa ni con
 * DONE ni con ERROR, asi que no baja su bandera y
 * s_async_save_in_progress SE QUEDA A UNO PARA SIEMPRE.
 *
 * A partir de ahi, y hasta reiniciar: CONFIG.CSV no se vuelve a guardar -ni
 * frecuencia, ni modo, ni volumen, ni calibracion del tactil-, el contador
 * de guardados de la ventana de Informacion se queda clavado, y encima
 * settings_hay_faena() devuelve cierto siempre, con lo que el bucle
 * principal vuelve a leer los treinta y cinco campos de los extras en cada
 * vuelta - la regresion que se quito el 05/10/2026, de vuelta y permanente.
 *
 * Para dispararlo basta con tener ICAO24.BIN cargado y HFDL escuchando: cada
 * avion nuevo pregunta, y cada cambio de frecuencia arranca un guardado tres
 * segundos despues.
 *
 * Asi que quien solo quiera SABER si el chip esta ocupado pregunta aqui, que
 * no toca nada. El avance se queda con un solo dueño, settings.c.
 */
uint8_t spi_flash_async_save_en_vuelo(void)
{
    return (uint8_t)(s_async_phase != (uint8_t)ASAVE_IDLE);
}

spi_flash_async_status_t spi_flash_async_save_poll(void)
{
    if (s_async_phase == (uint8_t)ASAVE_IDLE) {
        return SPI_FLASH_ASYNC_IDLE;
    }

    if (s_async_phase == (uint8_t)ASAVE_DATA_BLOCK) {
        if (!spi_flash_async_write_block_poll(&s_async_block_op)) {
            return SPI_FLASH_ASYNC_BUSY;
        }
        /* Data block done - read the root directory's block (single
         * blocking READ, fast - reads aren't the bottleneck, only
         * erase/program are, see spi_flash.h's comment), splice in the
         * updated entry (name/ext/cluster unchanged, only the size and
         * placeholder dates get rewritten - same fields
         * write_file_data_and_entry() sets), and kick off the entry
         * block's async write. */
        {
            /*
             * EL BLOQUE DE LA ENTRADA, NO EL PRIMERO DEL RAIZ - 08/10/2026,
             * de la revision a fondo de ese dia.
             *
             * Aqui habia DOS fallos en las mismas dos lineas, y los dos
             * salen de la misma frase dada por hecha: "la entrada esta en
             * el primer bloque de 4 kB del directorio raiz".
             *
             *   1) `dir_block_addr` se calculaba como RAIZ_ABS redondeado
             *      hacia abajo, o sea SIEMPRE el primer bloque del raiz.
             *      Pero el raiz mide hasta 32 sectores -16 kB, ocho
             *      bloques de borrado- desde que se arreglo lo de recorrer
             *      la raiz entera (05/10/2026, ver ROOT_DIR_SECTORS), asi
             *      que la entrada de CONFIG.CSV puede vivir en cualquiera
             *      de esos ocho. Con la entrada en el segundo bloque esto
             *      borraba y regrababa el PRIMERO: la entrada que se
             *      queria actualizar se quedaba como estaba y, de paso, se
             *      regrababa un bloque con el contenido de otro sitio.
             *
             *   2) `off_in_block` salia de s_async_dir_off, que es el
             *      desplazamiento desde el principio del directorio raiz
             *      ENTERO -hasta 16.384-, y luego se indexaba
             *      s_async_scratch[], que mide 4.096. O sea 32 bytes
             *      escritos FUERA del array, en .bss, justo encima de
             *      s_async_block_op, s_async_dir_off, s_async_cluster y
             *      compania: la propia maquina de estados que esta
             *      corriendo. Corrupcion silenciosa de variables, con la
             *      direccion de borrado entre ellas.
             *
             * El arreglo es dejar de suponer donde esta la entrada y
             * calcularlo de su posicion REAL: RAIZ_ABS + s_async_dir_off,
             * redondeado hacia abajo a frontera de 4 kB para el bloque, y
             * lo que sobra para el desplazamiento dentro de el. Asi las
             * dos cuentas describen el mismo sitio y el indice no puede
             * pasar de 4.095 por construccion.
             *
             * Y aun asi se comprueba que la entrada de 32 bytes cabe
             * entera en el bloque, porque el precio de equivocarse es
             * escribir en .bss: si no cuadrara -no puede, con la
             * geometria que geo_lee() admite, pero el if es gratis- se
             * abandona el camino asincrono y se devuelve ERROR, que es
             * como se le dice a quien llama que este guardado hay que
             * hacerlo por el camino bloqueante.
             */
            uint32_t entrada_abs = RAIZ_ABS + s_async_dir_off;
            uint32_t dir_block_addr = entrada_abs & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);
            uint32_t off_in_block = entrada_abs - dir_block_addr;
            uint8_t *e;
            uint32_t i;

            /*
             * Y LO PRIMERO: ¿HACE FALTA TOCARLA? - 30/10/2026.
             *
             * El mismo trato que el camino bloqueante, y por el mismo
             * motivo: este es el guardado que de verdad corre en cada
             * cambio de ajustes, y borrar 4 kB del directorio para
             * reescribir una entrada identica es lo que le costo 124
             * nombres a un usuario. Ver entrada_ya_dice_lo_mismo().
             *
             * Aqui se nota el doble, ademas: este camino existe para no
             * congelar el bucle principal, y lo que se quita es un
             * borrado entero de los dos que hacia.
             */
            if (entrada_ya_dice_lo_mismo(s_async_dir_off, s_async_name8,
                                         s_async_ext3, s_async_cluster,
                                         s_async_data_len)) {
                debug_print("spi_flash_async_save: la entrada ya dice lo mismo - done sin tocar el directorio\n");
                s_async_phase = (uint8_t)ASAVE_IDLE;
                return SPI_FLASH_ASYNC_DONE;
            }

            if ((off_in_block + 32U) > (uint32_t)FLASH_SECTOR_SIZE) {
                debug_print("spi_flash_async_save: la entrada de directorio no cabe en su bloque - se abandona el camino asincrono, hay que guardar por el bloqueante\n");
                s_async_phase = (uint8_t)ASAVE_IDLE;
                return SPI_FLASH_ASYNC_ERROR;
            }
            e = &s_async_scratch[off_in_block];

            spi_flash_read(dir_block_addr, s_async_scratch, FLASH_SECTOR_SIZE);
            for (i = 0U; i < 8U; i++) { e[i] = (uint8_t)s_async_name8[i]; }
            for (i = 0U; i < 3U; i++) { e[8U + i] = (uint8_t)s_async_ext3[i]; }
            e[11] = 0x20U;
            sello_pega(e);
            e[26] = (uint8_t)(s_async_cluster & 0xFFU);
            e[27] = (uint8_t)((s_async_cluster >> 8) & 0xFFU);
            e[28] = (uint8_t)(s_async_data_len & 0xFFU);
            e[29] = (uint8_t)((s_async_data_len >> 8) & 0xFFU);
            e[30] = (uint8_t)((s_async_data_len >> 16) & 0xFFU);
            e[31] = (uint8_t)((s_async_data_len >> 24) & 0xFFU);

            spi_flash_async_write_block_start(&s_async_block_op, dir_block_addr, s_async_scratch);
            s_async_phase = (uint8_t)ASAVE_ENTRY_BLOCK;
        }
        return SPI_FLASH_ASYNC_BUSY;
    }

    if (s_async_phase == (uint8_t)ASAVE_ENTRY_BLOCK) {
        if (!spi_flash_async_write_block_poll(&s_async_block_op)) {
            return SPI_FLASH_ASYNC_BUSY;
        }
        s_async_phase = (uint8_t)ASAVE_IDLE;
        debug_print("spi_flash_async_save: done\n");
        return SPI_FLASH_ASYNC_DONE;
    }

    s_async_phase = (uint8_t)ASAVE_IDLE;
    return SPI_FLASH_ASYNC_ERROR;
}

/* ======================================================================
 * QUE HAY POR ENCIMA DEL SISTEMA DE FICHEROS - 24/09/2026
 *
 * Ver el comentario de spi_flash_alta_t en spi_flash.h para el porque.
 * Aqui solo el como. SOLO LEE.
 *
 * NO SE FIA DE NADA DE LO ESCRITO. Ni del codigo de capacidad del JEDEC
 * -un chip clonado, o uno que alguien haya cambiado por otro mas grande,
 * contesta lo que le parezca- ni de los 2048 sectores que decia el
 * comentario del 17/08/2026. Las dos cosas se MIDEN aqui:
 *
 *   el tamaño del chip, por ALIAS. Una flash SPI NOR no tiene mas
 *   direcciones que su tamaño: los bits de arriba de la direccion se
 *   pierden, asi que leer en 2 MB de un chip de 2 MB devuelve lo mismo
 *   que leer en 0. Buscando la primera potencia de dos que devuelve lo
 *   mismo que el byte 0 sale la capacidad de verdad, diga lo que diga el
 *   identificador. Funciona porque el sector 0 es el arranque del FAT y
 *   NO es uniforme - si lo fuera, cualquier direccion "coincidiria" y la
 *   medida no valdria, asi que eso tambien se comprueba.
 *
 *   el tamaño del sistema de ficheros, leyendo su propio BPB: bytes por
 *   sector en el desplazamiento 11 y numero de sectores en el 19 (o en
 *   el 32 si el primero es cero, que es lo que hace FAT32).
 *
 * Lo que queda por encima de lo segundo y por debajo de lo primero es lo
 * unico que se mira - y, si algun dia se escribe, lo unico donde.
 * ====================================================================== */

#define ALTA_BLOQUE  4096UL   /* el bloque de borrado del chip */
#define ALTA_MUESTRA 32U      /* bytes que se miran del principio de cada uno */

/* La firma que el Makefile pega al final de cada update4.bin. Si aparece
 * por aqui arriba, es que hay una imagen guardada y esto no se toca. */
static const uint8_t k_firma_update4[8] = {
    0x8FU, 0x25U, 0xC8U, 0x65U, 0x59U, 0x9CU, 0x55U, 0x31U
};

/*
 * Capacidad USABLE, medida por alias. "Usable" y no "real" a proposito:
 * el comando 0x03 lleva tres bytes de direccion, o sea que lo mas alto
 * que se puede pedir es 0xFFFFFF - 16 MB justos-. Un chip de 32 MB
 * necesitaria el modo de cuatro bytes, que este controlador no usa, asi
 * que de uno asi se aprovecharian los primeros 16 MB y ya.
 *
 * Por eso, si no se encuentra alias hasta los 8 MB, la respuesta es 16 MB
 * y no "no se ha podido medir": un chip que no da la vuelta en 8 MB tiene
 * al menos 16, y 16 es todo lo que se puede usar. La primera version
 * devolvia 0 en ese caso, que dejaba sin almacen justo al chip mas
 * grande que tiene sentido poner (el W25Q128).
 *
 * Devuelve 0 solo cuando el metodo no vale: si el sector 0 fuese uniforme,
 * cualquier direccion "coincidiria" y la medida no significaria nada.
 */
/* Una ventana de 64 bytes sirve para medir el alias solo si NO es toda
 * igual: una zona borrada (0xFF) o a ceros coincide con cualquier otra
 * zona borrada y no demuestra nada. */
static uint8_t ventana_vale(const uint8_t *v)
{
    uint32_t i;

    for (i = 1U; i < 64U; i++) {
        if (v[i] != v[0]) { return 1U; }
    }
    return 0U;
}

/*
 * TRES VENTANAS Y NO UNA - 20/10/2026, preguntado por el usuario.
 *
 * "¿Puede ser que un chip de 2 MB lo estemos viendo como de 1?"
 *
 * Con una sola comparacion de 64 bytes, si: bastaria que en 0x100000
 * hubiera por casualidad los mismos 64 bytes que en 0 -una copia del
 * sector de arranque, por ejemplo- para declarar un alias que no existe y
 * anunciar la mitad del chip. Es improbable, pero "improbable" no es una
 * razon: es lo que se dice justo antes de que pase.
 *
 * Asi que se comparan TRES ventanas repartidas -el principio, un cuarto y
 * la mitad del tamaño candidato- y tienen que coincidir las tres. Que
 * casen 64 bytes por casualidad puede pasar; que casen 192 repartidos por
 * todo el chip, no.
 *
 * Y una ventana toda igual NO CUENTA: en una zona borrada cualquier
 * direccion "coincide" con cualquier otra. Si no quedan al menos dos
 * ventanas con contenido, este metodo no sabe medir y se dice -se
 * devuelve 0- en vez de inventarse un tamaño; entonces manda el codigo
 * JEDEC, que es lo que ya hacia con el chip recien borrado.
 *
 * Cuesta cuatro lecturas de 64 bytes mas por tamaño candidato, una vez al
 * arrancar.
 */
/*
 * CUANTAS VENTANAS SE COMPARAN - 20/10/2026.
 *
 * Tres en la aplicacion y UNA en el cargador, y no por gusto: el cargador
 * son 32 kB justos y ya no cabe nada mas. Lo que se pierde con una sola es
 * la defensa contra un alias falso, o sea contra una copia casual del
 * principio del chip mas arriba, y ese error hace contestar DE MENOS: el
 * cargador anunciaria un disco mas pequeño del que hay, que es molesto y
 * no rompe nada. Contestar de mas, que es lo unico grave, sigue siendo
 * imposible por construccion - ver el comentario de la regla asimetrica.
 *
 * La aplicacion, que es quien escribe las bases de datos y quien formatea,
 * se queda con las tres.
 */
#ifdef CARGADOR_ARRANQUE
#define VENTANAS 1U
#else
#define VENTANAS 3U
#endif

static uint32_t alta_mide_tam(void)
{
    uint8_t base[VENTANAS][64];
    uint8_t otro[64];
    uint32_t tam;
    uint32_t i, k;

    for (tam = 1UL << 17; tam < (1UL << 24); tam <<= 1) {
        uint32_t off[VENTANAS];
        uint8_t  valen = 0U, casan = 0U;

        /*
         * LAS TRES VENTANAS VAN DONDE SEGURO HAY DATOS - 20/10/2026.
         *
         * Antes iban a 0, tam/4 y tam/2, o sea repartidas por el chip. Y
         * eso suena bien hasta que el chip esta recien formateado: de los
         * primeros kilobytes para arriba es todo 0xFF, asi que dos de las
         * tres ventanas no valen y la medida se queda sin hacer. Entonces
         * manda el codigo JEDEC - y un codigo que miente no tiene arreglo.
         *
         * Pegadas al principio hay datos SIEMPRE en cualquier volumen FAT:
         * el sector de arranque, la tabla de asignacion y el directorio
         * raiz. Y sirven igual de bien, porque lo que se compara no es "el
         * chip entero" sino si la direccion tam+off devuelve lo mismo que
         * off. Da igual donde caiga off con tal de que tenga algo escrito.
         *
         * Y ademas es lo que mata el alias falso: una copia suelta del
         * principio un megabyte mas arriba engaña a la ventana de 0, pero
         * no a las otras dos.
         */
        off[0] = 0UL;
#if VENTANAS > 1
        off[1] = 0x1000UL;
        off[2] = 0x4000UL;
#endif

        for (k = 0U; k < VENTANAS; k++) {
            spi_flash_read(off[k], base[k], sizeof base[k]);
            if (!ventana_vale(base[k])) { continue; }
            valen++;
            spi_flash_read(tam + off[k], otro, sizeof otro);
            for (i = 0U; i < sizeof otro; i++) {
                if (otro[i] != base[k][i]) { break; }
            }
            if (i == sizeof otro) { casan++; }
        }
        /* Sin al menos dos ventanas con contenido no hay con que decidir:
         * se deja que conteste el codigo JEDEC. */
        /*
         * LA REGLA ES ASIMETRICA A PROPOSITO - 20/10/2026.
         *
         * Las dos respuestas no cuestan lo mismo si uno se equivoca:
         *
         *   decir "aqui da la vuelta" (o sea, el chip es MAS PEQUEÑO)
         *      se puede equivocar: si los datos de arriba repiten por
         *      casualidad a los de abajo, parece una vuelta que no existe.
         *      Por eso hacen falta DOS ventanas buenas que coincidan las
         *      dos, que es lo que se endurecio el 18/10;
         *
         *   decir "aqui no da la vuelta" (o sea, el chip es MAS GRANDE)
         *      NO se puede equivocar: en un chip de 'tam' bytes la
         *      direccion tam+k ES FISICAMENTE la direccion k, el chip
         *      ignora los bits de direccion que le sobran. Si una sola
         *      ventana buena sale distinta, hay mas chip. Punto.
         *
         * Y EL SUELO DE DOS VENTANAS SE QUITA, porque protegia de un error
         * que no hace daño y tapaba uno que si. Equivocarse con un alias
         * falso hace contestar de MENOS -se desaprovecha sitio y ya-;
         * quedarse sin medir hace mandar al codigo JEDEC, y un codigo que
         * miente contesta de menos tambien, pero ademas SIN POSIBILIDAD DE
         * CORREGIRLO. Lo que se mantiene de aquel endurecimiento es lo que
         * de verdad valia: una ventana toda igual no cuenta, y TODAS las
         * buenas tienen que coincidir.
         *
         * El caso que lo pedia: un chip recien formateado solo tiene datos
         * al principio, asi que solo la ventana de la direccion 0 vale. Con
         * el suelo de dos, eso era "no se" y mandaba el codigo. Que es lo
         * que le quito un megabyte a un usuario del repositorio:
         * W25Q16JVSIQ de 2 MB por la etiqueta de fabrica -lo mando en una
         * foto- y EF 40 14, o sea 1 MB, por el identificador.
         *
         * Y NO PUEDE CONTESTAR DE MAS, que es lo unico grave: para llegar a
         * un tamaño hay que haber DESCARTADO todos los de abajo, y
         * descartar es lo que no admite error. Si el alias de arriba fuera
         * falso, se contesta de menos.
         */
        if (valen < 1U) { return 0UL; }      /* ni una ventana con la que mirar */
        if (casan < valen) { continue; }     /* alguna difiere: hay mas chip */
        return tam;                          /* todas las buenas coinciden */
    }
    /* No da la vuelta por debajo de 16 MB: tiene 16 MB o mas, y 16 es el
     * tope de lo direccionable con tres bytes. Ver el comentario. */
    return 1UL << 24;
}

/*
 * LA CAPACIDAD DEL CHIP, BARATA Y CACHEADA - 02/10/2026.
 *
 * De esto cuelgan el tamaño del disco USB y donde empieza la zona alta, o
 * sea que se pregunta al arrancar y ANTES de enumerar el USB. Por eso no
 * vale spi_flash_mira_alta(), que recorre bloque a bloque y tarda una
 * decima por MB: esto son ocho lecturas de 64 bytes.
 *
 * DOS FUENTES, Y EN ESTE ORDEN, QUE NO ES CAPRICHO:
 *
 *  1. LA MEDIDA POR ALIAS (alta_mide_tam). Un chip de 2 MB leido en 2 MB
 *     devuelve lo que hay en 0, porque la direccion da la vuelta. Eso es
 *     una medida: se comprueba lo que el chip HACE.
 *
 *  2. EL CODIGO JEDEC, solo si la medida no vale. Vale cuando el chip esta
 *     recien borrado: los primeros 64 bytes son todos 0xFF, cualquier
 *     direccion "coincide" y el alias no distingue nada. Justo el caso de
 *     un chip nuevo recien soldado, que es cuando mas falta hace.
 *     Es peor fuente porque es lo que el chip DICE, y los clones mienten.
 *
 * Y UN SUELO DE 2 MB, que es la parte importante. Si las dos fuentes
 * fallan, la respuesta es 2 MB: lo que la radio ha tenido siempre.
 *
 * ANUNCIAR DE MENOS NO ROMPE NADA -se desaprovecha sitio-. ANUNCIAR DE MAS
 * SI: el disco USB le diria a Windows que tiene bloques que no existen, y
 * al escribir ahi la direccion daria la vuelta y machacaria el principio
 * del volumen. O sea que ante la duda, el numero pequeño.
 *
 * El techo son 16 MB porque el comando de lectura (0x03) lleva tres bytes
 * de direccion. Un chip de 32 MB pediria el modo de cuatro bytes, que este
 * controlador no usa; de uno asi se aprovecharian los primeros 16 MB.
 */
#define CAP_SUELO   (2UL * 1024UL * 1024UL)
#define CAP_TECHO   (16UL * 1024UL * 1024UL)

static uint32_t s_cap;        /* 0 = aun no se ha preguntado */

/*
 * Tirar la medida para que la siguiente pregunta vuelva a medir.
 *
 * Existe POR EL BANCO, y lo digo aqui para que nadie la use pensando que
 * sirve para algo mas: en la radio el chip no cambia en caliente. Sin
 * esto, sim/capacidad.c mediria el primer chip simulado y daria por bueno
 * ese numero para los otros tres, o sea que no comprobaria nada.
 *
 * Son ocho bytes de codigo y es lo que hace comprobable toda la cuenta del
 * tamaño del disco. Barato.
 */
void spi_flash_olvida_capacidad(void) { s_cap = 0UL; }

/*
 * LAS DOS FUENTES SE CRUZAN, Y SE COGE LA PEQUEÑA - 11/10/2026.
 *
 * De mirar el disco USB despues de un aviso del usuario sobre la unidad.
 * No es lo que le paso -eso era otra cosa- pero si es un camino por el que
 * esto puede anunciar MAS flash de la que hay, que es el unico fallo que el
 * comentario de aqui arriba llama grave.
 *
 * alta_mide_tam() busca donde da la vuelta la direccion. Cuando NO la
 * encuentra devuelve 16 MB, y eso no es una medida: es "no he encontrado el
 * alias por debajo de 16 MB". Son cosas distintas y se trataban igual. Un
 * chip de 8 MB que no de la vuelta -porque conteste 0xFF por encima de su
 * final, que los hay- se anunciaba como de 16: el disco USB le diria a
 * Windows que tiene 15 MB, Windows escribiria en la mitad de arriba, la
 * direccion daria la vuelta -o se perderia- y lo escrito se comeria el
 * principio del propio volumen.
 *
 * Ahora el tope del bucle significa "sin medida" y entonces contesta el
 * JEDEC; y cuando las DOS fuentes dicen algo, se coge la mas pequeña. Es la
 * misma regla que ya gobierna todo este fichero: anunciar de menos
 * desaprovecha sitio, anunciar de mas rompe el volumen.
 */
uint32_t spi_flash_capacidad(void)
{
    uint32_t tam, jedec = 0UL;
    spi_flash_jedec_id_t id;

    if (s_cap != 0UL) { return s_cap; }

    tam = alta_mide_tam();        /* 0 = el metodo no vale, CAP_TECHO = sin alias */
    if (tam >= CAP_TECHO) { tam = 0UL; }

    /* El codigo de capacidad es el log2 del tamaño en bytes. Se acota a un
     * rango con sentido antes de desplazar: un 0xFF -un chip que no
     * contesta- daria un desplazamiento indefinido. */
    spi_flash_read_jedec_id(&id);
    if (id.capacity_code >= 18U && id.capacity_code <= 24U) {
        jedec = 1UL << id.capacity_code;
    }

    if (tam == 0UL) { tam = jedec; }
    /*
     * EL SUELO SOLO VALE CUANDO NO SE HA PODIDO MEDIR NADA - 18/10/2026.
     *
     * *** Aqui ponia `if (tam < CAP_SUELO) { tam = CAP_SUELO; }`, y eso
     * SUBE una medida buena. ***
     *
     * El suelo se puso para el caso de que las dos fuentes fallaran: ante
     * la nada, contestar lo que la radio ha tenido siempre. Pero escrito
     * asi se aplicaba tambien cuando las dos fuentes habian contestado y
     * estaban de acuerdo en un numero MENOR. O sea que hacia justo lo que
     * el comentario de arriba llama el unico fallo grave: anunciar de mas.
     *
     * LO QUE PASA CON UN CHIP DE 1 MB, medido en sim/chip_chico.c:
     *
     *   capacidad dice      2 MB   (el chip tiene 1)
     *   disco USB           1 MB   = el chip entero
     *   za_base()        0x101000  -> en un chip de 1 MB la direccion da
     *                                 la vuelta y cae en 0x001000, que es
     *                                 la primera copia de la FAT
     *
     * Y las dos guardias de datos_arranca() en main.c PASAN, porque las
     * dos comparan contra este mismo numero inflado. Asi que cargar
     * BD.BIN escribe 200 kB encima de la FAT, del directorio raiz y de
     * los datos. El sector de arranque sobrevive -esta por debajo del
     * hueco-, o sea que Windows sigue montando el volumen y lo ve
     * destrozado. Y como el fichero que se estaba leyendo se machaca a si
     * mismo por el camino, lo copiado no cuadra y la pantalla da un error
     * DESPUES de haber roto el disco.
     *
     * El mapa, en cambio, parece funcionar: son 8 kB en za_mapa(), que da
     * la vuelta a 0x0D0000 -zona de datos-, y se verifica leyendo de esa
     * misma direccion. Escribe donde no debe y dice que todo bien.
     *
     * Mapa perfecto, BD.BIN con error, disco corrupto: las tres cosas de
     * un issue, y las tres salen de esta linea.
     *
     * Ahora el suelo solo se aplica cuando NINGUNA fuente ha dicho nada.
     * Un chip de 1 MB se anuncia como de 1 MB: el disco sale de cero
     * bloques y la zona alta se niega -ZA_BASE queda por debajo del
     * sistema de ficheros y la guardia de main.c lo caza-, que es feo y
     * es honrado. Lo otro era bonito y destruia el volumen.
     */
    if (tam == 0UL)      { tam = CAP_SUELO; }
    if (tam > CAP_TECHO) { tam = CAP_TECHO; }

    s_cap = tam;
    return s_cap;
}

/* Donde acaba el sistema de ficheros, segun EL PROPIO sistema de
 * ficheros. Devuelve 0 si su sector de arranque no tiene sentido. */
static uint32_t alta_mide_fs(void)
{
    uint8_t bs[40];
    uint32_t bps, sec;

    spi_flash_read(0UL, bs, sizeof bs);

    bps = (uint32_t)bs[11] | ((uint32_t)bs[12] << 8);
    sec = (uint32_t)bs[19] | ((uint32_t)bs[20] << 8);
    if (sec == 0UL) {
        sec = (uint32_t)bs[32] | ((uint32_t)bs[33] << 8)
            | ((uint32_t)bs[34] << 16) | ((uint32_t)bs[35] << 24);
    }
    /* Un sector de 512, 1024, 2048 o 4096 bytes y un numero de sectores
     * que no sea absurdo. Cualquier otra cosa es que esto no es un BPB. */
    if (bps != 512UL && bps != 1024UL && bps != 2048UL && bps != 4096UL) {
        return 0UL;
    }
    if (sec == 0UL || sec > (1UL << 24)) { return 0UL; }
    return bps * sec;
}

void spi_flash_mira_alta(spi_flash_alta_t *out)
{
    spi_flash_jedec_id_t id;
    uint8_t  buf[ALTA_MUESTRA];
    uint8_t  fin[8];
    uint32_t base, tope, paso, b, i;

    if (out == 0) { return; }

    for (i = 0U; i < 8U; i++) { out->mapa[i] = 0U; out->cab[i] = 0U; }
    out->firma_hay = 0U;
    out->firma_addr = 0UL;
    out->bloques_con_datos = 0UL;
    out->bloques_mirados = 0UL;

    spi_flash_read_jedec_id(&id);
    out->jedec[0] = id.manufacturer_id;
    out->jedec[1] = id.memory_type;
    out->jedec[2] = id.capacity_code;
    /* Lo que DICE el identificador, para poder compararlo con lo que se
     * mide. El convenio es log2(bytes) en el tercer byte. */
    out->bytes_dice = (id.capacity_code >= 0x10U && id.capacity_code <= 0x1AU)
                      ? (1UL << id.capacity_code) : 0UL;
    out->bytes_mide = alta_mide_tam();
    out->fs_bytes   = alta_mide_fs();

    /* La zona que interesa: desde donde acaba el sistema de ficheros
     * hasta donde acaba el chip. Si alguna de las dos medidas ha
     * fallado, no se inventa ninguna - se sale sin mirar nada, que es
     * mejor que mirar el sitio equivocado. */
    base = out->fs_bytes;
    tope = out->bytes_mide;
    if (base == 0UL || tope == 0UL || tope <= base) { return; }

    out->base = base;
    out->tope = tope;

    spi_flash_read(base, out->cab, 8U);

    paso = (tope - base) / 8UL;
    if (paso == 0UL) { paso = 1UL; }

    for (b = base; b < tope; b += ALTA_BLOQUE) {
        uint8_t hay = 0U;

        spi_flash_read(b, buf, ALTA_MUESTRA);
        for (i = 0U; i < ALTA_MUESTRA; i++) {
            if (buf[i] != 0xFFU) { hay = 1U; break; }
        }

        /* Y los ocho ULTIMOS bytes del bloque, que es donde cae la firma
         * de una imagen de update4.bin: 0x40000 es multiplo de 4096, asi
         * que el final de la imagen es el final de un bloque. */
        spi_flash_read(b + ALTA_BLOQUE - 8UL, fin, 8U);
        for (i = 0U; i < 8U; i++) {
            if (fin[i] != 0xFFU) { hay = 1U; }
        }
        /* Dos recorridos y no uno con dos condiciones: mezclados, el corte
         * del segundo se lleva por delante lo que le faltaba por mirar al
         * primero, y un bloque con datos se contaria como borrado. */
        for (i = 0U; i < 8U; i++) {
            if (fin[i] != k_firma_update4[i]) { break; }
        }
        if (i == 8U && !out->firma_hay) {
            out->firma_hay = 1U;
            out->firma_addr = b + ALTA_BLOQUE - 8UL;
        }

        out->bloques_mirados++;
        if (hay) {
            uint32_t k = (b - base) / paso;
            out->bloques_con_datos++;
            if (k > 7UL) { k = 7UL; }
            out->mapa[k] = 1U;
        }
    }
}

/* ======================================================================
 * VOLCAR LA ZONA ALTA A UN FICHERO QUE YA EXISTE
 * Ver el comentario de spi_flash_volcado_abre() en spi_flash.h.
 * ====================================================================== */

/*
 * POR QUE FALLA, CUANDO FALLA.
 *
 * La primera version devolvia 0 por CUATRO motivos distintos -no hay
 * zona, no esta el fichero, esta troceado, mide cero- y la pantalla los
 * enseñaba todos como "falta VOLCADO.BIN". El fichero estaba puesto, o
 * sea que el mensaje señalaba al sitio equivocado y no habia forma de
 * saber cual de los cuatro era sin adivinar.
 *
 * Es el mismo fallo que se corrigio en el almacen de imagenes dos etapas
 * antes -lo decia el almacen de imagenes, que ya no esta- y aqui estaba
 * repetido. Un "no" que no
 * dice de que es un "no" cuesta mas caro que el problema que tapa.
 */
static uint8_t s_vol_porque = SPI_VOL_NADA;
static uint32_t s_vol_sitio_kb;   /* ver SPI_VOL_NO_CABE en spi_flash.h */

static const uint8_t *s_vol_mem; /* si no es 0, se lee de memoria y no del chip */
static uint8_t  s_vol_restaura;  /* 1 = del fichero AL chip, en vez de al reves */
static uint8_t  s_vol_borra;     /* 1 = solo borrar, sin leer nada */
static uint32_t s_vol_origen;   /* de donde se lee, cuando es del chip */
static uint32_t s_vol_destino;  /* donde empieza el fichero, en el chip */

/*
 * EL CURSOR SOBRE LA CADENA DE CLUSTERS - 28/09/2026.
 *
 * Cuando el fichero de origen esta TROCEADO no vale con sumar el
 * desplazamiento a una direccion: hay que ir saltando de cluster en
 * cluster. Esto es lo que lleva por donde va.
 *
 * NO SE GUARDA UNA TABLA DE TROZOS, y eso es a proposito: en esta radio
 * quedaban 228 bytes de SRAM libres y una tabla de dieciseis trozos son
 * 129. Como la copia va SIEMPRE hacia delante, basta con recordar en que
 * cluster estamos y leer del chip la entrada de la FAT que toca - dos
 * bytes- cada vez que se agota uno. Son 1.024 lecturas de dos bytes para
 * medio megabyte, unos treinta milisegundos en total sobre una copia que
 * dura medio minuto.
 */
static void vol_lee_fichero(uint32_t off, uint8_t *dst, uint32_t n);

static uint16_t s_vol_cl_ini;   /* el primero, para poder volver a empezar */
static uint16_t s_vol_cl;       /* cluster en el que va la lectura */
static uint32_t s_vol_cl_off;   /* desplazamiento del fichero donde empieza */
static uint8_t  s_vol_cadena;   /* 1 = leer por la cadena, no por direccion */
static uint32_t s_vol_total;
static uint32_t s_vol_hechos;

/*
 * La misma maquinaria, leyendo de MEMORIA en vez del chip.
 *
 * Sirve para sacar la flash interna del micro -el gestor de arranque, que
 * es lo unico de lo que no hay copia-. Esa flash esta mapeada en memoria,
 * asi que leerla es seguir un puntero: no hace falta nada especial, y
 * ademas funciona aunque la proteccion de lectura impida llegar por SWD,
 * porque esa proteccion frena al depurador, no al codigo que ya corre
 * dentro.
 *
 * Todo lo demas -encontrar el fichero, comprobar que sus clusters son
 * seguidos, escribir por bloques sin tocar la FAT- es exactamente igual.
 */
uint8_t spi_flash_volcado_abre_mem(const char name8[8], const char ext3[3],
                                   const uint8_t *origen, uint32_t len)
{
    /* El 0 de `origen` de la version de chip no puede distinguirse de una
     * direccion valida, asi que el selector es este puntero: se pone
     * DESPUES de abrir, que es cuando ya se sabe que hay volcado. */
    if (origen == 0) { return 0U; }
    if (!spi_flash_volcado_abre(name8, ext3, 0xFFFFFFF0UL, len)) { return 0U; }
    s_vol_mem = origen;
    return 1U;
}

/*
 * DONDE ESTA UN FICHERO EN EL CHIP.
 *
 * Lo usan las DOS direcciones -volcar hacia el fichero y restaurar desde
 * el- y por eso vive aqui una sola vez: encontrarlo, comprobar que sus
 * clusters son seguidos y traducir eso a "empieza en esta direccion y
 * mide tanto" es el MISMO saber en los dos casos. Dos copias de eso es
 * como se desincronizan las cosas.
 */
/* Aqui dentro habia un "uint8_t fat[FAT_BYTES]": un array de tamano
 * VARIABLE, porque FAT_BYTES sale de la geometria leida del volumen. Eso
 * son hasta 4 kB de pila que gcc marca como "dynamic" en el .su y que
 * tools/pila.py NO puede acotar - o sea, justo el tipo de gasto que la
 * comprobacion de pila no ve venir. Pasa al borrador comun.
 *
 * El #define en vez de un puntero: ver la explicacion en
 * probe_fat_scan_interno. Con puntero, sizeof(fat) valdria 4.
 *
 * Y los sizeof(fat) de dentro pasan a decir FAT_BYTES a proposito: el
 * borrador mide 4096 siempre, pero la FAT de verdad suele ser mas corta, y
 * leer de mas en un bus a 16 us por byte se nota. */
#define fat s_fat
static uint8_t fichero_busca_interno(const char name8[8], const char ext3[3],
                                     uint32_t *addr, uint32_t *bytes,
                                     uint16_t *c0_out, uint8_t troceado_ok);

static uint8_t fichero_busca(const char name8[8], const char ext3[3],
                             uint32_t *addr, uint32_t *bytes)
{
    uint8_t r;

    if (!borrador_coge(BORRADOR_FAT)) {
        return 0U;
    }
    r = fichero_busca_interno(name8, ext3, addr, bytes, 0, 0U);
    borrador_suelta(BORRADOR_FAT);
    return r;
}

/*
 * IGUAL, PERO ADMITIENDO QUE EL FICHERO ESTE TROCEADO - 28/09/2026.
 *
 * Y estaba. Lo que pasaba es que fichero_busca() EXIGE que la cadena de
 * clusters sea seguida, y su comentario explicaba por que:
 *
 *     "si no lo fuera habria que llevar un mapa de cluster a
 *      desplazamiento, y con ese mapa mal escrito los bytes acabarian en
 *      el sitio equivocado SIN QUE NADA SE QUEJE"
 *
 * Esa razon era buena. Ya no lo es: desde que las bases de datos van en
 * un BD.BIN con una suma por seccion (ver zona_alta.h), un mapa mal
 * escrito NO pasa desapercibido - la verificacion lo pilla, y ademas
 * antes de borrar el fichero del disco-.
 *
 * Y hacia falta, porque el motivo de que el fichero se trocee es NUESTRO:
 * al juntar las dos bases en una, el bloque que hay que meter seguido
 * paso de 258 kB a 512, y en un volumen de 1 MB que ya ha tenido ficheros
 * encima Windows no tiene medio mega seguido que darle.
 *
 * Y UNA COSA MAS QUE COSTO UN RATO: fichero_busca() devuelve 0 por cuatro
 * motivos -no esta, mide cero, el cluster no vale, esta troceado- y quien
 * llamaba lo contaba como "falta el fichero". En la pantalla salia "falta
 * BD.BIN" con el fichero delante. El motivo de verdad esta en
 * s_vol_porque desde siempre; lo que faltaba era mirarlo.
 */
static uint8_t fichero_busca_cadena(const char name8[8], const char ext3[3],
                                    uint32_t *bytes, uint16_t *c0)
{
    uint8_t r;

    if (!borrador_coge(BORRADOR_FAT)) { return 0U; }
    r = fichero_busca_interno(name8, ext3, 0, bytes, c0, 1U);
    borrador_suelta(BORRADOR_FAT);
    return r;
}

static uint8_t fichero_busca_interno(const char name8[8], const char ext3[3],
                                     uint32_t *addr, uint32_t *bytes,
                                     uint16_t *c0_out, uint8_t troceado_ok)
{
    uint8_t sector[ROOT_DIR_SECTOR_BYTES];
    uint32_t i, sec;
    uint32_t nsec = ROOT_DIR_SECTORS;

    s_vol_porque = SPI_VOL_NO_ESTA;

    /*
     * El directorio raiz ENTERO, sus 32 sectores, y no solo el primero
     * como hacen las funciones de mas arriba. Esas se escribieron para
     * CONFIG.CSV, que lo crea esta misma radio en las primeras
     * posiciones; un fichero copiado desde Windows puede caer mas
     * adelante, sobre todo si ademas lleva entrada de nombre largo.
     *
     * LOS SECTORES QUE TIENE, NO TREINTA Y DOS - 08/10/2026, de la
     * revision a fondo de ese dia.
     *
     * Aqui habia un 32 escrito a mano. Treinta y dos es lo que pone
     * Windows con 512 entradas, pero el sector de arranque dice cuantas
     * hay y con 224 son CATORCE sectores: a partir del catorce ya no se
     * esta leyendo el directorio, se esta leyendo LA ZONA DE DATOS como si
     * fueran entradas de 32 bytes. Y entonces basta con que los bytes de
     * un fichero cualquiera se parezcan a una entrada para que esto
     * conteste "si, esta ahi" senalando datos de otro.
     *
     * Lo caro no es leer de mas: es lo que se hace con el resultado.
     * fichero_borra_interno() escribe 0xE5 en la "entrada" que se
     * encuentre -o sea encima de los DATOS de otro fichero- y libera los
     * clusters que lea de sus bytes 26 y 27, que son clusters de otro.
     * Con eso, borrar un fichero que no existe se lleva por delante uno
     * que si.
     *
     * El resto del fichero ya usa ROOT_DIR_SECTORS, que sale de las
     * entradas que declara el sector de arranque (ver su comentario, del
     * 05/10/2026, que es cuando se arreglo lo contrario: mirar UN sector
     * y creer que ahi se acaba la raiz). Aqui faltaba.
     */
    for (sec = 0U; sec < nsec; sec++) {
        spi_flash_read((ROOT_DIR_LBA + sec) * ROOT_DIR_SECTOR_BYTES,
                       sector, sizeof(sector));

        for (i = 0U; i < (sizeof(sector) / 32U); i++) {
            const uint8_t *e = &sector[i * 32U];
            uint8_t match = 1U;
            uint32_t j;

            if (e[0] == 0x00U) { return 0U; }   /* fin del directorio */
            if ((e[0] == 0xE5U) || (e[11] == 0x0FU) ||
                ((e[11] & 0x18U) != 0U)) { continue; }

            for (j = 0U; j < 8U; j++) {
                if (e[j] != (uint8_t)name8[j]) { match = 0U; break; }
            }
            for (j = 0U; match && (j < 3U); j++) {
                if (e[8U + j] != (uint8_t)ext3[j]) { match = 0U; break; }
            }
            if (!match) { continue; }

            {
                uint16_t c0 = (uint16_t)(e[26] | ((uint16_t)e[27] << 8));
                uint32_t size = (uint32_t)e[28] | ((uint32_t)e[29] << 8)
                              | ((uint32_t)e[30] << 16) | ((uint32_t)e[31] << 24);
                uint16_t c, esperado;
                uint32_t n = 0U;

                if (size == 0U) { s_vol_porque = SPI_VOL_VACIO; return 0U; }
                if (c0 < 2U || c0 >= (2U + DATA_CLUSTER_COUNT)) {
                    s_vol_porque = SPI_VOL_VACIO;
                    return 0U;
                }

                /*
                 * La cadena tiene que ser SEGUIDA. No por pereza: si no
                 * lo fuera habria que llevar un mapa de cluster a
                 * desplazamiento, y con ese mapa mal escrito los bytes
                 * acabarian en el sitio equivocado sin que nada se
                 * queje. Pedirla seguida convierte eso en un "no" claro,
                 * y en un volumen casi vacio Windows la deja seguida.
                 */
                spi_flash_read(FAT1_LBA * ROOT_DIR_SECTOR_BYTES, fat, FAT_UTIL);
                c = c0; esperado = c0;
                /* Y la cota de arriba, que faltaba - 08/10/2026, de la
                 * revision a fondo de ese dia. Del PRIMER cluster si se
                 * comprobaba que estuviera en el volumen (la linea de
                 * `c0 >= (2U + DATA_CLUSTER_COUNT)` de arriba); de los
                 * siguientes, no: solo se miraba 0xFF8, que es el fin de
                 * cadena del FORMATO y no el ultimo cluster que EXISTE.
                 * Con una FAT corrupta la cadena se iba a numeros que no
                 * son clusters del volumen y se contaban como si lo
                 * fueran, de donde salia un "si, cabe y esta entero" sobre
                 * direcciones de fuera del disco - la zona alta, donde
                 * estan las bases de datos. Cortando ahi, el reparo de
                 * abajo (`n * CLUSTER_BYTES < size`) ve que la cadena no
                 * da para el tamaño y contesta SPI_VOL_CORTO, que es la
                 * verdad. Ver el comentario entero en
                 * read_file_by_name_interno(). */
                while ((c >= 2U) && (c < 0xFF8U)
                       && ((uint32_t)c < (2U + DATA_CLUSTER_COUNT))) {
                    if (!troceado_ok && (c != esperado)) {
                        s_vol_porque = SPI_VOL_TROCEADO;
                        return 0U;
                    }
                    n++;
                    esperado = (uint16_t)(c + 1U);
                    c = fat12_entry(fat, c);
                    /* Una cadena que da mas vueltas que clusters hay es
                     * una cadena con un bucle: no es "troceado", es una
                     * FAT rota, y decir lo primero manda a mirar al sitio
                     * equivocado. */
                    if (n > DATA_CLUSTER_COUNT) {
                        s_vol_porque = SPI_VOL_CORTO;
                        return 0U;
                    }
                }
                /*
                 * La cadena tiene que dar para el tamaño que dice el
                 * directorio, este troceada o no: si no da, el fichero
                 * esta a medias y copiarlo seria copiar basura.
                 */
                if (n * CLUSTER_BYTES < size) {
                    s_vol_porque = SPI_VOL_CORTO;
                    return 0U;
                }
                if (c0_out) { *c0_out = c0; }

                if (addr)  { *addr = SECTOR_DE_CLUSTER(c0)
                                     * ROOT_DIR_SECTOR_BYTES; }
                if (bytes) { *bytes = size; }
                s_vol_porque = SPI_VOL_OK;
                return 1U;
            }
        }
    }
    return 0U;   /* no esta */
}
#undef fat

uint8_t spi_flash_volcado_abre(const char name8[8], const char ext3[3],
                               uint32_t origen, uint32_t len)
{
    uint32_t ini = 0U, size = 0U;

    s_vol_total = 0U;
    s_vol_hechos = 0U;
    s_vol_mem = 0;
    s_vol_restaura = 0U;
    s_vol_borra = 0U;
    s_vol_cadena = 0U;
    if (len == 0U) { s_vol_porque = SPI_VOL_ZONA; return 0U; }
    if (!fichero_busca(name8, ext3, &ini, &size)) { return 0U; }

    /*
     * Si el fichero es mas pequeño que la zona, se vuelca LO QUE QUEPA en
     * vez de decir que no. Decir que no obligaria a acertar el tamaño del
     * fichero a la primera, y el que lo crea no sabe -ni tiene por que
     * saber- cuanto mide la zona de arriba de SU chip.
     */
    if (size < len) { len = size; }

    /* Y que no se pise con lo que se va a leer, que seria escribir encima
     * de la fuente segun se copia. */
    if (origen < ini + len && origen + len > ini) {
        s_vol_porque = SPI_VOL_SOLAPA;
        return 0U;
    }

    s_vol_cadena  = 0U;
    s_vol_origen  = origen;
    s_vol_destino = ini;
    s_vol_total   = len;
    s_vol_hechos  = 0U;
    s_vol_porque  = SPI_VOL_OK;
    return 1U;
}

/*
 * EL CAMINO DE VUELTA: de un fichero del volumen a una direccion del chip.
 *
 * Ver el comentario de spi_flash_restaura_abre() en spi_flash.h para el
 * porque y, sobre todo, para las dos cosas que NO puede hacer.
 */
uint8_t spi_flash_restaura_abre(const char name8[8], const char ext3[3],
                                uint32_t destino, uint32_t len,
                                uint32_t suelo, uint32_t tope)
{
    uint32_t ini = 0U, size = 0U;

    s_vol_total = 0U;
    s_vol_hechos = 0U;
    s_vol_mem = 0;
    s_vol_restaura = 0U;
    s_vol_borra = 0U;
    s_vol_cadena = 0U;

    /*
     * EL DESTINO TIENE QUE ESTAR POR ENCIMA DEL SISTEMA DE FICHEROS.
     *
     * Esta es la guardia que hace que esto sea una herramienta y no un
     * arma. Escribir por debajo seria destruir el volumen... incluido el
     * propio fichero del que se esta leyendo, o sea que ni siquiera
     * podria funcionar. Y de paso deja fuera el unico caso de verdad
     * imposible: restaurar el sistema de ficheros desde un fichero
     * guardado EN ese sistema de ficheros.
     */
    if (suelo == 0U || tope == 0U || destino < suelo) {
        s_vol_porque = SPI_VOL_DESTINO;
        return 0U;
    }
    if (len == 0U || destino + len < destino) {
        s_vol_porque = SPI_VOL_DESTINO;
        return 0U;
    }
    if (destino + len > tope) {
        /* Cabe o no cabe, y cuanto. Ver SPI_VOL_NO_CABE en spi_flash.h. */
        s_vol_sitio_kb = (tope > destino) ? ((tope - destino) / 1024UL) : 0UL;
        s_vol_porque = SPI_VOL_NO_CABE;
        return 0U;
    }

    /*
     * SE ADMITE TROCEADO - 28/09/2026. Ver fichero_busca_cadena(): el
     * motivo por el que el fichero se trocea es nuestro (un BD.BIN de
     * medio mega en un volumen de uno), y la suma por seccion de la zona
     * alta pilla cualquier error del recorrido antes de que llegue a
     * usarse. `ini` ya no hace falta: la lectura va por la cadena.
     */
    {
        uint16_t c0 = 0U;

        if (!fichero_busca_cadena(name8, ext3, &size, &c0)) { return 0U; }
        ini = 0UL;
        s_vol_cl_ini = c0;
        s_vol_cl = c0;
        s_vol_cl_off = 0UL;
        s_vol_cadena = 1U;
    }
    /*
     * SI NO CABE, NO SE COPIA. 27/09/2026.
     *
     * Aqui solo se recortaba hacia abajo -"si el fichero es mas pequeno,
     * copia menos"- y un fichero MAS GRANDE que el hueco se aceptaba tal
     * cual: se copiaban los primeros `len` bytes y se devolvia que todo
     * habia ido bien. Media copia de un ICAO24.BIN no es un fichero roto,
     * es uno que el lector rechaza entero... y para entonces la carga
     * automatica ya ha borrado el original del disco. O sea que el unico
     * sitio donde estaba el fichero era ese.
     *
     * El comentario de aviones_arranca() decia que pasarle `tope` era lo
     * que impedia esto. No lo impedia: el guardia de arriba mira el `len`
     * PEDIDO, no lo que mide el fichero.
     */
    if (size > len) {
        s_vol_porque = SPI_VOL_DESTINO;
        return 0U;
    }
    if (size < len) { len = size; }

    s_vol_origen  = destino;   /* aqui `origen` guarda el destino del chip */
    s_vol_destino = ini;       /* y `destino` donde estan los datos: el fichero */
    s_vol_total   = len;
    s_vol_hechos  = 0U;
    s_vol_restaura = 1U;
    s_vol_porque  = SPI_VOL_OK;
    return 1U;
}

/*
 * BORRAR UN TRAMO. Existe por una pregunta concreta: ¿usa alguien la
 * fuente china que hay en la flash SPI? No se puede demostrar que NADIE
 * LEE algo, pero si se puede quitar y mirar que pasa.
 *
 * Mismas guardias que restaurar - nunca por debajo del sistema de
 * ficheros, nunca por encima del chip- y el mismo avance a pasos.
 */
uint8_t spi_flash_borra_abre(uint32_t desde, uint32_t len,
                             uint32_t suelo, uint32_t tope)
{
    s_vol_total = 0U;
    s_vol_hechos = 0U;
    s_vol_mem = 0;
    s_vol_restaura = 0U;
    s_vol_borra = 0U;
    s_vol_cadena = 0U;

    if (suelo == 0U || tope == 0U || desde < suelo) {
        s_vol_porque = SPI_VOL_DESTINO;
        return 0U;
    }
    if (len == 0U || desde + len > tope || desde + len < desde) {
        s_vol_porque = SPI_VOL_DESTINO;
        return 0U;
    }
    /* Solo bloques enteros: borrar es una operacion de bloque y pedir
     * medio bloque solo puede significar que quien llama se ha
     * equivocado de cuenta. */
    if ((desde & (FLASH_SECTOR_SIZE - 1U)) != 0U ||
        (len & (FLASH_SECTOR_SIZE - 1U)) != 0U) {
        s_vol_porque = SPI_VOL_DESTINO;
        return 0U;
    }

    s_vol_cadena = 0U;
    s_vol_origen = desde;
    s_vol_total  = len;
    s_vol_borra  = 1U;
    s_vol_porque = SPI_VOL_OK;
    return 1U;
}

/* Si un fichero esta en el disco. Lo usa la interfaz para no dejar borrar
 * la fuente sin tener antes a mano con que devolverla. */
uint8_t spi_flash_fichero_hay(const char name8[8], const char ext3[3])
{
    /*
     * POR LA CADENA, no exigiendola seguida - 28/09/2026. "Esta el
     * fichero" y "esta el fichero Y ademas seguido" son dos preguntas
     * distintas, y esta funcion se llama para la primera. Con la version
     * estricta, un BD.BIN troceado contestaba "no esta" y el arranque
     * se iba sin decir nada. Ver fichero_busca_cadena().
     */
    return fichero_busca_cadena(name8, ext3, 0, 0);
}

uint8_t spi_flash_volcado_porque(void) { return s_vol_porque; }

const char *spi_flash_volcado_porque_txt(void)
{
    switch (s_vol_porque) {
    case SPI_VOL_OK:        return tr("listo", "ready");
    case SPI_VOL_ZONA:      return tr("no hay zona arriba", "no upper area");
    case SPI_VOL_NO_ESTA:   return tr("no encuentro el .BIN", "cannot find the .BIN");
    case SPI_VOL_VACIO:     return tr("el .BIN mide cero", "the .BIN is empty");
    case SPI_VOL_TROCEADO:  return tr("el .BIN está troceado", "the .BIN is fragmented");
    case SPI_VOL_CORTO:     return tr("el .BIN está a medias", "the .BIN is incomplete");
    case SPI_VOL_SOLAPA:    return tr("origen pisa destino", "source overlaps target");
    case SPI_VOL_DESTINO:   return tr("destino no permitido", "target not allowed");
    case SPI_VOL_NO_CABE: {
        /* Con el numero: "no cabe, hay 319 kB". Sin el, el aviso manda a
         * probar otra vez con el mismo fichero.
         *
         * *** Y CORTO, PORQUE LA CELDA MIDE 184 px - 21/10/2026. ***
         *
         * Ponia "no cabe, hay sitio para 9999 kB" y eso son 241 px: salia
         * cortado en la fila "Cargar datos". Lo encontro sim/infotest.c el
         * dia que se le anadieron los motivos de esa fila, que hasta
         * entonces solo median el texto del camino bueno. */
        static char t[40];
        const char *a = tr("no cabe, hay ", "no room, ");
        uint32_t v = s_vol_sitio_kb;
        uint8_t  i = 0U, d[8], n = 0U;

        while (a[i] != '\0' && i < (uint8_t)(sizeof t - 12U)) { t[i] = a[i]; i++; }
        if (v == 0UL) { d[n++] = '0'; }
        while (v > 0UL && n < (uint8_t)sizeof d) { d[n++] = (uint8_t)('0' + (v % 10UL)); v /= 10UL; }
        while (n > 0U) { t[i++] = (char)d[--n]; }
        t[i++] = ' '; t[i++] = 'k'; t[i++] = 'B'; t[i] = '\0';
        return t;
    }
    default:                return tr("tocar", "tap");
    }
}

static int8_t volcado_paso_interno(void);

int8_t spi_flash_volcado_paso(void)
{
    int8_t r;

    if (!borrador_coge(BORRADOR_SECTOR)) {
        return -1;
    }
    r = volcado_paso_interno();
    borrador_suelta(BORRADOR_SECTOR);
    return r;
}

static int8_t volcado_paso_interno(void)
{
    /* El buffer de 4 kB que habia aqui vive ahora en .bss - ver el
     * comentario gordo de los borradores, arriba. La envoltura de
     * debajo es la que coge y suelta el cerrojo, y existe justo para
     * no tener que soltarlo en cada uno de los return de esta
     * funcion, que es donde se olvida uno. */
    uint8_t *buf = s_sector;
    uint32_t addr, bloque, off, n;

    if (s_vol_total == 0U) { return -1; }
    if (s_vol_hechos >= s_vol_total) { s_vol_total = 0U; return 0; }

    /*
     * EN LA VUELTA, lo que se escribe es el CHIP y lo que se lee es el
     * FICHERO: los dos papeles cambian de sitio. El resto del paso -leer
     * el bloque entero, cambiar solo el trozo que toca, borrarlo y
     * volver a escribirlo- es identico, y por eso comparten funcion: asi
     * el cuidado de no llevarse por delante lo que comparte bloque se
     * escribe una vez y vale para las dos direcciones.
     */
    if (s_vol_borra) {
        spi_flash_sector_erase_4k(s_vol_origen + s_vol_hechos);
        s_vol_hechos += FLASH_SECTOR_SIZE;
        if (s_vol_hechos >= s_vol_total) { return 0; }
        return 1;
    }

    if (s_vol_restaura) {
        uint32_t a = s_vol_origen + s_vol_hechos;   /* destino en el chip */
        uint32_t b = a & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);
        uint32_t o = a - b;
        uint32_t m = FLASH_SECTOR_SIZE - o;
        if (m > s_vol_total - s_vol_hechos) { m = s_vol_total - s_vol_hechos; }

        spi_flash_read(b, buf, FLASH_SECTOR_SIZE);
        vol_lee_fichero(s_vol_hechos, &buf[o], m);
        spi_flash_write_block_4k(b, buf);

        s_vol_hechos += m;
        if (s_vol_hechos >= s_vol_total) { return 0; }
        return 1;
    }

    addr   = s_vol_destino + s_vol_hechos;
    bloque = addr & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);
    off    = addr - bloque;
    n      = FLASH_SECTOR_SIZE - off;
    if (n > s_vol_total - s_vol_hechos) { n = s_vol_total - s_vol_hechos; }

    /* Leer el bloque entero, cambiar SOLO el trozo que es del fichero, y
     * volver a escribirlo. Asi un bloque que comparta sitio con otro
     * fichero conserva lo que no es nuestro. */
    spi_flash_read(bloque, buf, FLASH_SECTOR_SIZE);
    if (s_vol_mem != 0) {
        uint32_t k;
        for (k = 0U; k < n; k++) { buf[off + k] = s_vol_mem[s_vol_hechos + k]; }
    } else {
        spi_flash_read(s_vol_origen + s_vol_hechos, &buf[off], n);
    }
    spi_flash_write_block_4k(bloque, buf);

    s_vol_hechos += n;
    if (s_vol_hechos >= s_vol_total) { return 0; }
    return 1;
}

/*
 * La entrada de la FAT de un cluster, leida DEL CHIP en vez de de una
 * copia en RAM. Son dos bytes; en FAT12 dos entradas comparten tres, asi
 * que la de indice impar son los doce bits de arriba.
 */
static uint16_t fat12_del_chip(uint16_t c)
{
    uint8_t b[2];
    uint32_t off = (uint32_t)c + ((uint32_t)c / 2U);
    uint16_t v;

    spi_flash_read(FAT1_LBA * ROOT_DIR_SECTOR_BYTES + off, b, 2U);
    v = (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
    return (c & 1U) ? (uint16_t)(v >> 4) : (uint16_t)(v & 0x0FFFU);
}

/*
 * Lee `n` bytes del fichero de origen a partir del desplazamiento `off`,
 * saltando de cluster en cluster. El cursor solo va hacia delante, que es
 * como lo usa la copia; si alguien pidiera hacia atras se vuelve a
 * empezar desde el primer cluster en vez de leer cualquier cosa.
 */
static void vol_lee_fichero(uint32_t off, uint8_t *dst, uint32_t n)
{
    if (!s_vol_cadena) {
        spi_flash_read(s_vol_destino + off, dst, n);
        return;
    }
    if (off < s_vol_cl_off) {
        s_vol_cl = (uint16_t)s_vol_cl_ini;
        s_vol_cl_off = 0UL;
    }
    while (n > 0UL) {
        uint32_t dentro, m;

        /* La cota de arriba, que faltaba, y AQUI es la que mas duele -
         * 08/10/2026, de la revision a fondo de ese dia. Se miraba 0xFF8,
         * que es el fin de cadena del FORMATO, y no que el numero fuera un
         * cluster que EXISTE en el volumen. Esta funcion es la que alimenta
         * la copia de un fichero del disco A LA ZONA ALTA, asi que con una
         * FAT corrupta no se leia basura y se tiraba: se leian sectores de
         * fuera del volumen -o sea de la propia zona alta- y se COPIABAN
         * encima de las bases de datos. Con la cota, una cadena que se sale
         * se trata igual que una que se acaba antes de tiempo: ceros, que
         * es lo que dice el comentario de abajo que se queria hacer. Ver el
         * comentario entero en read_file_by_name_interno(). */
        while ((off >= s_vol_cl_off + CLUSTER_BYTES)
               && (s_vol_cl >= 2U) && (s_vol_cl < 0xFF8U)
               && ((uint32_t)s_vol_cl < (2U + DATA_CLUSTER_COUNT))) {
            s_vol_cl = fat12_del_chip(s_vol_cl);
            s_vol_cl_off += CLUSTER_BYTES;
        }
        if ((s_vol_cl < 2U) || (s_vol_cl >= 0xFF8U)
            || ((uint32_t)s_vol_cl >= (2U + DATA_CLUSTER_COUNT))) {
            /* Se acabo la cadena antes que el fichero. No deberia pasar
             * -fichero_busca_interno() comprueba que da- pero leer
             * cualquier cosa seria peor que dejar ceros. */
            while (n-- > 0UL) { *dst++ = 0U; }
            return;
        }
        dentro = off - s_vol_cl_off;
        m = CLUSTER_BYTES - dentro;
        if (m > n) { m = n; }
        spi_flash_read(SECTOR_DE_CLUSTER(s_vol_cl)
                       * ROOT_DIR_SECTOR_BYTES + dentro, dst, m);
        dst += m; off += m; n -= m;
    }
}

uint32_t spi_flash_volcado_hechos(void) { return s_vol_hechos; }
uint32_t spi_flash_volcado_total(void)  { return s_vol_total; }

/*
 * ======================================================================
 * ANADIR UN TROZO A UN FICHERO DEL PENDRIVE - 24/09/2026
 * ======================================================================
 *
 * POR QUE ESTO ANTES QUE LA GALERIA
 * ---------------------------------
 * Para guardar imagenes hace falta escribir ficheros grandes en el
 * volumen FAT. Y ese volumen es por donde entra el firmware: update4.bin
 * se copia ahi y el gestor de arranque lo lee de ahi. Si se corrompe, la
 * radio se queda sin forma de recibir la siguiente version, y no hay
 * marcha atras desde dentro.
 *
 * Un escritor de FAT que "parece correcto" es exactamente lo que se come
 * un update4.bin. Asi que primero se prueba con 4 kB de relleno en un
 * fichero de usar y tirar, un trozo por pulsacion, y entre pulsacion y
 * pulsacion lo valida WINDOWS - que es un comprobador de FAT de verdad,
 * sobre el chip de verdad, gratis. Si algo va mal, va mal con un fichero
 * de prueba y no con la imagen del firmware al lado.
 *
 * ENCAJE CON LO QUE YA HABIA
 * --------------------------
 * fat_write_chain() solo admite hasta CLUSTERS_PER_BLOCK clusters
 * empezando en frontera de bloque: 8 de 512, 2 de 2048... 4096 bytes
 * justos sea cual sea el tamaño del cluster. Un
 * trozo por pulsacion es exactamente eso, asi que cada pulsacion cae
 * clavada en la primitiva que ya lleva meses probada contra hardware. No
 * hay codigo nuevo de FAT: hay un orden nuevo de llamadas a lo de antes.
 *
 * EL ORDEN ES UNA PROPIEDAD DE SEGURIDAD, NO UNA CASUALIDAD
 * ---------------------------------------------------------
 * Si se va la luz a media pulsacion, el volumen tiene que quedar en un
 * estado que no sea corrupcion. Por eso se hace en este orden y no en
 * otro:
 *
 *   1. los datos           los clusters siguen libres segun la FAT:
 *                          se ha escrito en sitio de nadie. Inocuo.
 *   2. encadenar los 8     ahora estan ocupados pero no los alcanza
 *      nuevos entre si     ningun fichero: "clusters perdidos". fsck se
 *                          queja, pero no hay nada roto.
 *   3. el ultimo viejo     el fichero ya los alcanza, pero su tamano
 *      apunta al primero   dice menos: la cola simplemente no se cuenta.
 *      nuevo               Inocuo.
 *   4. el tamano nuevo     completo.
 *
 * Al reves -el tamano primero- dejaria un fichero diciendo que tiene mas
 * datos de los que hay encadenados, y eso SI es corrupcion. Cada paso
 * degrada hacia algo benigno; ninguno hacia algo roto.
 *
 * DONDE ESTA LA GUARDA
 * --------------------
 * El unico borrado que hace esto es el del bloque de datos, y su
 * direccion sale de spi_flash_probe_fat_scan(), que solo da por libre un
 * bloque cuyos clusters -los CLUSTERS_PER_BLOCK que quepan- tienen la
 * entrada de FAT a 0x000, y que ademas empieza en frontera de bloque de
 * borrado. No se borra nunca un bloque que no este certificado vacio por
 * la FAT misma.
 *
 * Es bloqueante, del orden de medio segundo (cuatro ciclos de borrado y
 * programado, y el borrado de 4 kB de un W25Q son ~50 ms que pone el
 * chip y no se pueden acelerar por mas rapido que se le echen los bytes).
 * Eso congela el espectro medio segundo. Se acepta porque es una accion
 * explicita y destructiva que el usuario acaba de pedir con el dedo: la
 * regla de esta casa es que lo lento no pase de sorpresa, no que no pase.
 */

#define ANADE_TROZO        FLASH_SECTOR_SIZE      /* 4096: un bloque de borrado */
#define ANADE_CLUSTERS     CLUSTERS_PER_BLOCK     /* los que quepan en el bloque */
#define ANADE_TOPE_TROZOS  200U                   /* 800 kB, tope de cordura */
/*
 * El mismo tope de cordura para el fichero que crece a tramos, en bloques
 * de 4 kB: 1,25 MB.
 *
 * Nacio en 256 -1 MB- cuando una carta de fax eran 190 bloques. Sube a 320
 * el 20/10/2026 porque la carta mas larga MEDIDA son 1.352 renglones y el
 * tope de altura subio a 1.536, o sea 285 bloques y 288 contando los
 * tramos redondeados hacia arriba. Ver WFX_ALTO_MAX en main.c, donde esta
 * la cuenta y de donde sale el numero.
 *
 * No se pone "muy alto por si acaso": esto decide cuanta flash puede
 * quedarse UN solo fichero, y en un chip de 8 MB son seis cartas.
 */
#define AMPLIA_TOPE_BLOQUES  320U

/*
 * Pone UNA entrada de la FAT12, en las dos copias.
 *
 * fat_write_chain() escribe una cadena entera; esto escribe una sola
 * entrada, que es lo que hace falta para que el ultimo cluster de la
 * cadena vieja deje de decir "fin" y pase a apuntar al trozo nuevo. Van
 * las dos copias porque un sistema de ficheros con las dos FAT distintas
 * es exactamente lo que hace que un comprobador declare el volumen
 * dañado.
 */
static void fat_pon_una(uint32_t cluster, uint16_t valor)
{
    uint32_t off = cluster + (cluster / 2U);
    uint8_t  copia;

    for (copia = 0U; copia < 2U; copia++) {
        uint32_t lba = FAT1_LBA + ((uint32_t)copia * FAT_SECTORS);
        uint32_t abs = (lba * ROOT_DIR_SECTOR_BYTES) + off;
        uint8_t  buf[2];

        spi_flash_read(abs, buf, 2U);
        fat12_pack_entry(buf, 0U, cluster, valor);
        escribe_datos_fichero(abs, buf, 2U);   /* ver fat_write_chain() */
    }
}

/*
 * Recorre la cadena de un fichero y devuelve su ultimo cluster y cuantos
 * tiene. Devuelve 0 si la cadena no tiene sentido -un cluster fuera de
 * rango, o mas eslabones que clusters hay en el volumen, que es como se
 * detecta un bucle sin fiarse de nada-.
 */
static uint8_t cadena_ultimo_interno(uint32_t primero, uint32_t *ultimo, uint32_t *cuantos,
                                     uint32_t *saltos);

static uint8_t cadena_ultimo(uint32_t primero, uint32_t *ultimo, uint32_t *cuantos,
                             uint32_t *saltos)
{
    uint8_t r;

    if (!borrador_coge(BORRADOR_FAT)) {
        return 0U;
    }
    r = cadena_ultimo_interno(primero, ultimo, cuantos, saltos);
    borrador_suelta(BORRADOR_FAT);
    return r;
}

/* El borrador comun, con el nombre corto que usaba la variable local que
 * habia aqui. Es un #define y no un "uint8_t *fat = s_fat" A PROPOSITO:
 * con el puntero, los sizeof(fat) que hay dentro de la funcion pasan de
 * valer 4096 a valer 4, la FAT se lee entera en 4 bytes, el driver se cree
 * que el volumen esta vacio y escribe encima de lo que haya. Lo hice asi
 * primero y eso es exactamente lo que paso: el banco de FAT lo cazo con
 * "se ha estropeado ZONAALTABIN" y el compilador no dijo ni mu. Con el
 * #define, el nombre sigue siendo un array y no hay nada que recordar. */
#define fat s_fat
static uint8_t cadena_ultimo_interno(uint32_t primero, uint32_t *ultimo, uint32_t *cuantos,
                                     uint32_t *saltos)
{
    /* El buffer de 4 kB que habia aqui vive ahora en .bss - ver el
     * comentario gordo de los borradores, arriba. La envoltura de
     * debajo es la que coge y suelta el cerrojo, y existe justo para
     * no tener que soltarlo en cada uno de los return de esta
     * funcion, que es donde se olvida uno. */
    uint32_t c = primero, n = 1U, atras = 0U;

    if (primero < 2U || primero >= (2U + DATA_CLUSTER_COUNT)) { return 0U; }
    spi_flash_read(FAT1_LBA * ROOT_DIR_SECTOR_BYTES, fat, FAT_UTIL);

    for (;;) {
        uint16_t sig = fat12_entry(fat, c);
        if (sig >= 0x0FF8U) { break; }               /* fin de cadena */
        if (sig < 2U || sig >= (2U + DATA_CLUSTER_COUNT)) { return 0U; }
        if (n >= DATA_CLUSTER_COUNT) { return 0U; }  /* bucle */
        /* Un salto HACIA ATRAS quiere decir que el fichero esta ocupando
         * un hueco que dejo otro al borrarse: fragmentacion de verdad.
         * Hacia delante y no consecutivo tambien es un salto, pero el que
         * interesa medir es este, que es el caso raro. */
        if (sig < c) { atras++; }
        c = sig;
        n++;
    }
    *ultimo = c;
    *cuantos = n;
    if (saltos) { *saltos = atras; }
    return 1U;
}
#undef fat

/*
 * Cuanto mide un fichero del volumen, segun su entrada de directorio.
 *
 * Se mira la ENTRADA y no la cadena a proposito: fichero_busca() exige
 * que el fichero sea contiguo, y uno escrito a trozos deja de serlo en
 * cuanto el bloque libre que toca no va pegado al anterior. Devuelve 0
 * si no existe.
 */
uint8_t spi_flash_fichero_tam(const char name8[8], const char ext3[3], uint32_t *tam)
{
    /*
     * POR EL DIRECTORIO ENTERO, no solo por su primer sector -
     * 28/09/2026. dir_find_entry() mira dieciseis entradas y se escribio
     * para CONFIG.CSV, que lo crea esta misma radio en las primeras
     * posiciones. Un fichero copiado desde Windows a un volumen que ya ha
     * tenido cosas encima cae mas adelante, y entonces esto contestaba
     * "no esta" sobre un fichero que si esta.
     */
    return fichero_busca_cadena(name8, ext3, tam, 0);
}

/*
 * REESCRIBE EL PRIMER BLOQUE DE UN FICHERO YA EXISTENTE - 20/10/2026.
 *
 * Hace falta para las cartas de fax: el fichero se monta con
 * spi_flash_anade_trozo(), o sea a trozos de 4 kB repartidos por donde
 * quepan, y la cabecera BMP dice una altura que no se sabe hasta que la
 * carta acaba. Al cerrar hay que rehacerla con la de verdad.
 *
 * No vale escribir "en el offset 0 del fichero" con los caminos de arriba
 * porque ninguno hace eso; lo que hay que hacer es localizar el PRIMER
 * cluster por su entrada de directorio y escribir ahi.
 *
 * Solo toca el primer bloque. Si el fichero no existe, o no esta donde dice
 * su entrada, no hace nada y lo dice.
 */
static uint8_t dir_busca_todo(const char name8[8], const char ext3[3],
                              uint32_t *out_off, uint16_t *out_c0,
                              uint32_t *out_tam);

uint8_t spi_flash_escribe_cabecera(const char name8[8], const char ext3[3],
                                   const uint8_t *bloque4k)
{
    uint32_t dir_off = 0UL, tam = 0UL;
    uint16_t c0 = 0U;
    uint8_t  r = 0U;

    if (bloque4k == 0) { return 0U; }
    if (!borrador_coge(BORRADOR_FAT)) { return 0U; }

    if (geo_lee() && dir_busca_todo(name8, ext3, &dir_off, &c0, &tam)
        && c0 >= 2U && c0 < (2U + DATA_CLUSTER_COUNT)) {
        spi_flash_write_block_4k(SECTOR_DE_CLUSTER(c0)
                                 * ROOT_DIR_SECTOR_BYTES, bloque4k);
        r = 1U;
    }

    borrador_suelta(BORRADOR_FAT);
    return r;
}

uint8_t spi_flash_anade_trozo(const char name8[8], const char ext3[3],
                              const uint8_t *trozo, spi_anade_r_t *porque)
{
    spi_flash_fat_scan_t scan;

    /* Antes que nada: ¿es esta una FAT12 de las que sabemos manejar? Ver el
     * comentario gordo de geo_lee(). Escribir sin mirar esto es lo que le
     * costo el volumen al usuario del proyecto. */
    if (!geo_lee()) {
        if (porque) { *porque = SPI_ANADE_GEOMETRIA; }
        return 0U;
    }
    uint32_t dir_off = 0UL, tam = 0UL, ultimo = 0UL, clusters = 0UL;
    uint16_t primero = 0U;

    if (porque) { *porque = SPI_ANADE_OK; }
    if (trozo == 0) { if (porque) { *porque = SPI_ANADE_RARO; } return 0U; }

    spi_flash_probe_fat_scan(&scan);
    if (!scan.found_free_block) {
        if (porque) { *porque = SPI_ANADE_SIN_SITIO; }
        return 0U;
    }

    /* Primera pulsacion: el fichero no existe todavia, y crear uno de un
     * bloque es justo lo que spi_flash_write_new_file() ya sabe hacer. */
    if (!dir_find_entry(name8, ext3, &dir_off, &primero, &tam)) {
        if (!spi_flash_write_new_file(&scan, name8, ext3, trozo, ANADE_TROZO)) {
            if (porque) { *porque = SPI_ANADE_DIR_LLENO; }
            return 0U;
        }
        return 1U;
    }

    /* Este fichero lo escribimos nosotros a trozos enteros. Un tamano que
     * no sea multiplo del trozo significa que lo ha tocado otro, y
     * entonces no es nuestro y no se amplia. */
    if (tam == 0UL || (tam % ANADE_TROZO) != 0UL) {
        if (porque) { *porque = SPI_ANADE_RARO; }
        return 0U;
    }
    if ((tam / ANADE_TROZO) >= ANADE_TOPE_TROZOS) {
        if (porque) { *porque = SPI_ANADE_TOPE; }
        return 0U;
    }
    if (!cadena_ultimo(primero, &ultimo, &clusters, 0) ||
        clusters != (tam / CLUSTER_BYTES)) {
        /* La cadena y el tamano no cuentan lo mismo: algo no cuadra y
         * este no es sitio para adivinar. */
        if (porque) { *porque = SPI_ANADE_CADENA; }
        return 0U;
    }

    /* 1. los datos, en el bloque que la FAT acaba de certificar vacio */
    spi_flash_write_block_4k(scan.free_block_byte_addr, trozo);

    /* 2. los ocho clusters nuevos, encadenados entre si y terminados */
    fat_write_chain(FAT1_LBA, scan.free_block_first_cluster, ANADE_CLUSTERS);
    fat_write_chain(FAT1_LBA + FAT_SECTORS, scan.free_block_first_cluster, ANADE_CLUSTERS);

    /* 3. el ultimo de la cadena vieja deja de decir "fin" */
    fat_pon_una(ultimo, (uint16_t)scan.free_block_first_cluster);

    /* 4. y ya se puede decir que el fichero mide mas */
    {
        uint32_t nuevo = tam + ANADE_TROZO;
        uint8_t  t[4];

        t[0] = (uint8_t)(nuevo & 0xFFU);
        t[1] = (uint8_t)((nuevo >> 8) & 0xFFU);
        t[2] = (uint8_t)((nuevo >> 16) & 0xFFU);
        t[3] = (uint8_t)((nuevo >> 24) & 0xFFU);
        escribe_datos_fichero((ROOT_DIR_LBA * ROOT_DIR_SECTOR_BYTES) + dir_off + 28U,
                              t, 4U);
    }
    return 1U;
}

/*
 * Cuantos clusters tiene la cadena de un fichero y cuantas veces salta
 * hacia atras.
 *
 * Recorre la FAT entera, o sea unos 3 kB por un bus que va a 16 us el
 * byte: del orden de 50 ms. NO llamar al pintar una celda - se llama una
 * vez, al grabar, y se guarda el resultado.
 */
uint8_t spi_flash_fichero_cadena(const char name8[8], const char ext3[3],
                                 uint32_t *clusters, uint32_t *saltos)
{
    uint32_t dir_off = 0UL, tam = 0UL, ultimo = 0UL, n = 0UL, atras = 0UL;
    uint16_t primero = 0U;

    if (!dir_find_entry(name8, ext3, &dir_off, &primero, &tam)) { return 0U; }
    if (!cadena_ultimo(primero, &ultimo, &n, &atras)) { return 0U; }
    if (clusters) { *clusters = n; }
    if (saltos)   { *saltos = atras; }
    return 1U;
}

/*
 * El numero mas alto entre los ficheros que se llaman <pre><NNN>.<ext>.
 *
 * Sirve para elegir el nombre del siguiente sin preguntar uno por uno: una
 * sola lectura del sector de directorio en vez de mil busquedas, que a
 * 16 us el byte serian ocho segundos. Devuelve 0 si no hay ninguno, asi
 * que el primero siempre es el 001.
 */
uint8_t spi_flash_dir_primero_ext(const char ext3[3], char name8[8])
{
    uint8_t  sector[ROOT_DIR_SECTOR_BYTES];
    uint32_t i, sec;

    if (ext3 == 0 || name8 == 0) { return 0U; }
    for (sec = 0U; sec < (uint32_t)ROOT_DIR_SECTORS; sec++) {
        spi_flash_read((ROOT_DIR_LBA + sec) * ROOT_DIR_SECTOR_BYTES,
                       sector, sizeof sector);
        for (i = 0U; i < (sizeof(sector) / 32U); i++) {
            const uint8_t *e = &sector[i * 32U];
            uint8_t j, ok = 1U;

            if (e[0] == 0x00U) { return 0U; }    /* fin del directorio */
            if (e[0] == 0xE5U || e[0] == 0xFFU) { continue; }
            if ((e[11] & 0x0FU) == 0x0FU) { continue; }  /* nombre largo */
            if ((e[11] & 0x08U) != 0U) { continue; }     /* etiqueta o carpeta */
            if ((e[11] & 0x10U) != 0U) { continue; }
            for (j = 0U; j < 3U; j++) {
                if (e[8U + j] != (uint8_t)ext3[j]) { ok = 0U; }
            }
            if (!ok) { continue; }
            for (j = 0U; j < 8U; j++) { name8[j] = (char)e[j]; }
            return 1U;
        }
    }
    return 0U;
}

uint32_t spi_flash_dir_max_indice(const char pre[4], const char ext3[3])
{
    return spi_flash_dir_max_indice_n(pre, 4U, ext3);
}

uint32_t spi_flash_dir_max_indice_n(const char *pre, uint8_t npre,
                                    const char ext3[3])
{
    uint8_t  sector[ROOT_DIR_SECTOR_BYTES];
    uint32_t i, sec, max = 0UL;
    uint32_t nsec = ROOT_DIR_SECTORS;

    /* La raiz ENTERA: si una PANT007.BMP vive en el sector tres y aqui solo
     * se mirara el cero, la siguiente foto se llamaria PANT001 y pisaria.
     * Ver ROOT_DIR_SECTORS. */
    for (sec = 0U; sec < nsec; sec++) {
    spi_flash_read((ROOT_DIR_LBA + sec) * ROOT_DIR_SECTOR_BYTES, sector, sizeof sector);
    for (i = 0U; i < (sizeof(sector) / 32U); i++) {
        const uint8_t *e = &sector[i * 32U];
        uint32_t n = 0UL;
        uint8_t  j, ok = 1U;

        if (e[0] == 0x00U || e[0] == 0xE5U || e[0] == 0xFFU) { continue; }
        if ((e[11] & 0x0FU) == 0x0FU) { continue; }   /* trozo de nombre largo */
        if (npre == 0U || npre > 7U) { continue; }
        for (j = 0U; j < npre; j++) { if (e[j] != (uint8_t)pre[j]) { ok = 0U; } }
        for (j = 0U; j < 3U; j++) { if (e[8U + j] != (uint8_t)ext3[j]) { ok = 0U; } }
        if (!ok) { continue; }
        /* Y las cifras que quedan, TODAS: "SSTV12" no cuenta, ni
         * "SSTVABC". Con el prefijo de cuatro la octava posicion es un
         * blanco y tambien se exige; con uno de seis no sobra ninguna. */
        if (npre == 4U && e[7] != (uint8_t)' ') { continue; }
        for (j = npre; j < (uint8_t)((npre == 4U) ? 7U : 8U); j++) {
            if (e[j] < (uint8_t)'0' || e[j] > (uint8_t)'9') { ok = 0U; break; }
            n = (n * 10UL) + (uint32_t)(e[j] - (uint8_t)'0');
        }
        if (ok && n > max) { max = n; }
    }
    }
    return max;
}

/*
 * Donde empieza EN EL CHIP el primer cluster de un fichero.
 *
 * Hace falta para poder reescribir su cabecera despues, sin exigir que el
 * fichero entero sea contiguo -que es lo que pide fichero_busca() y lo que
 * un fichero escrito a trozos deja de cumplir en cuanto el hueco libre que
 * toca no va pegado al anterior-. El PRIMER cluster si esta siempre en la
 * entrada de directorio, y como spi_flash_anade_trozo() reparte de bloque
 * de borrado en bloque de borrado, ese primer cluster empieza justo en
 * frontera de 4 kB: los 4096 primeros bytes del fichero son un bloque
 * entero y se pueden reescribir de una pieza.
 */
uint8_t spi_flash_fichero_cabeza(const char name8[8], const char ext3[3],
                                 uint32_t *addr)
{
    uint32_t dir_off = 0UL, tam = 0UL;
    uint16_t primero = 0U;

    if (!dir_find_entry(name8, ext3, &dir_off, &primero, &tam)) { return 0U; }
    if (primero < 2U || primero >= (2U + DATA_CLUSTER_COUNT)) { return 0U; }
    if (addr) {
        *addr = SECTOR_DE_CLUSTER(primero) * ROOT_DIR_SECTOR_BYTES;
    }
    return 1U;
}

/* Reescribe los primeros `len` bytes de un fichero (como mucho un bloque de
 * borrado). Es lectura-modificacion-escritura de ese bloque, asi que no
 * levanta bits y no toca lo que haya detras dentro del mismo bloque. */
uint8_t spi_flash_fichero_cabecera_pon(const char name8[8], const char ext3[3],
                                       const uint8_t *datos, uint32_t len)
{
    uint32_t addr = 0UL;

    if (len == 0UL || len > FLASH_SECTOR_SIZE) { return 0U; }
    if (!spi_flash_fichero_cabeza(name8, ext3, &addr)) { return 0U; }
    if ((addr & (FLASH_SECTOR_SIZE - 1U)) != 0U) { return 0U; }  /* no alineado: no es nuestro */
    spi_flash_block_read_modify_write(addr, 0U, datos, len);
    return 1U;
}

const char *spi_flash_anade_porque_txt(spi_anade_r_t r)
{
    switch (r) {
    case SPI_ANADE_OK:         return tr("hecho", "done");
    case SPI_ANADE_SIN_SITIO:  return tr("el disco está lleno", "the disk is full");
    case SPI_ANADE_DIR_LLENO:  return tr("directorio lleno", "directory full");
    case SPI_ANADE_CADENA:     return tr("la cadena no cuadra", "the chain does not add up");
    case SPI_ANADE_TOPE:       return tr("ya tiene 200 trozos", "already has 200 chunks");
    case SPI_ANADE_RARO:       return tr("el fichero es de otro", "the file belongs to another");
    case SPI_ANADE_GEOMETRIA:  return tr("formato no reconocido", "format not recognised");
    default:                   return "?";
    }
}

/*
 * ======================================================================
 * RESERVAR UN FICHERO ENTERO DE GOLPE - 24/09/2026
 * ======================================================================
 *
 * POR QUE, CON NUMEROS
 * --------------------
 * spi_flash_anade_trozo() monta el fichero de 4 kB en 4 kB, y cada
 * añadido paga el precio completo: buscar sitio en la FAT (3 kB de
 * lectura), recorrer la cadena (otros 3), escribir el bloque de datos, y
 * CUATRO ciclos de lectura-modificacion-escritura -releer y reescribir
 * 4 kB enteros para cambiar dos bytes-. El banco lo midio: 53 kB por el
 * bus para escribir 4 kB utiles, o sea 1205 ms por bloque.
 *
 * Para las fotos de SSTV eso no vale. Un bloque se llena cada 4,3
 * renglones a 24 bits, que en Scottie 2 son 1,19 s: escribir iria mas
 * lento que recibir y el anillo de lineas se desbordaria. Medido:
 *
 *     Martin 1,  BMP 24   un bloque cada 1,90 s   ->  63 % del tiempo
 *     Scottie 2, BMP 24   un bloque cada 1,19 s   -> 101 %  NO LLEGA
 *     Martin 2,  BMP 24   un bloque cada 0,97 s   -> 124 %  NO LLEGA
 *
 * Reservando la foto entera al abrirla, la cadena se escribe UNA vez y a
 * partir de ahi cada bloque es un borrado y un programado en una
 * direccion ya conocida: unos 130 ms. Nueve veces menos, y deja de
 * importar el modo y el formato.
 *
 * COMO SE ESCRIBE UNA CADENA LARGA SIN PAGARLA CARA
 * -------------------------------------------------
 * Porque se exige que el hueco sea SEGUIDO. Con los clusters
 * consecutivos, sus entradas de FAT tambien lo son: 61 bloques son 488
 * entradas de 12 bits, o sea 732 bytes corridos. Y la FAT entera de este
 * volumen mide 3072 bytes, que caben en dos bloques de borrado:
 *
 *     FAT1  bytes 2048..5119   -> bloques 0 y 1
 *     FAT2  bytes 5120..8191   -> bloque 1
 *     raiz  bytes 8192..       -> bloque 2
 *
 * Asi que toda la reserva son tres ciclos de lectura-modificacion-
 * escritura para las dos copias de la FAT y uno para el directorio. Unos
 * 600 ms, una sola vez por foto.
 *
 * Un hueco seguido tambien significa que puede NO HABERLO aunque sobre
 * sitio, si el volumen esta fragmentado. Se dice y no se empieza, que es
 * mejor que abrir una foto que no va a caber.
 */

/* Donde vive cada cosa, en bytes desde el principio del chip. */
#define FAT1_OFF   (FAT1_LBA * ROOT_DIR_SECTOR_BYTES)
#define FAT2_OFF   ((FAT1_LBA + FAT_SECTORS) * ROOT_DIR_SECTOR_BYTES)
#define RAIZ_OFF   (ROOT_DIR_LBA * ROOT_DIR_SECTOR_BYTES)

/* Vuelca la parte UTIL de una copia de la FAT desde el borrador (ver
 * FAT_UTIL: lo que el formateador haya reservado de mas no describe ningun
 * cluster, no se ha leido y no se toca),
 * partiendola por los bloques de borrado que cruce. */
static void fat_vuelca(uint32_t off, const uint8_t *fat)
{
    uint32_t hecho = 0U;

    while (hecho < FAT_UTIL) {
        uint32_t abs = off + hecho;
        uint32_t blq = abs & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);
        uint32_t cabe = (blq + FLASH_SECTOR_SIZE) - abs;
        uint32_t n = ((FAT_UTIL - hecho) < cabe) ? (FAT_UTIL - hecho) : cabe;

        spi_flash_block_read_modify_write(abs, abs - blq, &fat[hecho], n);
        hecho += n;
    }
}

static uint8_t reserva_interno(const char name8[8], const char ext3[3],
                               uint32_t bytes, uint32_t *addr, spi_anade_r_t *porque);

uint8_t spi_flash_reserva(const char name8[8], const char ext3[3],
                          uint32_t bytes, uint32_t *addr, spi_anade_r_t *porque)
{
    uint8_t r;

    if (!borrador_coge(BORRADOR_FAT)) {
        if (porque) { *porque = SPI_ANADE_GEOMETRIA; }
        return 0U;
    }
    r = reserva_interno(name8, ext3, bytes, addr, porque);
    borrador_suelta(BORRADOR_FAT);
    return r;
}

/* El borrador comun, con el nombre corto que usaba la variable local que
 * habia aqui. Es un #define y no un "uint8_t *fat = s_fat" A PROPOSITO:
 * con el puntero, los sizeof(fat) que hay dentro de la funcion pasan de
 * valer 4096 a valer 4, la FAT se lee entera en 4 bytes, el driver se cree
 * que el volumen esta vacio y escribe encima de lo que haya. Lo hice asi
 * primero y eso es exactamente lo que paso: el banco de FAT lo cazo con
 * "se ha estropeado ZONAALTABIN" y el compilador no dijo ni mu. Con el
 * #define, el nombre sigue siendo un array y no hay nada que recordar. */
/*
 * EL ESCANEO DE BLOQUES LIBRES, EN UN SITIO - 05/10/2026.
 *
 * Pregunta buena, y la radio no sabia contestarla: decia "el disco esta
 * lleno" y punto. Ahora hay una fila en Ajustes -> Informacion que dice
 * cuanto hay libre, cuanto SEGUIDO y cuantos huecos quedan en el
 * directorio, que son las tres cosas por las que una foto no cabe.
 *
 * Y esa fila no puede tener su propio escaneo: tiene que contestar por el
 * MISMO recorrido que decide si cabe o no. Si no, el dia que discrepen, la
 * fila dira que hay sitio y la radio dira que no.
 *
 * Se mira por bloques de borrado enteros y no por clusters sueltos porque
 * el borrado va por bloques: medio bloque libre no sirve de nada, y
 * empezar a media frontera obligaria a releer para no pisar al vecino.
 *
 * El primer grupo es el de CLUSTER_ALI y no el del cluster 2: ver su
 * comentario. Con el volumen de siempre valen lo mismo.
 *
 * Con `pide` a cero recorre el volumen entero y rellena total y mayor; con
 * `pide` distinto de cero se para en cuanto encuentra ese numero de
 * bloques seguidos, y entonces total y mayor se quedan a medias -que es
 * justo lo que quiere quien solo necesita saber donde ponerlos-.
 */
static void sitio_mira(const uint8_t *fatbuf, uint32_t pide,
                       uint32_t *total, uint32_t *mayor,
                       uint32_t *primero, uint8_t *hallado)
{
    uint32_t b, i;
    uint32_t seguidos = 0U, n_total = 0U, n_mayor = 0U, ini = 0U;
    uint8_t  ok = 0U;

    /*
     * La misma resta que podia dar la vuelta que en probe_fat_scan_interno
     * -ver alli el comentario entero- 08/10/2026, de la revision a fondo
     * de ese dia. Con 2 + clusters por debajo de CLUSTER_ALI la resta de
     * uint32_t se envuelve y este bucle recorre 536 millones de "bloques"
     * leyendo s_fat[] -6.144 bytes- muy fuera de rango; y lo que sale de
     * aqui es DONDE SE ESCRIBE, porque `primero` lo usa quien reserva. Si
     * no hay ni un grupo alineado entero, no hay bloques y no se da ni una
     * vuelta.
     */
    for (b = 0U; ((DATA_CLUSTER_COUNT + 2U) > CLUSTER_ALI) &&
                 (b < ((DATA_CLUSTER_COUNT + 2U - CLUSTER_ALI) / CLUSTERS_PER_BLOCK)); b++) {
        uint32_t c0 = CLUSTER_ALI + (b * CLUSTERS_PER_BLOCK);
        uint8_t  libre = 1U;

        for (i = c0; i < c0 + CLUSTERS_PER_BLOCK; i++) {
            if (fat12_entry(fatbuf, i) != 0x000U) { libre = 0U; break; }
        }
        if (libre) {
            if (seguidos == 0U) { ini = c0; }
            seguidos++;
            n_total++;
            if (seguidos > n_mayor) { n_mayor = seguidos; }
            if (pide != 0U && seguidos == pide) { ok = 1U; break; }
        } else {
            seguidos = 0U;
        }
    }

    if (total)   { *total = n_total; }
    if (mayor)   { *mayor = n_mayor; }
    if (primero) { *primero = ini; }
    if (hallado) { *hallado = ok; }
}

uint8_t spi_flash_sitio(uint32_t *libre_kb, uint32_t *seguido_kb,
                        uint16_t *dir_huecos, uint16_t *dir_ranuras)
{
    uint32_t total = 0U, mayor = 0U, off = 0U;
    uint8_t  term = 0U;

    if (!borrador_coge(BORRADOR_FAT)) { return 0U; }
    if (!geo_lee()) { borrador_suelta(BORRADOR_FAT); return 0U; }

    spi_flash_read(FAT1_OFF, s_fat, FAT_UTIL);
    sitio_mira(s_fat, 0U, &total, &mayor, 0, 0);
    borrador_suelta(BORRADOR_FAT);

    if (libre_kb)   { *libre_kb   = total * (FLASH_SECTOR_SIZE / 1024U); }
    if (seguido_kb) { *seguido_kb = mayor * (FLASH_SECTOR_SIZE / 1024U); }

    /*
     * Y los huecos del directorio. Es la OTRA razon por la que una foto no
     * cabe, y no tiene nada que ver con los kilobytes: este driver usa el
     * primer sector de la raiz y nada mas, o sea dieciseis entradas. Una
     * ranura borrada (0xE5) cuenta como hueco, porque
     * dir_find_end_marker_offset() la reutiliza.
     */
    if (dir_huecos || dir_ranuras) {
        uint8_t  sector[ROOT_DIR_SECTOR_BYTES];
        uint32_t i, sec, nsec = ROOT_DIR_SECTORS;
        uint16_t n = 0U;

        for (sec = 0U; sec < nsec; sec++) {
            spi_flash_read((ROOT_DIR_LBA + sec) * ROOT_DIR_SECTOR_BYTES,
                           sector, sizeof sector);
            for (i = 0U; i < (sizeof(sector) / 32U); i++) {
                uint8_t c = sector[i * 32U];
                if (c == 0x00U || c == 0xFFU || c == 0xE5U) { n++; }
            }
        }
        if (dir_huecos)  { *dir_huecos = n; }
        if (dir_ranuras) { *dir_ranuras = (uint16_t)(nsec * 16UL); }
    }
    (void)off; (void)term;
    return 1U;
}

#define fat s_fat
static uint8_t reserva_interno(const char name8[8], const char ext3[3],
                               uint32_t bytes, uint32_t *addr, spi_anade_r_t *porque)
{
    /* El buffer de 4 kB que habia aqui vive ahora en .bss - ver el
     * comentario gordo de los borradores, arriba. La envoltura de
     * debajo es la que coge y suelta el cerrojo, y existe justo para
     * no tener que soltarlo en cada uno de los return de esta
     * funcion, que es donde se olvida uno. */
    uint8_t  entrada[64];
    uint32_t bloques = bytes / FLASH_SECTOR_SIZE;
    uint32_t clusters = bloques * CLUSTERS_PER_BLOCK;
    uint32_t primero = 0U, i, dir_off = 0U;
    uint8_t  terminador = 0U, hallado = 0U;

    if (porque) { *porque = SPI_ANADE_OK; }
    if (!geo_lee()) {
        if (porque) { *porque = SPI_ANADE_GEOMETRIA; }
        return 0U;
    }
    if (bytes == 0UL || (bytes % FLASH_SECTOR_SIZE) != 0UL) {
        if (porque) { *porque = SPI_ANADE_RARO; }
        return 0U;
    }

    /* El hueco en el directorio, antes de tocar nada: si no lo hay, no
     * tiene sentido haber reservado clusters que luego no alcanza nadie. */
    if (!dir_find_end_marker_offset(&dir_off, &terminador)) {
        if (porque) { *porque = SPI_ANADE_DIR_LLENO; }
        return 0U;
    }
    if ((dir_off + (terminador ? 64U : 32U)) > ROOT_DIR_BYTES) {
        if (porque) { *porque = SPI_ANADE_DIR_LLENO; }
        return 0U;
    }

    spi_flash_read(FAT1_OFF, fat, FAT_UTIL);

    /*
     * Bloques ENTEROS libres y seguidos. Se mira por bloques y no por
     * clusters sueltos porque el borrado va por bloques: medio bloque
     * libre no sirve de nada, y empezar a media frontera obligaria a
     * releer para no pisar al vecino.
     *
     * El primer grupo es el de CLUSTER_ALI y no el del cluster 2: ver su
     * comentario. Con el volumen de siempre valen lo mismo.
     */
    sitio_mira(fat, bloques, 0, 0, &primero, &hallado);
    if (!hallado) {
        /* Puede haber sitio de sobra y aun asi no caber: lo que falta es un
         * hueco SEGUIDO. */
        if (porque) { *porque = SPI_ANADE_SIN_SITIO; }
        return 0U;
    }

    /* La cadena entera, en el buffer. Cada cluster apunta al siguiente y el
     * ultimo dice fin. */
    for (i = 0U; i < clusters; i++) {
        uint32_t c = primero + i;
        uint16_t v = ((i + 1U) < clusters) ? (uint16_t)(c + 1U) : 0x0FFFU;
        fat12_pack_entry(fat, c + (c / 2U), c, v);
    }
    fat_vuelca(FAT1_OFF, fat);
    fat_vuelca(FAT2_OFF, fat);

    /* Y la entrada de directorio, ya con el tamaño definitivo: el fichero
     * nace completo y lo unico que falta es rellenarlo. */
    for (i = 0U; i < (terminador ? 64U : 32U); i++) { entrada[i] = 0x00U; }
    for (i = 0U; i < 8U; i++) { entrada[i] = (uint8_t)name8[i]; }
    for (i = 0U; i < 3U; i++) { entrada[8U + i] = (uint8_t)ext3[i]; }
    entrada[11] = 0x20U;                                  /* ATTR_ARCHIVE */
    sello_pega(entrada);
    entrada[26] = (uint8_t)(primero & 0xFFU);
    entrada[27] = (uint8_t)((primero >> 8) & 0xFFU);
    entrada[28] = (uint8_t)(bytes & 0xFFU);
    entrada[29] = (uint8_t)((bytes >> 8) & 0xFFU);
    entrada[30] = (uint8_t)((bytes >> 16) & 0xFFU);
    entrada[31] = (uint8_t)((bytes >> 24) & 0xFFU);
    escribe_datos_fichero(RAIZ_OFF + dir_off, entrada, terminador ? 64U : 32U);

    if (addr) {
        *addr = SECTOR_DE_CLUSTER(primero) * ROOT_DIR_SECTOR_BYTES;
    }
    return 1U;
}
#undef fat

/*
 * Recorta un fichero reservado a los bytes que de verdad se han usado.
 *
 * POR QUE HACE FALTA
 * ------------------
 * spi_flash_reserva() pide la foto entera por delante, y eso esta bien
 * mientras la foto acabe. Si se corta -se pierde la señal, o era ruido
 * que colo un renglon por casualidad- los bloques que no se llegaron a
 * escribir se quedarian ocupados para siempre: cuatro sustos y el
 * pendrive lleno de ficheros de 240 kB con una linea dentro.
 *
 * Como la reserva es SEGUIDA, recortar es barato: el cluster nuevo ultimo
 * pasa a decir fin y los de detras vuelven a cero. Todo cae en el mismo
 * buffer de la FAT que ya se lee entero, asi que es el mismo precio que
 * reservar - unos 600 ms, una sola vez.
 *
 * `bytes` se redondea hacia arriba a bloque de borrado: no tiene sentido
 * liberar medio bloque cuando el borrado va por bloques enteros.
 */
static uint8_t recorta_interno(const char name8[8], const char ext3[3], uint32_t bytes);

/*
 * BORRAR UN FICHERO DEL DISCO - 25/09/2026.
 *
 * Era cierto, y faltaba la pieza: este driver sabia crear, ampliar,
 * recortar y sobrescribir, pero no borrar. ICAO24.BIN son medio mega en un
 * disco de pocos megas, y una vez esta en la zona alta de la flash no
 * pinta nada ahi.
 *
 * EL ORDEN IMPORTA Y NO ES EL INTUITIVO. Se marca PRIMERO la entrada del
 * directorio y DESPUES se sueltan los clusters:
 *
 *   entrada primero  ->  si se va la luz en medio quedan clusters
 *                        ocupados sin dueno. Un chkdsk los recupera y
 *                        mientras tanto no pasa nada.
 *   clusters primero ->  si se va la luz en medio queda una entrada VIVA
 *                        apuntando a clusters que ya estan libres. El
 *                        siguiente fichero que se escriba se mete encima
 *                        y eso ya es corrupcion de verdad.
 *
 * Perder sitio es reversible; que dos ficheros compartan clusters no.
 *
 * LA CADENA SE RECORRE, NO SE SUPONE. recorta_interno() da por hecho que
 * los clusters van seguidos, y para los ficheros que escribe la radio es
 * cierto porque se los reserva ella. Este no: ICAO24.BIN lo ha copiado
 * Windows, y Windows lo parte por donde le da la gana. Asi que se sigue
 * la FAT eslabon a eslabon, con tope de cordura para no colgarse si la
 * cadena tiene un bucle.
 */
/*
 * Como dir_find_entry() pero por los 32 sectores del directorio raiz, y
 * devolviendo el desplazamiento ABSOLUTO de la entrada -no el relativo al
 * primer sector-, que es lo que hace falta para poder escribir en ella
 * este en el sector que este.
 */
static uint8_t dir_busca_todo(const char name8[8], const char ext3[3],
                              uint32_t *out_off, uint16_t *out_c0, uint32_t *out_tam)
{
    uint8_t sector[ROOT_DIR_SECTOR_BYTES];
    uint32_t i, sec;
    /* Los sectores que la raiz TIENE, no un 32 a mano - 08/10/2026, de la
     * revision a fondo de ese dia. Ver el comentario entero en
     * fichero_busca_interno(), que tenia el mismo 32: con una raiz de 14 o
     * 16 sectores, los de detras son ZONA DE DATOS, y lo que se devuelve
     * de aqui es el desplazamiento donde ESCRIBIR -quien llama le mete el
     * nuevo tamaño, o un 0xE5-. O sea escribir encima de los datos de otro
     * fichero creyendo que es una entrada de directorio. */
    uint32_t nsec = ROOT_DIR_SECTORS;

    for (sec = 0U; sec < nsec; sec++) {
        uint32_t base = (ROOT_DIR_LBA + sec) * ROOT_DIR_SECTOR_BYTES;

        spi_flash_read(base, sector, sizeof(sector));
        for (i = 0U; i < (sizeof(sector) / 32U); i++) {
            const uint8_t *e = &sector[i * 32U];
            uint8_t match = 1U;
            uint32_t j;

            if (e[0] == 0x00U) { return 0U; }    /* fin del directorio */
            if ((e[0] == 0xE5U) || (e[11] == 0x0FU) ||
                ((e[11] & 0x18U) != 0U)) { continue; }

            for (j = 0U; j < 8U; j++) {
                if (e[j] != (uint8_t)name8[j]) { match = 0U; break; }
            }
            for (j = 0U; match && (j < 3U); j++) {
                if (e[8U + j] != (uint8_t)ext3[j]) { match = 0U; break; }
            }
            if (!match) { continue; }

            *out_off = base + (i * 32U);
            *out_c0  = (uint16_t)(e[26] | ((uint16_t)e[27] << 8));
            *out_tam = (uint32_t)e[28] | ((uint32_t)e[29] << 8)
                     | ((uint32_t)e[30] << 16) | ((uint32_t)e[31] << 24);
            return 1U;
        }
    }
    return 0U;
}

static uint8_t fichero_borra_interno(const char name8[8], const char ext3[3]);

uint8_t spi_flash_fichero_borra(const char name8[8], const char ext3[3])
{
    uint8_t r;

    if (!borrador_coge(BORRADOR_FAT)) {
        return 0U;
    }
    r = fichero_borra_interno(name8, ext3);
    borrador_suelta(BORRADOR_FAT);
    return r;
}

#define fat s_fat
static uint8_t fichero_borra_interno(const char name8[8], const char ext3[3])
{
    uint8_t  marca = 0xE5U;      /* "aqui hubo un fichero" en FAT */
    uint32_t dir_off = 0UL, tam = 0UL;
    uint16_t primero = 0U;
    uint32_t abs, blq, c, n;

    if (!geo_lee()) { return 0U; }
    /*
     * LOS 32 SECTORES DEL DIRECTORIO, NO EL PRIMERO. 27/09/2026.
     *
     * Aqui habia un dir_find_entry(), que mira SOLO el primer sector -16
     * entradas-. Pero el fichero que se va a borrar es el mismo que
     * encontro fichero_busca(), que mira los 32 a proposito y lleva el
     * aviso escrito encima: "un fichero copiado desde Windows puede caer
     * mas adelante, sobre todo si ademas lleva entrada de nombre largo".
     *
     * O sea que con el disco algo lleno el fichero se copiaba bien y no
     * se borraba nunca, en silencio. Y como la carga es automatica al
     * arrancar, eso son treinta segundos de copia y 127 bloques de flash
     * reescritos EN CADA ENCENDIDO, para siempre, sin forma de pararlo
     * desde la radio.
     */
    if (!dir_busca_todo(name8, ext3, &dir_off, &primero, &tam)) { return 0U; }

    /* 1. La entrada. El bloque se calcula en vez de darlo por alineado:
     * RAIZ_OFF no tiene por que caer en frontera de 4 kB y el offset que
     * pide block_read_modify_write es desde el principio del BLOQUE, no
     * desde RAIZ_OFF. */
    abs = dir_off;                 /* ya es absoluto: ver dir_busca_todo() */
    blq = abs & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);
    spi_flash_block_read_modify_write(abs, abs - blq, &marca, 1U);

    /* 1b. Y LAS ENTRADAS DE NOMBRE LARGO QUE VAN DELANTE - 18/10/2026.
     *
     * Encontrado con el banco nuevo sim/bd_borra.c, y no por mirar el
     * codigo: lo dijo fsck.fat al juzgar el volumen de despues.
     *
     *     Orphaned long file name part ":Fza:FzX:Fzq..."
     *
     * Cuando Windows copia un fichero cuyo nombre no cabe en 8.3 -o que
     * lleva mayusculas y minusculas mezcladas- pone DELANTE de la entrada
     * normal una o varias entradas de nombre largo, con atributo 0x0F.
     * dir_busca_todo() se las salta a proposito, que es lo correcto para
     * BUSCAR; pero borrar solo la de 8.3 deja esas colgando sin dueno, y
     * eso es exactamente lo que chkdsk le enseña al usuario como "el disco
     * tiene errores". El fichero esta borrado y el volumen esta sucio.
     *
     * Pasa con cualquier fichero que el usuario traiga con nombre largo:
     * un .MAP llamado "europa detalle.map" se queda como EUROPA~1.MAP con
     * dos entradas de nombre largo delante.
     *
     * SE COMPRUEBA LA SUMA, no solo el atributo. El byte 13 de cada
     * entrada de nombre largo lleva la suma del nombre 8.3 al que
     * pertenece; sin mirarla, un huerfano que ya estuviera ahi de antes
     * -de un borrado hecho por otro- se tomaria por nuestro. Se para en
     * cuanto una no cuadra, o en la que lleva el bit 0x40, que es la
     * ultima del grupo.
     *
     * CUESTA UN BORRADO DE BLOQUE POR ENTRADA, y se admite: son una o dos
     * casi siempre, el formato no deja pasar de veinte, y esto solo corre
     * cuando de verdad hay nombre largo delante.
     */
    {
        uint8_t suma = 0U;
        uint32_t j, e_abs = abs;

        for (j = 0U; j < 11U; j++) {
            uint8_t ch = (j < 8U) ? (uint8_t)name8[j] : (uint8_t)ext3[j - 8U];
            suma = (uint8_t)(((suma & 1U) ? 0x80U : 0U) + (suma >> 1) + ch);
        }
        for (j = 0U; j < 20U; j++) {
            uint8_t ent[32];

            if (e_abs < (ROOT_DIR_LBA * ROOT_DIR_SECTOR_BYTES) + 32UL) { break; }
            e_abs -= 32UL;
            spi_flash_read(e_abs, ent, sizeof ent);
            if (ent[11] != 0x0FU || ent[0] == 0xE5U || ent[13] != suma) { break; }
            blq = e_abs & ~(uint32_t)(FLASH_SECTOR_SIZE - 1U);
            spi_flash_block_read_modify_write(e_abs, e_abs - blq, &marca, 1U);
            if ((ent[0] & 0x40U) != 0U) { break; }   /* la ultima del grupo */
        }
    }

    /* 2. Y la cadena, si la entrada apuntaba a algun sitio con sentido.
     * Un fichero de 0 bytes no tiene cadena y no es un error. */
    if ((primero >= 2U) && (primero < (2U + DATA_CLUSTER_COUNT))) {
        spi_flash_read(FAT1_OFF, fat, FAT_UTIL);
        c = primero;
        for (n = 0U; n < DATA_CLUSTER_COUNT; n++) {
            uint16_t sig = fat12_entry(fat, c);
            fat12_pack_entry(fat, c + (c / 2U), c, 0x000U);
            if ((sig < 2U) || (sig >= (2U + DATA_CLUSTER_COUNT))) {
                break;                      /* fin de cadena, o cadena rota */
            }
            c = sig;
        }
        fat_vuelca(FAT1_OFF, fat);
        fat_vuelca(FAT2_OFF, fat);
    }
    return 1U;
}
#undef fat

uint8_t spi_flash_recorta(const char name8[8], const char ext3[3], uint32_t bytes)
{
    uint8_t r;

    if (!borrador_coge(BORRADOR_FAT)) {
        return 0U;
    }
    r = recorta_interno(name8, ext3, bytes);
    borrador_suelta(BORRADOR_FAT);
    return r;
}

/* El borrador comun, con el nombre corto que usaba la variable local que
 * habia aqui. Es un #define y no un "uint8_t *fat = s_fat" A PROPOSITO:
 * con el puntero, los sizeof(fat) que hay dentro de la funcion pasan de
 * valer 4096 a valer 4, la FAT se lee entera en 4 bytes, el driver se cree
 * que el volumen esta vacio y escribe encima de lo que haya. Lo hice asi
 * primero y eso es exactamente lo que paso: el banco de FAT lo cazo con
 * "se ha estropeado ZONAALTABIN" y el compilador no dijo ni mu. Con el
 * #define, el nombre sigue siendo un array y no hay nada que recordar. */
#define fat s_fat
static uint8_t recorta_interno(const char name8[8], const char ext3[3], uint32_t bytes)
{
    /* Ver el comentario gordo de los borradores, arriba. */
    uint8_t  tam4[4];
    uint32_t dir_off = 0UL, viejo = 0UL;
    uint16_t primero = 0U;
    uint32_t bloques, quedan, tenia, i;

    if (!geo_lee()) { return 0U; }
    if (!dir_find_entry(name8, ext3, &dir_off, &primero, &viejo)) { return 0U; }
    if (primero < 2U || primero >= (2U + DATA_CLUSTER_COUNT)) { return 0U; }

    bloques = (bytes + FLASH_SECTOR_SIZE - 1UL) / FLASH_SECTOR_SIZE;
    if (bloques == 0UL) { bloques = 1UL; }
    quedan = bloques * CLUSTERS_PER_BLOCK;
    tenia  = (viejo + CLUSTER_BYTES - 1UL) / CLUSTER_BYTES;
    /*
     * Y QUE ESOS CLUSTERS EXISTAN - 08/10/2026, de la revision a fondo de
     * ese dia.
     *
     * `tenia` sale de `viejo`, que es el campo de tamaño de la entrada de
     * directorio: un dato que escribe el PC y del que aqui no se habia
     * comprobado nada. Del primer cluster si -la linea de arriba exige
     * que este en el volumen-, pero del NUMERO de clusters no, y es el que
     * manda en el bucle de abajo.
     *
     * Con una entrada que diga, por ejemplo, 0x00400000 bytes en un
     * volumen de 2.000 clusters, `tenia` sale 8.192 y el bucle llama a
     * fat12_pack_entry() con clusters que no existen. Esa funcion escribe
     * en s_fat[], que mide 6.144 bytes, en el desplazamiento c + c/2: con
     * c por las nubes se escribe MUY fuera del array, y encima del
     * borrador vive el resto del .bss del fichero. Y lo que se vuelca
     * detras a las dos copias de la FAT es ese borrador.
     *
     * Basta con exigir que el ultimo cluster que la entrada dice tener
     * siga siendo un cluster del volumen. Si no lo es, la entrada no
     * cuadra con el volumen y no hay recorte posible que tenga sentido:
     * se dice que no y no se toca la FAT.
     */
    if (primero + tenia > 2U + DATA_CLUSTER_COUNT) { return 0U; }
    if (quedan >= tenia) { return 1U; }   /* no sobra nada: nada que hacer */

    spi_flash_read(FAT1_OFF, fat, FAT_UTIL);
    /* El nuevo ultimo dice fin... */
    fat12_pack_entry(fat, (primero + quedan - 1U) + ((primero + quedan - 1U) / 2U),
                     primero + quedan - 1U, 0x0FFFU);
    /* ...y los de detras vuelven a estar libres. */
    for (i = quedan; i < tenia; i++) {
        uint32_t c = primero + i;
        fat12_pack_entry(fat, c + (c / 2U), c, 0x000U);
    }
    fat_vuelca(FAT1_OFF, fat);
    fat_vuelca(FAT2_OFF, fat);

    /* Y el tamaño, que es lo ultimo: mientras la entrada diga de mas, lo
     * peor que hay es una cola que no se lee. Al reves -el tamaño primero-
     * quedaria un fichero diciendo que tiene datos en clusters que ya
     * estan libres, y eso si es corrupcion. */
    bytes = bloques * FLASH_SECTOR_SIZE;
    tam4[0] = (uint8_t)(bytes & 0xFFU);
    tam4[1] = (uint8_t)((bytes >> 8) & 0xFFU);
    tam4[2] = (uint8_t)((bytes >> 16) & 0xFFU);
    tam4[3] = (uint8_t)((bytes >> 24) & 0xFFU);
    escribe_datos_fichero(RAIZ_OFF + dir_off + 28U, tam4, 4U);
    return 1U;
}
#undef fat

/*
 * ======================================================================
 * EL RESPALDO DEL DIRECTORIO - 30/10/2026. Lo que se pidio no fue
 * rescatar lo de dentro: fue que no vuelva a ocurrir.
 * ======================================================================
 *
 * QUE PASO. Un usuario apago la radio mientras guardaba y perdio 124
 * nombres de fichero. La imagen del disco lo dijo sin margen de duda: el
 * primer bloque de 4 kB del directorio raiz, a 0xFF -flash recien borrada
 * y nunca regrabada-; el segundo, intacto. Para cambiar UNA entrada hay
 * que borrar los 4 kB en los que vive, y en esos 4 kB caben 128 entradas
 * de OTROS ficheros.
 *
 * LA MITAD DEL ARREGLO esta unas funciones mas arriba: el guardado de
 * ajustes ya no toca el directorio cuando la entrada no cambia (ver
 * entrada_ya_dice_lo_mismo). Eso quita la ventana del camino que corre
 * cada dos por tres, que es el que le toco.
 *
 * ESTA ES LA OTRA MITAD, para los caminos que SI tienen que tocarlo:
 * crear un fichero, borrarlo, y el tamaño de uno que crece a trozos -una
 * carta de fax actualiza el suyo cada dos segundos y medio-. Ahi el
 * borrado es inevitable, asi que lo que se hace es poder DESHACERLO:
 *
 *   1. antes de borrar el bloque del directorio, se guarda una copia de
 *      lo que va a quedar en el, en un fichero del propio disco;
 *   2. se borra y se graba el bloque de verdad;
 *   3. se anula la copia.
 *
 * Si la corriente se va en el paso 2, al arrancar la copia sigue viva y
 * el bloque no cuadra con ella: se regraba y no se ha perdido nada. Si se
 * va en el 1, el directorio no se ha tocado todavia. Si se va en el 3, la
 * copia dice exactamente lo que ya hay y no se hace nada.
 *
 * POR QUE NO LLEVA CRC. No hace falta, y uno de mas seria otra verdad que
 * mantener. La cabecera vive en un bloque DISTINTO del de los datos y se
 * graba DESPUES de que los datos esten enteros: una copia a medias no
 * llega a tener cabecera, y sin cabecera no existe. La suma que si lleva
 * es para cazar un disco movido por el PC, no un corte de corriente.
 *
 * DONDE VIVE. En un fichero normal del volumen, RESPALDO.BIN, de dos
 * bloques: el primero para la copia y el segundo para la cabecera. Se
 * crea solo la primera vez que hace falta. Si no se puede crear -disco
 * lleno, volumen que este driver no sabe escribir- el resto sigue
 * funcionando exactamente como antes: sin red, pero sin romper nada.
 *
 * Y SU PROPIA ENTRADA NO SE TOCA NUNCA: tamaño fijo y cluster fijo, o sea
 * que entrada_ya_dice_lo_mismo() la deja en paz. Si no fuera asi, escribir
 * el respaldo pediria respaldo, y eso no acaba.
 */
#define RESPALDO_N8      "RESPALDO"
#define RESPALDO_E3      "BIN"
#define RESPALDO_BYTES   (2U * FLASH_SECTOR_SIZE)
#define RESPALDO_CAB_N   17U

static const uint8_t k_respaldo_magia[8] = {
    'R', 'S', 'P', 'L', 'D', 'O', '1', 0x00U
};

/* s_respaldo_addr y s_respaldo_mirado viven mucho mas arriba, junto a las
 * declaraciones adelantadas: las borra spi_flash_geo_olvida(), que esta
 * antes en el fichero. Se olvidan con la geometria porque la direccion
 * sale de ella y el volumen puede cambiar por USB. */

/* ¿Es este bloque parte del directorio raiz? Lo pregunta
 * spi_flash_block_read_modify_write(), que esta antes de que existan las
 * macros de la geometria. */
static uint8_t respaldo_es_raiz(uint32_t block_addr)
{
    if (!geo_lee()) { return 0U; }
    if (block_addr < RAIZ_ABS) { return 0U; }
    return (uint8_t)(block_addr < (RAIZ_ABS + ROOT_DIR_BYTES));
}

__attribute__((noinline))
static uint32_t respaldo_suma(const uint8_t *d, uint32_t n)
{
    uint32_t s = 0x1234ABCDUL;
    uint32_t i;

    for (i = 0U; i < n; i++) {
        s = (s << 1) | (s >> 31);     /* una vuelta, para que el orden cuente */
        s += (uint32_t)d[i];
    }
    return s;
}

/*
 * SOLO BUSCA. NO CREA, Y ESTO NO ES UN DETALLE - 30/10/2026, lo cazo
 * sim/fatanade.c la misma tarde.
 *
 * La primera version creaba el fichero aqui mismo, "la primera vez que
 * haga falta". Y hacer falta, hace falta DENTRO de
 * spi_flash_block_read_modify_write(), con el borrador comun COGIDO. Crear
 * un fichero vuelve a entrar por ahi, el borrador ya esta pillado,
 * borrador_coge() dice que no... y esa funcion se vuelve SIN ESCRIBIR, en
 * silencio. Resultado: el directorio no se actualiza y el banco de la
 * carta de fax sale con "se ha estropeado WFAX001 BMP".
 *
 * O sea que el remedio se estaba llevando por delante justo lo que venia a
 * proteger. Crear el fichero es cosa del arranque, donde no hay nada
 * cogido: ver spi_flash_respaldo_repara().
 */
static uint32_t respaldo_donde(void)
{
    uint32_t dir_off = 0UL, viejo = 0UL;
    uint16_t primero = 0U;

    if (s_respaldo_addr != 0UL) { return s_respaldo_addr; }
    if (s_respaldo_mirado)      { return 0UL; }
    s_respaldo_mirado = 1U;

    /* dir_find_entry() solo LEE: no coge ningun borrador, asi que se puede
     * llamar desde dentro de una escritura. */
    if (dir_find_entry(RESPALDO_N8, RESPALDO_E3, &dir_off, &primero, &viejo)) {
        if ((viejo == RESPALDO_BYTES) &&
            (primero >= 2U) && (primero < (2U + DATA_CLUSTER_COUNT))) {
            s_respaldo_addr = SECTOR_DE_CLUSTER(primero) * ROOT_DIR_SECTOR_BYTES;
            return s_respaldo_addr;
        }
        /* Existe pero no es el nuestro -otro tamaño, otro sitio-. No se
         * toca: borrarlo seria tocar el directorio, que es justo lo que
         * esto intenta proteger. Sin red. */
        debug_print("respaldo: RESPALDO.BIN existe pero no cuadra - sin red\n");
    }
    return 0UL;
}

/*
 * Y crearlo, que es cosa del arranque y de nadie mas. Ver respaldo_donde().
 * Sin el fichero no hay red, y el resto del driver sigue exactamente como
 * estaba antes de que esto existiera.
 */
static void respaldo_crea_si_falta(void)
{
    spi_anade_r_t porque;
    uint32_t addr = 0UL;

    if (respaldo_donde() != 0UL) { return; }
    if (s_respaldo_addr != 0UL)  { return; }

    if (!spi_flash_reserva(RESPALDO_N8, RESPALDO_E3, RESPALDO_BYTES,
                           &addr, &porque)) {
        debug_print("respaldo: no se ha podido reservar RESPALDO.BIN - sin red\n");
        return;
    }
    s_respaldo_addr   = addr;
    s_respaldo_mirado = 1U;
    debug_print_hex32("respaldo: RESPALDO.BIN creado en", addr);
}

/* ¿Hay algo que perder en este bloque? Entradas vivas que NO son la que
 * se va a tocar. Si no hay ninguna, el borrado no se lleva nada de nadie
 * y no hace falta pagar el respaldo. */
static uint8_t respaldo_hace_falta(const uint8_t *bloque, uint32_t salta_off)
{
    uint32_t i;
    uint32_t vivas = 0U;

    for (i = 0U; i + 32U <= (uint32_t)FLASH_SECTOR_SIZE; i += 32U) {
        uint8_t b0 = bloque[i];

        if (i == (salta_off & ~31UL)) { continue; }
        if (b0 == 0x00U || b0 == 0xE5U || b0 == 0xFFU) { continue; }
        vivas++;
    }
    return (uint8_t)(vivas != 0U);
}

/* Guarda la copia de lo que va a quedar en `destino`. Devuelve 1 si la
 * red esta puesta. */
static uint8_t respaldo_guarda(uint32_t destino, const uint8_t *contenido4k)
{
    uint32_t base = respaldo_donde();
    uint8_t  cab[RESPALDO_CAB_N];
    uint32_t suma;
    uint32_t i;

    if (base == 0UL) { return 0U; }

    /* Los dos bloques, en blanco. La cabecera PRIMERO: asi, si la
     * corriente se va entre medias, lo que queda es una copia sin
     * cabecera, o sea ninguna. */
    spi_flash_sector_erase_4k(base + FLASH_SECTOR_SIZE);
    spi_flash_write_block_4k(base, contenido4k);

    suma = respaldo_suma(contenido4k, FLASH_SECTOR_SIZE);
    for (i = 0U; i < 8U; i++) { cab[i] = k_respaldo_magia[i]; }
    cab[8]  = (uint8_t)(destino & 0xFFU);
    cab[9]  = (uint8_t)((destino >> 8) & 0xFFU);
    cab[10] = (uint8_t)((destino >> 16) & 0xFFU);
    cab[11] = (uint8_t)((destino >> 24) & 0xFFU);
    cab[12] = (uint8_t)(suma & 0xFFU);
    cab[13] = (uint8_t)((suma >> 8) & 0xFFU);
    cab[14] = (uint8_t)((suma >> 16) & 0xFFU);
    cab[15] = (uint8_t)((suma >> 24) & 0xFFU);
    cab[16] = 0xFFU;                  /* viva; se apaga a 0x00 al acabar */
    spi_flash_page_program(base + FLASH_SECTOR_SIZE, cab, RESPALDO_CAB_N);
    return 1U;
}

/*
 * Anula la copia. UN BYTE, y sin borrar nada: una flash NOR puede pasar
 * bits de 1 a 0 sin borrado, y 0xFF -> 0x00 solo apaga bits. Por eso esto
 * no abre otra ventana: no hay nada que interrumpir.
 */
static void respaldo_anula_en(uint32_t base)
{
    uint8_t cero = 0x00U;

    if (base == 0UL) { return; }
    spi_flash_page_program(base + FLASH_SECTOR_SIZE + 16U, &cero, 1U);
}

static void respaldo_anula(void)
{
    respaldo_anula_en(s_respaldo_addr);
}

/* Deja el respaldo en su sitio: si la copia venia de un barrido -y no del
 * directorio- se olvida y el fichero se vuelve a crear como es debido. Ver
 * la nota de "no se adopta como sitio de escritura". */
static uint8_t respaldo_cierra(uint8_t suelta, uint8_t r)
{
    if (suelta) {
        s_respaldo_addr   = 0UL;
        s_respaldo_mirado = 0U;
        respaldo_crea_si_falta();
    }
    return r;
}

uint8_t spi_flash_respaldo_repara(void)
{
    uint32_t base;
    uint8_t  cab[RESPALDO_CAB_N];
    uint32_t destino, suma, i;
    uint8_t  suelta = 0U;   /* 1 = la copia salio del barrido, no del directorio */

    if (!geo_lee()) { return 0U; }
    base = respaldo_donde();
    if (base == 0UL) {
        /*
         * ==============================================================
         * Y SI NO APARECE EN EL DIRECTORIO, SE BUSCA A MANO.
         * 30/10/2026, y esto lo cazo el propio banco del apagon.
         * ==============================================================
         *
         * LA PESCADILLA. Donde esta la copia se averigua leyendo la
         * entrada de RESPALDO.BIN... que vive en el mismo bloque de 4 kB
         * que se acaba de borrar. O sea que justo en el caso que esto
         * existe para arreglar, la copia no se puede encontrar.
         *
         * El banco lo dijo con todas las letras: copia valida -magia,
         * destino y suma cuadrando- y la reparacion sin hacerse, porque
         * dir_find_entry() no encontraba el fichero en un directorio en
         * blanco.
         *
         * Asi que si el directorio no la da, se barre la zona de datos
         * bloque a bloque buscando la magia. Son ocho bytes por bloque de
         * 4 kB -unos 1.800 bloques en este volumen- y solo corre cuando ha
         * habido un apagon de los malos; en un arranque normal la entrada
         * esta y esto no se toca.
         */
        uint32_t b;

        for (b = DATA_START_SECTOR * ROOT_DIR_SECTOR_BYTES;
             (b + 2U * FLASH_SECTOR_SIZE) <= (geo()->sectores * ROOT_DIR_SECTOR_BYTES);
             b += FLASH_SECTOR_SIZE) {
            uint8_t m[8];
            uint32_t j;
            uint8_t  vale = 1U;

            spi_flash_read(b + FLASH_SECTOR_SIZE, m, sizeof m);
            for (j = 0U; j < sizeof m; j++) {
                if (m[j] != k_respaldo_magia[j]) { vale = 0U; break; }
            }
            if (vale) { base = b; break; }
        }
        if (base == 0UL) {
            /* No hay copia en ningun sitio: o nunca la hubo, o el fichero
             * no existe todavia. Se crea AQUI, en el arranque, que es el
             * unico sitio donde no hay nada cogido. Ver respaldo_donde(). */
            respaldo_crea_si_falta();
            return 0U;
        }
        debug_print_hex32("respaldo: la copia no estaba en el directorio, "
                          "barrida y encontrada en", base);
        /*
         * *** Y NO SE ADOPTA COMO SITIO DE ESCRITURA. 31/10/2026, y lo
         * destapo el usuario preguntando si podia borrar RESPALDO.BIN. ***
         *
         * Lo que el barrido encuentra es la MAGIA, no el fichero. Y la
         * magia sigue ahi aunque el fichero ya no este: borrar en FAT
         * marca la entrada y suelta la cadena, pero no toca los datos. Si
         * el usuario borra RESPALDO.BIN desde el PC, el barrido del
         * arranque siguiente encuentra los restos y -antes de esta nota-
         * se los quedaba en s_respaldo_addr. A partir de ahi, cada copia
         * se grababa sobre DOS BLOQUES LIBRES del volumen, que Windows
         * puede haber dado ya a otro fichero. El remedio estropeando lo
         * de al lado, otra vez.
         *
         * Asi que lo encontrado sirve SOLO para reparar, en solo lectura y
         * para esta vez. Al terminar se tira y se vuelve a crear el
         * fichero por el camino bueno, con su entrada en el directorio.
         */
        suelta = 1U;
    }

    spi_flash_read(base + FLASH_SECTOR_SIZE, cab, RESPALDO_CAB_N);
    for (i = 0U; i < 8U; i++) {
        if (cab[i] != k_respaldo_magia[i]) { return respaldo_cierra(suelta, 0U); }
    }
    /* Ya anulada: nada que reparar. */
    if (cab[16] != 0xFFU) { return respaldo_cierra(suelta, 0U); }

    destino = (uint32_t)cab[8] | ((uint32_t)cab[9] << 8)
              | ((uint32_t)cab[10] << 16) | ((uint32_t)cab[11] << 24);
    suma    = (uint32_t)cab[12] | ((uint32_t)cab[13] << 8)
              | ((uint32_t)cab[14] << 16) | ((uint32_t)cab[15] << 24);

    /*
     * Y QUE EL DESTINO SEA DEL DIRECTORIO RAIZ. La cabecera la escribe
     * este driver, pero el disco pasa por un PC: una copia de otro volumen
     * no puede acabar grabada sobre un sitio cualquiera del chip.
     */
    if (destino < RAIZ_ABS) { return respaldo_cierra(suelta, 0U); }
    if (destino >= (RAIZ_ABS + ROOT_DIR_BYTES)) { return respaldo_cierra(suelta, 0U); }
    if ((destino & (uint32_t)(FLASH_SECTOR_SIZE - 1U)) != 0U) {
        return respaldo_cierra(suelta, 0U);
    }

    if (!borrador_coge(BORRADOR_SECTOR)) { return respaldo_cierra(suelta, 0U); }
    spi_flash_read(base, s_sector, FLASH_SECTOR_SIZE);
    if (respaldo_suma(s_sector, FLASH_SECTOR_SIZE) != suma) {
        /* Copia a medias o disco movido: no vale, y no se toca nada. */
        borrador_suelta(BORRADOR_SECTOR);
        respaldo_anula_en(base);
        return respaldo_cierra(suelta, 0U);
    }

    /*
     * ¿HACE FALTA? Solo si lo que hay no es lo que tendria que haber. Se
     * compara de 64 en 64 bytes contra la copia y se sale en cuanto algo
     * no cuadra: con el bloque borrado a 0xFF eso pasa en la primera
     * vuelta, que es el caso que de verdad importa.
     *
     * Y comparar es mas fuerte que mirar si esta en blanco: un corte EN
     * MITAD de la grabacion deja el bloque ni borrado ni bueno, y asi
     * tambien se repara.
     */
    {
        uint8_t  trozo[64];
        uint32_t off;
        uint8_t  igual = 1U;

        for (off = 0U; off < (uint32_t)FLASH_SECTOR_SIZE; off += sizeof trozo) {
            spi_flash_read(destino + off, trozo, sizeof trozo);
            for (i = 0U; i < sizeof trozo; i++) {
                if (trozo[i] != s_sector[off + i]) { igual = 0U; break; }
            }
            if (!igual) { break; }
        }
        if (igual) {
            borrador_suelta(BORRADOR_SECTOR);
            respaldo_anula_en(base);
            return respaldo_cierra(suelta, 0U);   /* el guardado si termino */
        }
    }

    debug_print_hex32("respaldo: el directorio no cuadra - se repara el bloque", destino);
    spi_flash_write_block_4k(destino, s_sector);
    borrador_suelta(BORRADOR_SECTOR);
    respaldo_anula_en(base);
    return respaldo_cierra(suelta, 1U);
}

/* =======================================================================
 * EL FICHERO QUE CRECE A TRAMOS - 20/10/2026
 * =======================================================================
 *
 * Las dos cosas salen de lo mismo. Una carta de fax no se sabe cuanto
 * mide hasta que acaba, asi que el fichero tenia que crecer, y crecia
 * llamando a spi_flash_anade_trozo() UNA VEZ POR BLOQUE DE 4 kB. Eso lo
 * cambie sin medir lo que costaba, y cuesta esto -medido en
 * sim/fatanade.c, contra el W25Q simulado con los tiempos del fabricante-:
 *
 *     20 trozos: peor 308 ms, media 303 ms
 *
 * Trescientos milisegundos CADA DOS SEGUNDOS Y MEDIO. Y no son calculo:
 * son el chip parado. Durante ese rato el bucle principal no mira el
 * tactil, y de ahi que los botones dejaran de responder.
 *
 * De donde salen: recorrer la FAT entera buscando un hueco, escribir las
 * DOS copias de la FAT, reescribir la entrada de directorio... todo eso
 * para colocar 4 kB. El trabajo de administracion es el mismo tanto si se
 * pide un bloque como si se piden dieciseis.
 *
 * ASI QUE SE PIDEN DIECISEIS. Esta funcion reserva un TRAMO seguido -64 kB
 * por omision- y lo encadena al final del fichero de una vez. Dentro del
 * tramo, cada bloque es una escritura en una direccion ya conocida:
 * spi_flash_write_block_4k(), unos 51 ms. O sea:
 *
 *     antes   303 ms cada 4 kB
 *     ahora    51 ms cada 4 kB, mas un tramo cada dieciseis
 *
 * A 120 lineas por minuto un bloque son dos segundos y medio y un tramo
 * son cuarenta segundos. El parpadeo largo pasa de uno cada dos segundos
 * a uno cada cuarenta.
 *
 * Y EL FICHERO ES UNO. Ese era el otro sintoma: con el camino de antes,
 * en cuanto una llamada fallaba se cerraba el fichero y el siguiente
 * intento abria otro, y de ahi la lista de WFAX001..WFAX020 de 4 kB -la
 * cabecera y nada mas-. Aqui el fichero se crea en la primera llamada y
 * todas las demas lo alargan: el nombre no cambia nunca.
 *
 * SI NO HAY UN TRAMO ENTERO SEGUIDO, SE COGE LO QUE HAYA. Se pide lo que
 * se queria y, si el volumen esta repartido, se va bajando a la mitad
 * hasta un solo bloque. Un pendrive fragmentado hace la grabacion mas
 * lenta, pero no la impide: eso es lo que antes salia como "NO CABE: PIDE
 * 448 kB SEGUIDOS, HAY 216" con sitio de sobra en el disco.
 *
 * Devuelve en `addr` el primer byte del tramo NUEVO y en `dados` cuantos
 * bloques trae. Quien escribe lleva su propia cuenta de por cual va.
 */
#define fat s_fat
static uint8_t amplia_interno(const char name8[8], const char ext3[3],
                              uint32_t bloques, uint32_t *addr, uint32_t *dados,
                              spi_anade_r_t *porque)
{
    uint32_t dir_off = 0UL, tam = 0UL, ultimo = 0UL, cuantos = 0UL;
    uint16_t primero = 0U;
    uint32_t ini = 0UL, i, pide, nuevos;
    uint8_t  hallado = 0U;
    uint8_t  tam4[4];

    if (porque) { *porque = SPI_ANADE_OK; }
    if (!geo_lee()) {
        if (porque) { *porque = SPI_ANADE_GEOMETRIA; }
        return 0U;
    }
    if (bloques == 0UL) { bloques = 1UL; }

    /*
     * No existe todavia: nace. reserva_interno() ya sabe buscar el hueco,
     * encadenar y poner la entrada de directorio, asi que no se repite
     * aqui - y se le pide directamente a el, no por spi_flash_reserva(),
     * porque el cerrojo del borrador lo tiene ya cogido quien nos llama.
     */
    if (!dir_find_entry(name8, ext3, &dir_off, &primero, &tam)) {
        for (pide = bloques; ; pide = pide / 2UL) {
            if (reserva_interno(name8, ext3, pide * FLASH_SECTOR_SIZE,
                                addr, porque)) {
                if (dados) { *dados = pide; }
                return 1U;
            }
            /* Si no cabe se prueba con menos; si falla por cualquier otra
             * cosa -directorio lleno, geometria rara- probar con menos no
             * va a arreglarlo. */
            if (porque == 0 || *porque != SPI_ANADE_SIN_SITIO) { return 0U; }
            if (pide <= 1UL) { return 0U; }
        }
    }

    /*
     * Ya existe: se le pega un tramo detras. El tamano tiene que ser un
     * numero entero de bloques, que es como lo dejamos siempre nosotros:
     * si no lo es, lo ha tocado otro y aqui no se adivina.
     */
    if (tam == 0UL || (tam % FLASH_SECTOR_SIZE) != 0UL) {
        if (porque) { *porque = SPI_ANADE_RARO; }
        return 0U;
    }
    if (primero < 2U || primero >= (2U + DATA_CLUSTER_COUNT)) {
        if (porque) { *porque = SPI_ANADE_CADENA; }
        return 0U;
    }
    if (((tam / FLASH_SECTOR_SIZE) + bloques) > AMPLIA_TOPE_BLOQUES) {
        if (porque) { *porque = SPI_ANADE_TOPE; }
        return 0U;
    }
    /* La cadena y el tamano tienen que contar lo mismo. Si no, algo se
     * quedo a medias y alargar encima seria empeorarlo. */
    if (!cadena_ultimo_interno(primero, &ultimo, &cuantos, 0) ||
        cuantos != (tam / CLUSTER_BYTES)) {
        if (porque) { *porque = SPI_ANADE_CADENA; }
        return 0U;
    }

    spi_flash_read(FAT1_OFF, fat, FAT_UTIL);
    for (pide = bloques; ; pide = pide / 2UL) {
        sitio_mira(fat, pide, 0, 0, &ini, &hallado);
        if (hallado) { break; }
        if (pide <= 1UL) {
            if (porque) { *porque = SPI_ANADE_SIN_SITIO; }
            return 0U;
        }
    }

    /*
     * Primero la FAT y luego el tamano, NO al reves. Si se va la corriente
     * en medio, con este orden queda una cola encadenada que la entrada de
     * directorio no reclama -unos kilobytes que nadie usa hasta que el PC
     * pase un chkdsk-; al reves quedaria un fichero diciendo que tiene
     * datos en clusters que la FAT da por libres, y eso si es corrupcion.
     */
    nuevos = pide * CLUSTERS_PER_BLOCK;
    for (i = 0UL; i < nuevos; i++) {
        uint32_t c = ini + i;
        uint16_t v = ((i + 1UL) < nuevos) ? (uint16_t)(c + 1UL) : 0x0FFFU;
        fat12_pack_entry(fat, c + (c / 2U), c, v);
    }
    /* y el que era el ultimo deja de decir "fin" */
    fat12_pack_entry(fat, ultimo + (ultimo / 2U), ultimo, (uint16_t)ini);
    fat_vuelca(FAT1_OFF, fat);
    fat_vuelca(FAT2_OFF, fat);

    {
        uint32_t nuevo = tam + (pide * FLASH_SECTOR_SIZE);

        tam4[0] = (uint8_t)(nuevo & 0xFFU);
        tam4[1] = (uint8_t)((nuevo >> 8) & 0xFFU);
        tam4[2] = (uint8_t)((nuevo >> 16) & 0xFFU);
        tam4[3] = (uint8_t)((nuevo >> 24) & 0xFFU);
        escribe_datos_fichero(RAIZ_OFF + dir_off + 28U, tam4, 4U);
    }

    if (addr)  { *addr = SECTOR_DE_CLUSTER(ini) * ROOT_DIR_SECTOR_BYTES; }
    if (dados) { *dados = pide; }
    return 1U;
}
#undef fat

uint8_t spi_flash_amplia(const char name8[8], const char ext3[3],
                         uint32_t bloques, uint32_t *addr, uint32_t *dados,
                         spi_anade_r_t *porque)
{
    uint8_t r;

    if (!borrador_coge(BORRADOR_FAT)) {
        if (porque) { *porque = SPI_ANADE_GEOMETRIA; }
        return 0U;
    }
    r = amplia_interno(name8, ext3, bloques, addr, dados, porque);
    borrador_suelta(BORRADOR_FAT);
    return r;
}

/*
 * RECORTAR UN FICHERO QUE NO ES SEGUIDO - 20/10/2026
 *
 * spi_flash_recorta() libera "del cluster `primero` + n en adelante": da
 * por hecho que la cadena es CONSECUTIVA, que es lo que vale para la
 * captura de pantalla -nace de una reserva de una pieza-. Un fichero
 * hecho a tramos no lo es: el segundo tramo cae donde haya hueco.
 *
 * Llamar a aquella con uno de estos liberaria los clusters que van
 * DETRAS del primer tramo, que son de otro fichero. O sea, el mismo
 * tipo de fallo que se llevo por delante el CONFIG.CSV del usuario.
 *
 * Asi que esta sigue la cadena eslabon a eslabon. Vale para los dos
 * casos; la de siempre se queda donde esta porque es el camino que ya
 * esta probado para las capturas y no hay razon para moverlo.
 */
#define fat s_fat
static uint8_t recorta_cadena_interno(const char name8[8], const char ext3[3],
                                      uint32_t bytes)
{
    uint8_t  tam4[4];
    uint32_t dir_off = 0UL, viejo = 0UL;
    uint16_t primero = 0U;
    uint32_t bloques, quedan, i, c, n;
    uint16_t sig;

    if (!geo_lee()) { return 0U; }
    if (!dir_find_entry(name8, ext3, &dir_off, &primero, &viejo)) { return 0U; }
    if (primero < 2U || primero >= (2U + DATA_CLUSTER_COUNT)) { return 0U; }

    bloques = (bytes + FLASH_SECTOR_SIZE - 1UL) / FLASH_SECTOR_SIZE;
    if (bloques == 0UL) { bloques = 1UL; }
    quedan = bloques * CLUSTERS_PER_BLOCK;
    if (quedan >= ((viejo + CLUSTER_BYTES - 1UL) / CLUSTER_BYTES)) {
        return 1U;    /* no sobra nada */
    }

    spi_flash_read(FAT1_OFF, fat, FAT_UTIL);

    /* Hasta el ultimo que se queda, siguiendo la cadena. */
    c = primero;
    for (i = 1UL; i < quedan; i++) {
        sig = fat12_entry(fat, c);
        if (sig < 2U || sig >= (2U + DATA_CLUSTER_COUNT)) {
            return 0U;   /* la cadena es mas corta de lo que dice la entrada */
        }
        c = sig;
    }

    sig = fat12_entry(fat, c);
    fat12_pack_entry(fat, c + (c / 2U), c, 0x0FFFU);

    /* Y de ahi al final, libres. El tope de vueltas es el numero de
     * clusters del volumen: una cadena con un bucle no deja esto girando. */
    n = 0UL;
    while (sig >= 2U && sig < (2U + DATA_CLUSTER_COUNT) && n < DATA_CLUSTER_COUNT) {
        uint16_t prox = fat12_entry(fat, sig);
        fat12_pack_entry(fat, (uint32_t)sig + ((uint32_t)sig / 2U), sig, 0x000U);
        sig = prox;
        n++;
    }
    fat_vuelca(FAT1_OFF, fat);
    fat_vuelca(FAT2_OFF, fat);

    /* El tamano al final, por la misma razon que en amplia_interno(). */
    bytes = bloques * FLASH_SECTOR_SIZE;
    tam4[0] = (uint8_t)(bytes & 0xFFU);
    tam4[1] = (uint8_t)((bytes >> 8) & 0xFFU);
    tam4[2] = (uint8_t)((bytes >> 16) & 0xFFU);
    tam4[3] = (uint8_t)((bytes >> 24) & 0xFFU);
    escribe_datos_fichero(RAIZ_OFF + dir_off + 28U, tam4, 4U);
    return 1U;
}
#undef fat

uint8_t spi_flash_recorta_cadena(const char name8[8], const char ext3[3],
                                 uint32_t bytes)
{
    uint8_t r;

    if (!borrador_coge(BORRADOR_FAT)) { return 0U; }
    r = recorta_cadena_interno(name8, ext3, bytes);
    borrador_suelta(BORRADOR_FAT);
    return r;
}


/*
 * --- LOS BLOQUES DE UN FICHERO, EN ORDEN - 20/10/2026 ----------------
 *
 * Ver la cabecera en spi_flash.h. Lo unico que merece comentario aqui es
 * por que cada paso lee la FAT DEL CHIP en vez de leerla entera una vez a
 * s_fat[]: porque s_fat[] es el borrador comun, y este recorrido esta
 * abierto mientras alguien escribe bloques entre paso y paso. Tener el
 * borrador cogido catorce segundos dejaria sin FAT a todo lo demas -el
 * disco USB, el guardado de CONFIG.CSV- durante todo ese rato.
 *
 * Y LA COMPROBACION QUE NO ES PARANOIA: dentro de un bloque de 4 kB, los
 * CLUSTERS_PER_BLOCK clusters tienen que ir seguidos. Los reserva asi el
 * propio asignador, que trabaja por bloques enteros. Si alguna vez no lo
 * estan, la FAT esta corrupta o la escribio otro, y seguir adelante seria
 * escribir 4 kB encima de los datos de otro fichero: justo la familia de
 * averia que se llevo por delante un CONFIG.CSV. Asi que se para.
 */
uint8_t spi_flash_bloques_abre(const char name8[8], const char ext3[3],
                               spi_bloques_t *it)
{
    uint32_t bytes = 0UL;
    uint16_t c0 = 0U;

    if (!it) { return 0U; }
    it->cl = 0UL; it->quedan = 0UL; it->vale = 0U;

    if (!fichero_busca_cadena(name8, ext3, &bytes, &c0)) { return 0U; }
    if (bytes == 0UL || (bytes % FLASH_SECTOR_SIZE) != 0UL) { return 0U; }
    if (c0 < 2U || (uint32_t)c0 >= (2UL + DATA_CLUSTER_COUNT)) { return 0U; }
    if (CLUSTERS_PER_BLOCK == 0UL) { return 0U; }

    it->cl     = (uint32_t)c0;
    it->quedan = bytes / FLASH_SECTOR_SIZE;
    it->vale   = 1U;
    return 1U;
}

uint8_t spi_flash_bloques_sig(spi_bloques_t *it, uint32_t *addr)
{
    uint32_t i, c, dir;

    if (!it || !it->vale || it->quedan == 0UL) { return 0U; }

    c = it->cl;
    if (c < 2U || c >= (2UL + DATA_CLUSTER_COUNT)) { it->vale = 0U; return 0U; }

    /*
     * La direccion se calcula ahora y se entrega AL FINAL - 21/10/2026.
     *
     * Antes se escribia en *addr aqui arriba y las ramas de abajo podian
     * devolver 0 despues, dejando al que llama con una direccion puesta y
     * un "no". Hoy ningun llamante la usa tras un cero, pero eso es suerte:
     * la regla de este fichero es que un cero no toca nada de lo que le
     * den, igual que fichero_busca_cadena().
     */
    dir = SECTOR_DE_CLUSTER(c) * ROOT_DIR_SECTOR_BYTES;

    /* Avanzar los CLUSTERS_PER_BLOCK que forman este bloque, exigiendo que
     * vayan seguidos. El salto de verdad -el que cambia de tramo- cae en
     * el ultimo, y ese si puede ir a donde sea. */
    for (i = 0UL; i < CLUSTERS_PER_BLOCK; i++) {
        uint16_t sig = fat12_del_chip((uint16_t)c);

        if (sig >= 0x0FF8U) {               /* fin de cadena */
            if ((i + 1UL) < CLUSTERS_PER_BLOCK) { it->vale = 0U; return 0U; }
            it->quedan--;
            if (it->quedan != 0UL) { it->vale = 0U; return 0U; }
            it->cl = 0UL;
            if (addr) { *addr = dir; }
            return 1U;
        }
        if (sig < 2U || (uint32_t)sig >= (2UL + DATA_CLUSTER_COUNT)) {
            it->vale = 0U; return 0U;
        }
        if ((i + 1UL) < CLUSTERS_PER_BLOCK && (uint32_t)sig != (c + 1UL)) {
            it->vale = 0U; return 0U;       /* bloque partido: no es nuestro */
        }
        c = (uint32_t)sig;
    }

    it->cl = c;
    it->quedan--;
    if (addr) { *addr = dir; }
    return 1U;
}

uint32_t spi_flash_bloques_n(const char name8[8], const char ext3[3])
{
    uint32_t bytes = 0UL;

    if (!spi_flash_fichero_tam(name8, ext3, &bytes)) { return 0UL; }
    return bytes / FLASH_SECTOR_SIZE;
}

/*
 * ======================================================================
 * LISTAR LOS .BIN DE LA CARPETA "Mod" - 09/12/2026
 * ======================================================================
 *
 * Hasta aqui este fichero solo sabia mirar el DIRECTORIO RAIZ. Esto baja
 * un nivel, que es lo unico que faltaba: una carpeta de FAT12 no es nada
 * especial, son las mismas entradas de 32 bytes pero guardadas en el area
 * de datos, encadenadas por la FAT como un fichero cualquiera. O sea que
 * recorrerla es recorrer una cadena de clusters -lo que ya hacen
 * spi_flash_read_file_by_name() y vol_lee_fichero()- y leer cada cluster
 * como si fuera un trozo de raiz.
 *
 * NO SE DUPLICA NADA: los LBA salen de la misma geometria leida, el salto
 * de cluster lo da fat12_del_chip() -dos bytes del chip, sin borrador de
 * 4 kB de por medio- y la direccion de un cluster sale del mismo
 * SECTOR_DE_CLUSTER() de siempre.
 *
 * SIN UN BYTE ESTATICO. El sector de 512 vive en la pila, igual que en
 * spi_flash_dir_max_indice_n() y compañia, y la lista la pone quien llama.
 *
 * LAS DOS COTAS, que son lo que hace que esto no se cuelgue:
 *
 *   - la de la CADENA: un cluster vale si esta entre 2 y el ultimo que el
 *     volumen tiene (2 + DATA_CLUSTER_COUNT), y ademas por debajo de
 *     0xFF8, que es el fin de cadena del formato. Es la misma cota que
 *     read_file_by_name_interno() explica largo y tendido;
 *   - la de las VUELTAS: una FAT escrita a medias -o un disco que ya no es
 *     el que se formateo- puede tener una cadena que se muerde la cola, y
 *     entonces las dos cotas de arriba se cumplen SIEMPRE y el bucle no
 *     sale nunca. Por eso se cuentan las vueltas y se para.
 */

/*
 * EL TOPE DE CLUSTERS DE LA CARPETA.
 *
 * 64 clusters de carpeta son, con los clusters de 512 bytes de la radio,
 * 1.024 entradas de directorio; con los de 4 kB, 8.192. Como de ahi solo
 * se sacan SPI_MOD_TOPE ficheros -ocho-, pasar de 64 vueltas no es una
 * carpeta grande: es una cadena que no acaba. Se corta y se devuelve lo
 * que se llevara.
 */
#define MOD_CLUSTERS_TOPE  64UL

/* El nombre 8.3 de la carpeta, tal como esta en el disco: ocho de nombre
 * y tres de extension, rellenos de espacios. */
static const char s_mod_83[11] = { 'M','O','D',' ',' ',' ',' ',' ',' ',' ',' ' };

/* 1 si `c` es un cluster que este volumen tiene de verdad y no un fin de
 * cadena. Las tres condiciones, en un sitio, porque se piden en tres. */
static uint8_t mod_cluster_vale(uint32_t c)
{
    return (uint8_t)((c >= 2UL) && (c < 0x0FF8UL)
                     && (c < (2UL + DATA_CLUSTER_COUNT)));
}

/*
 * El primer cluster de la carpeta "MOD" de la raiz. 0 si no esta.
 *
 * Mira la raiz ENTERA, no su primer sector: ver ROOT_DIR_SECTORS. Y exige
 * el bit de carpeta (0x10), porque un fichero llamado MOD sin extension es
 * legal y no es lo que se busca.
 */
static uint16_t mod_carpeta_busca(void)
{
    uint8_t  sector[ROOT_DIR_SECTOR_BYTES];
    uint32_t i, sec;
    uint32_t nsec = ROOT_DIR_SECTORS;

    for (sec = 0UL; sec < nsec; sec++) {
        spi_flash_read((ROOT_DIR_LBA + sec) * ROOT_DIR_SECTOR_BYTES,
                       sector, sizeof sector);
        for (i = 0UL; i < (sizeof(sector) / 32U); i++) {
            const uint8_t *e = &sector[i * 32U];
            uint8_t j, ok = 1U;

            if (e[0] == 0x00U) { return 0U; }            /* fin del directorio */
            if (e[0] == 0xE5U || e[0] == 0xFFU) { continue; }   /* borrada */
            if ((e[11] & 0x0FU) == 0x0FU) { continue; }  /* trozo de nombre largo */
            if ((e[11] & 0x08U) != 0U) { continue; }     /* etiqueta de volumen */
            if ((e[11] & 0x10U) == 0U) { continue; }     /* no es carpeta */
            for (j = 0U; j < 11U; j++) {
                if (e[j] != (uint8_t)s_mod_83[j]) { ok = 0U; break; }
            }
            if (!ok) { continue; }
            return (uint16_t)(e[26] | ((uint16_t)e[27] << 8));
        }
    }
    return 0U;
}

/*
 * Una entrada de 32 bytes, ¿es un fichero .BIN que haya que listar?
 *
 * Devuelve 1 si si, 0 si hay que saltarsela. El fin de directorio lo mira
 * el que llama, porque ahi no se salta: se para.
 */
static uint8_t mod_entrada_vale(const uint8_t *e)
{
    if (e[0] == 0xE5U || e[0] == 0xFFU) { return 0U; }  /* borrada */
    /* El nombre largo PRIMERO, antes que ningun otro atributo: 0x0F son
     * los cuatro bits de abajo puestos a la vez, asi que una entrada de
     * esas tambien parece de solo lectura, oculta, de sistema y etiqueta.
     * Mirarla por cualquiera de esos cuatro antes que por el 0x0F es como
     * se cuelan a la pantalla los trozos de UTF-16. */
    if ((e[11] & 0x0FU) == 0x0FU) { return 0U; }
    if ((e[11] & 0x08U) != 0U) { return 0U; }           /* etiqueta de volumen */
    if ((e[11] & 0x10U) != 0U) { return 0U; }           /* carpeta: ahi caen . y .. */
    /* Y "." y ".." tambien por el nombre. El bit de arriba ya los deja
     * fuera, pero un disco que viene de quien sea puede traerlos sin el, y
     * un renglon que ponga un punto no lo entiende nadie. */
    if (e[0] == (uint8_t)'.') { return 0U; }
    /* La extension, que es de lo que va todo esto. En mayusculas, que es
     * como el 8.3 guarda los nombres en el disco. */
    if (e[8] != (uint8_t)'B' || e[9] != (uint8_t)'I' || e[10] != (uint8_t)'N') {
        return 0U;
    }
    return 1U;
}

uint8_t spi_flash_mod_lista(spi_mod_t *lista, uint8_t tope,
                            uint8_t *hay_carpeta)
{
    uint8_t  sector[ROOT_DIR_SECTOR_BYTES];
    uint32_t cl, vueltas = 0UL;
    uint8_t  n = 0U;

    if (hay_carpeta) { *hay_carpeta = 0U; }
    if (lista == (spi_mod_t *)0 || tope == 0U) { return 0U; }
    /* `lectura` y no la otra: esto solo lee, y un volumen que el driver no
     * sabe ESCRIBIR se lee igual de bien. Ver spi_flash_spc(). */
    if (!spi_flash_geometria_lectura((uint32_t *)0, (uint32_t *)0,
                                     (uint32_t *)0, (uint32_t *)0)) {
        return 0U;
    }

    cl = (uint32_t)mod_carpeta_busca();
    if (cl == 0UL) { return 0U; }      /* no hay carpeta Mod */
    if (hay_carpeta) { *hay_carpeta = 1U; }

    while (mod_cluster_vale(cl) && (vueltas < MOD_CLUSTERS_TOPE)) {
        uint32_t base = SECTOR_DE_CLUSTER(cl);
        uint8_t  s;

        for (s = 0U; s < geo()->spc; s++) {
            uint32_t i;

            spi_flash_read((base + (uint32_t)s) * ROOT_DIR_SECTOR_BYTES,
                           sector, sizeof sector);
            for (i = 0UL; i < (sizeof(sector) / 32U); i++) {
                const uint8_t *e = &sector[i * 32U];
                uint8_t j;

                if (e[0] == 0x00U) { return n; }   /* fin del directorio */
                if (!mod_entrada_vale(e)) { continue; }

                for (j = 0U; j < 11U; j++) { lista[n].nombre[j] = (char)e[j]; }
                lista[n].nombre[11] = '\0';
                lista[n].cluster = (uint16_t)(e[26] | ((uint16_t)e[27] << 8));
                lista[n].tam = (uint32_t)e[28] | ((uint32_t)e[29] << 8)
                             | ((uint32_t)e[30] << 16) | ((uint32_t)e[31] << 24);
                n++;
                if (n >= tope) { return n; }       /* el tope, sin desbordar */
            }
        }
        vueltas++;
        cl = (uint32_t)fat12_del_chip((uint16_t)cl);
    }
    return n;
}

uint32_t spi_flash_mod_lee(uint16_t primero, uint32_t tam,
                           uint8_t *buf, uint32_t buf_max)
{
    uint32_t cl = (uint32_t)primero;
    uint32_t restan, hechos = 0UL, vueltas = 0UL;

    if (buf == (uint8_t *)0 || buf_max == 0UL || tam == 0UL) { return 0UL; }
    if (!spi_flash_geometria_lectura((uint32_t *)0, (uint32_t *)0,
                                     (uint32_t *)0, (uint32_t *)0)) {
        return 0UL;
    }

    /* Lo que de verdad se va a leer: lo que mida el fichero, recortado a
     * lo que quepa. Asi un .BIN mas grande que el buffer deja el buffer
     * lleno en vez de pisar lo que haya detras. */
    restan = (tam < buf_max) ? tam : buf_max;

    /*
     * La cota de vueltas aqui es 2 + DATA_CLUSTER_COUNT, que es el numero
     * de clusters que el volumen TIENE: ninguna cadena sana visita mas, y
     * una que se muerde la cola se corta ahi. `restan` ya baja en cada
     * vuelta y por si solo acabaria el bucle, pero depende de que
     * CLUSTER_BYTES no sea cero, y eso lo decide el sector de arranque que
     * escribio otro. Dos cotas independientes cuestan tres instrucciones.
     */
    while ((restan > 0UL) && mod_cluster_vale(cl)
           && (vueltas < (2UL + DATA_CLUSTER_COUNT))) {
        uint32_t trozo = (restan < CLUSTER_BYTES) ? restan : CLUSTER_BYTES;

        spi_flash_read(SECTOR_DE_CLUSTER(cl) * ROOT_DIR_SECTOR_BYTES,
                       buf + hechos, trozo);
        hechos += trozo;
        restan -= trozo;
        vueltas++;
        cl = (uint32_t)fat12_del_chip((uint16_t)cl);
    }
    return hechos;
}
