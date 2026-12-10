/*
 * LOS .BIN DE LA CARPETA "Mod", QUE ES BAJAR UN NIVEL - 09/12/2026.
 *
 * POR QUE EXISTE.
 *
 * Todo lo que User/spi_flash.c sabia leer vivia en el DIRECTORIO RAIZ. Un
 * modulo que se copia desde el PC conviene que vaya en su propia carpeta,
 * y una carpeta de FAT12 no esta en la raiz: esta en el area de datos,
 * encadenada por la FAT como un fichero cualquiera. O sea que listarla es
 * recorrer una cadena de clusters leyendo entradas de 32 bytes, que es
 * justo donde se cuelga un bucle mal acotado y donde se cuela a la
 * pantalla lo que no es un fichero.
 *
 * LO QUE SE MIDE, y cada cosa por un motivo distinto:
 *
 *   1. una carpeta con varios .BIN se lista ENTERA y EN ORDEN;
 *   2. un .BIN que ocupa VARIOS clusters, y ademas NO seguidos, se lee
 *      entero y byte a byte igual que como se escribio;
 *   3. que no haya carpeta Mod y que la haya VACIA son dos respuestas
 *      distintas, no el mismo cero;
 *   4. los ficheros que no son .BIN no salen;
 *   5. ni las entradas borradas, ni "." y "..", ni la etiqueta de
 *      volumen, NI LOS TROZOS DE NOMBRE LARGO -que son el caso malo:
 *      llevan texto UTF-16 en los huecos de una entrada, asi que listar
 *      uno saca basura y un tamaño inventado-, y ademas la entrada BUENA
 *      que va detras de ellos se sigue encontrando.
 *      LO QUE ESTO NO PUEDE SEPARAR: un trozo de nombre largo lleva el
 *      atributo 0x0F, que tiene DENTRO el bit 0x08 de la etiqueta de
 *      volumen, asi que quitar del driver la comprobacion del 0x0F y
 *      dejar la del 0x08 da el mismo resultado y este banco no lo nota.
 *      Al reves si: quitar la del 0x08 saca la etiqueta a la lista y
 *      entonces falla. Las dos estan en el driver a proposito, porque la
 *      del 0x0F es la que dice QUE es esa entrada;
 *   6. mas ficheros que el tope no desbordan la lista de quien llama;
 *   7. y una cadena ROTA o CIRCULAR no cuelga el bucle. El de la carpeta
 *      se corta por el tope de vueltas y el de leer por los bytes que
 *      quedan; aqui se comprueban los dos, y con un reloj encima por si
 *      alguno dejara de cortarse.
 *
 * COMO. Debajo hay un W25Q16 simulado A NIVEL DE PIN (sim/w25q_sim.c), asi
 * que el User/spi_flash.c que corre aqui es el del firmware sin una linea
 * cambiada, bit-banging incluido. El volumen de partida sale de mkfs.fat
 * (out/fat12_vacio.img) y las entradas de directorio, las cadenas de la
 * FAT y los datos se escriben a mano en la memoria del chip: ni mkfs ni
 * mcopy saben dejar una cadena circular ni un nombre largo huerfano, que
 * es la mitad de lo que hay que probar.
 */
#include "spi_flash.h"
#include "w25q_sim.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#define VOLUMEN  (1024U * 1024U)
#define CHIP     (2U * 1024U * 1024U)

static int malos;
static const char *s_img;

/* --- la distribucion del volumen, leida del sector de arranque --------- */
static uint32_t bps(void)    { return (uint32_t)(g_chip[11] | (g_chip[12] << 8)); }
static uint32_t spc(void)    { return (uint32_t)g_chip[13]; }
static uint32_t rsvd(void)   { return (uint32_t)(g_chip[14] | (g_chip[15] << 8)); }
static uint32_t nfat(void)   { return (uint32_t)g_chip[16]; }
static uint32_t rde(void)    { return (uint32_t)(g_chip[17] | (g_chip[18] << 8)); }
static uint32_t fatsz(void)  { return (uint32_t)(g_chip[22] | (g_chip[23] << 8)); }
static uint32_t fat1_off(void)  { return rsvd() * bps(); }
static uint32_t raiz_off(void)  { return fat1_off() + nfat() * fatsz() * bps(); }
static uint32_t datos_off(void) { return raiz_off() + rde() * 32U; }
static uint32_t cl_off(uint32_t c) { return datos_off() + (c - 2U) * spc() * bps(); }
static uint32_t cl_bytes(void)  { return spc() * bps(); }

/* La entrada `i` de la raiz. */
static uint8_t *raiz_ent(uint32_t i) { return &g_chip[raiz_off() + i * 32U]; }
/* La entrada `i` del cluster `c`, mirandolo como un trozo de directorio. */
static uint8_t *dir_ent(uint32_t c, uint32_t i) { return &g_chip[cl_off(c) + i * 32U]; }

/* Una entrada de la FAT, en LAS DOS COPIAS, que es como la deja un PC. */
static void fat_pon(uint32_t c, uint16_t v)
{
    uint32_t copia;

    for (copia = 0U; copia < nfat(); copia++) {
        uint8_t *f = &g_chip[fat1_off() + copia * fatsz() * bps()];
        uint32_t o = c + (c / 2U);

        if (c & 1U) {
            f[o]      = (uint8_t)((f[o] & 0x0FU) | ((v & 0x0FU) << 4));
            f[o + 1U] = (uint8_t)((v >> 4) & 0xFFU);
        } else {
            f[o]      = (uint8_t)(v & 0xFFU);
            f[o + 1U] = (uint8_t)((f[o + 1U] & 0xF0U) | ((v >> 8) & 0x0FU));
        }
    }
}

/* Una entrada de directorio normal: nombre 8.3 de ONCE bytes, atributo,
 * primer cluster y tamaño. */
static void ent_pon(uint8_t *e, const char *n83, uint8_t attr,
                    uint32_t cl, uint32_t tam)
{
    int j;

    memset(e, 0, 32);
    for (j = 0; j < 11; j++) { e[j] = (uint8_t)n83[j]; }
    e[11] = attr;
    e[26] = (uint8_t)(cl & 0xFFU);
    e[27] = (uint8_t)((cl >> 8) & 0xFFU);
    e[28] = (uint8_t)(tam & 0xFFU);
    e[29] = (uint8_t)((tam >> 8) & 0xFFU);
    e[30] = (uint8_t)((tam >> 16) & 0xFFU);
    e[31] = (uint8_t)((tam >> 24) & 0xFFU);
}

/*
 * UN TROZO DE NOMBRE LARGO, hecho para que duela.
 *
 * Atributo 0x0F, que es lo unico que lo distingue. Lo demas de la entrada
 * son caracteres UTF-16 del nombre largo metidos en los huecos: los bytes
 * 8, 9 y 10, que en una entrada normal son la EXTENSION, aqui se ponen a
 * 'B', 'I', 'N' a proposito, y los cuatro del tamaño a un numero absurdo.
 * Un recorrido que mire la extension antes que el atributo lo listara como
 * si fuera un fichero, con el nombre y el tamaño que salgan.
 */
static void lfn_pon(uint8_t *e, uint8_t secuencia)
{
    int j;

    memset(e, 0, 32);
    e[0] = secuencia;
    for (j = 1; j < 11; j++) { e[j] = (uint8_t)('a' + j); }
    e[8] = (uint8_t)'B'; e[9] = (uint8_t)'I'; e[10] = (uint8_t)'N';
    e[11] = 0x0FU;              /* el atributo de nombre largo */
    e[26] = 0U; e[27] = 0U;     /* en un nombre largo el cluster es cero */
    e[28] = 0xDEU; e[29] = 0xADU; e[30] = 0xBEU; e[31] = 0xEFU;
}

/* Deja el chip con el volumen de mkfs y nada mas: raiz vacia, FAT limpia,
 * area de datos a ceros. Despues cada caso pone lo suyo. */
static void monta(void)
{
    FILE *f;

    w25q_reset();
    memset(g_chip, 0xFF, CHIP);
    f = fopen(s_img, "rb");
    if (!f) { printf("  no encuentro %s\n", s_img); exit(2); }
    if (fread(g_chip, 1U, VOLUMEN, f) != VOLUMEN) {
        printf("  %s no mide 1 MB\n", s_img); fclose(f); exit(2);
    }
    fclose(f);
    /* La raiz y los datos, a cero. La FAT se deja como la dejo mkfs -las
     * dos primeras entradas reservadas- y se limpia lo demas. */
    memset(&g_chip[raiz_off()], 0, rde() * 32U);
    memset(&g_chip[datos_off()], 0, VOLUMEN - datos_off());
    {
        uint32_t copia;
        for (copia = 0U; copia < nfat(); copia++) {
            memset(&g_chip[fat1_off() + copia * fatsz() * bps() + 3U], 0,
                   fatsz() * bps() - 3U);
        }
    }
}

/* Y el init DESPUES de dejar el volumen puesto: al reves, el driver lee un
 * chip que todavia no es el que el caso quiere probar. */
static void arranca(void)
{
    spi_flash_init();
    spi_flash_geo_olvida();
}

static void mal(const char *que)
{
    printf("      *** MAL: %s ***\n", que);
    malos++;
}

/* El nombre de una entrada listada, con el punto puesto, para imprimirlo. */
static void pinta(const spi_mod_t *m)
{
    char t[14];
    int i, n = 0;

    for (i = 0; i < 8; i++) { if (m->nombre[i] != ' ') { t[n++] = m->nombre[i]; } }
    t[n++] = '.';
    for (i = 8; i < 11; i++) { if (m->nombre[i] != ' ') { t[n++] = m->nombre[i]; } }
    t[n] = '\0';
    printf("      %-13s %7u bytes  cluster %u\n", t, m->tam, m->cluster);
}

/* Compara el nombre crudo de once bytes. */
static int es(const spi_mod_t *m, const char *n83)
{
    return memcmp(m->nombre, n83, 11) == 0 && m->nombre[11] == '\0';
}

/* ====================================================================== */

/* Carpeta Mod en el cluster `cl`, con "." y ".." puestos, y colgada de la
 * raiz en la entrada `i`. Devuelve el indice de la primera entrada libre
 * dentro de la carpeta. */
static uint32_t mod_crea(uint32_t cl, uint32_t i_raiz)
{
    ent_pon(raiz_ent(i_raiz), "MOD        ", 0x10U, cl, 0U);
    fat_pon(cl, 0x0FFFU);
    ent_pon(dir_ent(cl, 0U), ".          ", 0x10U, cl, 0U);
    ent_pon(dir_ent(cl, 1U), "..         ", 0x10U, 0U, 0U);
    return 2U;
}

/* Un fichero de `tam` bytes en la cadena de clusters que se le den, con un
 * patron reconocible dentro. */
static void fichero_pon(const uint32_t *cadena, uint32_t n, uint32_t tam)
{
    uint32_t hechos = 0U, k;

    for (k = 0U; k < n; k++) {
        uint32_t trozo = tam - hechos;
        uint32_t j;

        if (trozo > cl_bytes()) { trozo = cl_bytes(); }
        for (j = 0U; j < trozo; j++) {
            g_chip[cl_off(cadena[k]) + j] = (uint8_t)(((hechos + j) * 7U + 3U) & 0xFFU);
        }
        hechos += trozo;
        fat_pon(cadena[k], (uint16_t)((k + 1U < n) ? cadena[k + 1U] : 0x0FFFU));
    }
}

/* ---------------------------------------------------------------------- */

static void caso_varios(void)
{
    spi_mod_t lista[SPI_MOD_TOPE];
    uint8_t hay = 9U, n, i;
    uint32_t e;

    printf("  1. una carpeta Mod con varios .BIN, enteros y en orden\n");
    monta();
    /* Algo en la raiz ANTES de la carpeta, para que no la encuentre por
     * estar la primera: un fichero y una etiqueta de volumen. */
    ent_pon(raiz_ent(0U), "DEEPSDR    ", 0x08U, 0U, 0U);
    ent_pon(raiz_ent(1U), "OTRO    TXT", 0x20U, 0U, 10U);
    e = mod_crea(2U, 2U);
    ent_pon(dir_ent(2U, e + 0U), "UNO     BIN", 0x20U, 10U, 100U);
    ent_pon(dir_ent(2U, e + 1U), "DOS     BIN", 0x20U, 11U, 2000U);
    ent_pon(dir_ent(2U, e + 2U), "TRES    BIN", 0x20U, 12U, 7U);
    arranca();

    n = spi_flash_mod_lista(lista, SPI_MOD_TOPE, &hay);
    printf("    carpeta %s, %u ficheros\n", hay ? "SI" : "no", n);
    for (i = 0U; i < n; i++) { pinta(&lista[i]); }
    if (!hay) { mal("la carpeta esta y dice que no"); }
    if (n != 3U) { mal("tenian que salir 3"); return; }
    if (!es(&lista[0], "UNO     BIN")) { mal("el primero no es UNO.BIN"); }
    if (!es(&lista[1], "DOS     BIN")) { mal("el segundo no es DOS.BIN"); }
    if (!es(&lista[2], "TRES    BIN")) { mal("el tercero no es TRES.BIN"); }
    if (lista[1].tam != 2000U) { mal("el tamaño de DOS.BIN no es el de la entrada"); }
    if (lista[1].cluster != 11U) { mal("el primer cluster de DOS.BIN no es el suyo"); }
}

static void caso_multicluster(void)
{
    spi_mod_t lista[SPI_MOD_TOPE];
    static uint8_t buf[4096];
    static const uint32_t cadena[3] = { 20U, 25U, 21U };
    uint32_t tam = 1300U, leidos, j;
    uint8_t hay = 0U, n;

    printf("  2. un .BIN de varios clusters, y encima NO seguidos\n");
    monta();
    {
        uint32_t e = mod_crea(2U, 0U);
        fichero_pon(cadena, 3U, tam);
        ent_pon(dir_ent(2U, e), "GRANDE  BIN", 0x20U, cadena[0], tam);
    }
    arranca();

    n = spi_flash_mod_lista(lista, SPI_MOD_TOPE, &hay);
    if (n != 1U) { mal("tenia que salir 1 fichero"); return; }
    printf("    %u clusters de 512, cadena %u -> %u -> %u\n",
           3U, cadena[0], cadena[1], cadena[2]);

    leidos = spi_flash_mod_lee(lista[0].cluster, lista[0].tam, buf, sizeof buf);
    printf("    leidos %u de %u bytes\n", leidos, tam);
    if (leidos != tam) { mal("no se ha leido el fichero entero"); return; }
    for (j = 0U; j < tam; j++) {
        if (buf[j] != (uint8_t)((j * 7U + 3U) & 0xFFU)) {
            printf("      primer byte distinto en %u\n", j);
            mal("lo leido no es lo que se escribio");
            return;
        }
    }
    printf("    los %u bytes cuadran uno a uno\n", tam);

    /* Y con un buffer mas corto que el fichero: se llena y no se pasa. */
    memset(buf, 0xAAU, sizeof buf);
    leidos = spi_flash_mod_lee(lista[0].cluster, lista[0].tam, buf, 700U);
    if (leidos != 700U) { mal("con el buffer corto tenia que devolver 700"); }
    if (buf[700] != 0xAAU) { mal("se ha escrito por detras del buffer"); }
    for (j = 0U; j < 700U; j++) {
        if (buf[j] != (uint8_t)((j * 7U + 3U) & 0xFFU)) {
            mal("el trozo corto tampoco cuadra"); return;
        }
    }
    printf("    con buffer de 700 devuelve 700 y no pisa el byte 701\n");
}

static void caso_sin_carpeta(void)
{
    spi_mod_t lista[SPI_MOD_TOPE];
    uint8_t hay = 9U, n;

    printf("  3a. no hay carpeta Mod\n");
    monta();
    ent_pon(raiz_ent(0U), "OTRO    TXT", 0x20U, 0U, 10U);
    /* Y UN FICHERO que se llama MOD sin extension, que es legal y NO es la
     * carpeta: sin mirar el bit 0x10 se entraria a leer sus datos como si
     * fueran entradas de directorio. */
    ent_pon(raiz_ent(1U), "MOD        ", 0x20U, 30U, 512U);
    memset(&g_chip[cl_off(30U)], 0x5AU, 512U);
    fat_pon(30U, 0x0FFFU);
    arranca();

    n = spi_flash_mod_lista(lista, SPI_MOD_TOPE, &hay);
    printf("    carpeta %s, %u ficheros\n", hay ? "SI" : "no", n);
    if (hay) { mal("dice que hay carpeta y lo que hay es un fichero"); }
    if (n != 0U) { mal("no tenia que listar nada"); }
}

static void caso_vacia(void)
{
    spi_mod_t lista[SPI_MOD_TOPE];
    uint8_t hay = 0U, n;

    printf("  3b. la carpeta Mod esta, pero vacia\n");
    monta();
    (void)mod_crea(2U, 0U);
    arranca();

    n = spi_flash_mod_lista(lista, SPI_MOD_TOPE, &hay);
    printf("    carpeta %s, %u ficheros\n", hay ? "SI" : "no", n);
    if (!hay) { mal("la carpeta esta: hay que poder decirlo"); }
    if (n != 0U) { mal("no hay .BIN dentro, no tenia que listar nada"); }
}

static void caso_basura(void)
{
    spi_mod_t lista[SPI_MOD_TOPE];
    uint8_t hay = 0U, n, i;
    uint32_t e;

    printf("  4 y 5. lo que no es un .BIN no sale, y lo bueno de detras si\n");
    monta();
    e = mod_crea(2U, 0U);
    /* Lo que NO tiene que salir, uno de cada clase: */
    ent_pon(dir_ent(2U, e + 0U), "LEEME   TXT", 0x20U, 40U, 10U);  /* otra extension */
    ent_pon(dir_ent(2U, e + 1U), "FOTO    BMP", 0x20U, 41U, 10U);
    ent_pon(dir_ent(2U, e + 2U), "SINEXT     ", 0x20U, 42U, 10U);  /* sin extension */
    ent_pon(dir_ent(2U, e + 3U), "BORRADOBIN", 0x20U, 43U, 10U);
    dir_ent(2U, e + 3U)[10] = (uint8_t)'N';
    dir_ent(2U, e + 3U)[0]  = 0xE5U;                               /* borrada */
    ent_pon(dir_ent(2U, e + 4U), "VOLUMEN BIN", 0x08U, 0U, 10U);   /* etiqueta */
    ent_pon(dir_ent(2U, e + 5U), "SUBCARP BIN", 0x10U, 44U, 0U);   /* otra carpeta */
    ent_pon(dir_ent(2U, e + 6U), ".       BIN", 0x20U, 45U, 10U);  /* un punto suelto */
    lfn_pon(dir_ent(2U, e + 7U), 0x42U);                           /* nombre largo */
    lfn_pon(dir_ent(2U, e + 8U), 0x01U);
    /* Y DETRAS de todo eso, el fichero bueno al que el nombre largo
     * pertenece. Si el recorrido se rompe con los 0x0F, este no aparece. */
    ent_pon(dir_ent(2U, e + 9U), "BUENO   BIN", 0x20U, 46U, 1234U);
    arranca();

    n = spi_flash_mod_lista(lista, SPI_MOD_TOPE, &hay);
    printf("    carpeta %s, %u ficheros\n", hay ? "SI" : "no", n);
    for (i = 0U; i < n; i++) { pinta(&lista[i]); }
    if (n != 1U) { mal("solo tenia que salir BUENO.BIN"); return; }
    if (!es(&lista[0], "BUENO   BIN")) { mal("el que sale no es BUENO.BIN"); }
    if (lista[0].tam != 1234U) { mal("el tamaño no es el de BUENO.BIN"); }
}

static void caso_tope(void)
{
    spi_mod_t lista[SPI_MOD_TOPE + 2U];
    uint8_t hay = 0U, n, i;
    uint32_t e, k;

    printf("  6. mas ficheros que el tope: no se desborda la lista\n");
    monta();
    e = mod_crea(2U, 0U);
    for (k = 0U; k < 12U; k++) {
        char nom[12];

        memcpy(nom, "M00     BIN", 12);
        nom[1] = (char)('0' + (k / 10U));
        nom[2] = (char)('0' + (k % 10U));
        ent_pon(dir_ent(2U, e + k), nom, 0x20U, (uint32_t)(60U + k), 10U);
    }
    arranca();

    /* Las dos de mas, marcadas: si se escribe en ellas, se ve. */
    memset(&lista[SPI_MOD_TOPE], 0xA5U, 2U * sizeof(spi_mod_t));

    n = spi_flash_mod_lista(lista, SPI_MOD_TOPE, &hay);
    printf("    12 ficheros en la carpeta, tope %u, salen %u\n",
           (unsigned)SPI_MOD_TOPE, n);
    if (n != (uint8_t)SPI_MOD_TOPE) { mal("tenian que salir justo el tope"); }
    for (i = 0U; i < 2U * (uint8_t)sizeof(spi_mod_t); i++) {
        if (((uint8_t *)&lista[SPI_MOD_TOPE])[i] != 0xA5U) {
            mal("ha escrito por detras del tope"); break;
        }
    }
    /* Y que los que salen sean los PRIMEROS, no unos cualesquiera. */
    if (n == (uint8_t)SPI_MOD_TOPE
        && (!es(&lista[0], "M00     BIN")
            || !es(&lista[SPI_MOD_TOPE - 1U], "M07     BIN"))) {
        mal("los que salen no son los primeros de la carpeta");
    }
    printf("    las %u entradas de detras del tope siguen intactas\n", 2U);
}

static void caso_cadena_rota(void)
{
    spi_mod_t lista[SPI_MOD_TOPE];
    uint8_t hay = 0U, n;
    uint32_t e;

    printf("  7a. la cadena de la carpeta apunta fuera del volumen\n");
    monta();
    e = mod_crea(2U, 0U);
    ent_pon(dir_ent(2U, e), "UNO     BIN", 0x20U, 10U, 100U);
    /* Sin fin de directorio: el resto del cluster, entradas borradas, y la
     * cadena sigue a un cluster que este volumen no tiene. */
    {
        uint32_t i;
        for (i = e + 1U; i < (cl_bytes() / 32U); i++) {
            memset(dir_ent(2U, i), 0, 32);
            dir_ent(2U, i)[0] = 0xE5U;
        }
    }
    fat_pon(2U, 2500U);        /* el volumen tiene 2000 clusters */
    arranca();

    n = spi_flash_mod_lista(lista, SPI_MOD_TOPE, &hay);
    printf("    carpeta %s, %u ficheros (se corta donde se sale)\n",
           hay ? "SI" : "no", n);
    if (!hay) { mal("la carpeta esta"); }
    if (n != 1U) { mal("tenia que salir el que estaba antes de romperse"); }
}

static void caso_cadena_circular(void)
{
    spi_mod_t lista[SPI_MOD_TOPE];
    uint8_t hay = 0U, n;
    uint64_t bits;
    uint32_t i;

    printf("  7b. la cadena de la carpeta se muerde la cola\n");
    monta();
    ent_pon(raiz_ent(0U), "MOD        ", 0x10U, 50U, 0U);
    /* Dos clusters llenos de entradas borradas: ni un fin de directorio
     * que pare el recorrido, ni un fichero que llene el tope. Lo unico que
     * puede pararlo es el tope de vueltas. */
    for (i = 0U; i < (cl_bytes() / 32U); i++) {
        memset(dir_ent(50U, i), 0, 32); dir_ent(50U, i)[0] = 0xE5U;
        memset(dir_ent(51U, i), 0, 32); dir_ent(51U, i)[0] = 0xE5U;
    }
    fat_pon(50U, 51U);
    fat_pon(51U, 50U);
    arranca();

    bits = g_bits;
    n = spi_flash_mod_lista(lista, SPI_MOD_TOPE, &hay);
    bits = g_bits - bits;
    printf("    vuelve, con %u ficheros y %llu bits por el bus\n",
           n, (unsigned long long)bits);
    if (!hay) { mal("la carpeta esta, aunque su cadena no valga"); }
    if (n != 0U) { mal("ahi dentro no hay ni un .BIN"); }
    /*
     * Y QUE HAYA PARADO POR EL TOPE, no de milagro. El tope son 64
     * clusters; cada uno es un sector de 512 bytes mas la orden, o sea del
     * orden de 4.200 bits. Si el bucle fuera infinito esto no llegaria a
     * imprimirse, pero una cota por arriba tambien caza el caso de que
     * alguien suba el tope a lo bestia sin querer.
     */
    if (bits > 400000ULL) { mal("ha dado muchas mas vueltas que el tope"); }
    if (bits < 20000ULL)  { mal("no ha llegado a recorrer la cadena"); }
}

static void caso_lee_rota(void)
{
    static uint8_t buf[4096];
    uint32_t leidos;
    static const uint32_t cadena[2] = { 70U, 71U };

    printf("  7c. leer un .BIN con la cadena rota y con la cadena circular\n");
    monta();
    (void)mod_crea(2U, 0U);
    /* ROTA: el primer cluster esta, el siguiente es un cluster LIBRE. */
    memset(&g_chip[cl_off(70U)], 0x11U, cl_bytes());
    fat_pon(70U, 0U);
    /* CIRCULAR: 80 -> 81 -> 80, y un tamaño enorme en la entrada. */
    memset(&g_chip[cl_off(80U)], 0x22U, cl_bytes());
    memset(&g_chip[cl_off(81U)], 0x33U, cl_bytes());
    fat_pon(80U, 81U);
    fat_pon(81U, 80U);
    arranca();

    leidos = spi_flash_mod_lee((uint16_t)cadena[0], 1300U, buf, sizeof buf);
    printf("    rota:     %u bytes de los 1300 que decia la entrada\n", leidos);
    if (leidos != cl_bytes()) { mal("tenia que cortarse en el primer cluster"); }

    leidos = spi_flash_mod_lee(80U, 4000000UL, buf, 4096U);
    printf("    circular: %u bytes, que es el buffer entero\n", leidos);
    if (leidos != 4096U) { mal("tenia que llenar el buffer y parar"); }
    if (buf[0] != 0x22U || buf[cl_bytes()] != 0x33U) {
        mal("no ha seguido la cadena");
    }

    /* Y los cuatro caminos que no tienen que escribir nada. */
    if (spi_flash_mod_lee(0U, 100U, buf, sizeof buf) != 0U) {
        mal("el cluster 0 no es de nadie");
    }
    if (spi_flash_mod_lee(70U, 0U, buf, sizeof buf) != 0U) {
        mal("un fichero de cero bytes no da bytes");
    }
    if (spi_flash_mod_lee(70U, 100U, buf, 0U) != 0U) {
        mal("sin sitio no se lee");
    }
    if (spi_flash_mod_lee(70U, 100U, (uint8_t *)0, 100U) != 0U) {
        mal("sin buffer no se lee");
    }
}

int main(int argc, char **argv)
{
    s_img = (argc > 1) ? argv[1] : "out/fat12_vacio.img";

    /* Un reloj por encima de todo: si algun bucle dejara de cortarse, este
     * banco tiene que morir en diez segundos y no dejar la obra colgada. */
    alarm(10U);

    printf("LOS .BIN DE LA CARPETA Mod\n\n");

    caso_varios();
    caso_multicluster();
    caso_sin_carpeta();
    caso_vacia();
    caso_basura();
    caso_tope();
    caso_cadena_rota();
    caso_cadena_circular();
    caso_lee_rota();

    if (malos) {
        printf("\n  HAY FALLOS (%d)\n", malos);
        printf("  Ver la cabecera de este fichero y spi_flash_mod_lista()\n");
        printf("  en User/spi_flash.c.\n");
        return 1;
    }
    printf("\n  TODO CORRECTO\n");
    return 0;
}
