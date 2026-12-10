#ifndef IDIOMA_H
#define IDIOMA_H

#include <stdint.h>

/*
 * Idioma de la interfaz. Espanol por defecto, ingles como alternativa.
 *
 * POR QUE ASI Y NO CON UNA TABLA DE IDENTIFICADORES
 *
 * Lo normal en un programa grande es un enum de identificadores de texto y
 * dos tablas paralelas indexadas por el. Aqui no: son ~600 cadenas repartidas
 * por main.c, y con identificadores cada cadena se lee en un sitio y su
 * traduccion en otro. Al revisar el cambio no se ve si "Rapida" se ha
 * traducido bien; se ve un numero.
 *
 * Aqui las dos van JUNTAS, en el mismo sitio donde estaba la espanola:
 *
 *     case AJ_RFAGC: return tr("Activo", "On");
 *     { T("Calibrar tactil", "Touch calibration"), AJ_PAG_EQUIPO, AJ_CAL_TACTIL },
 *
 * Se revisa de un vistazo, no se puede olvidar una, y el compilador avisa si
 * a un T() le falta un miembro. Cuesta un puntero mas por cadena en flash
 * (~2,4 kB con las 600) y ni un byte de RAM.
 *
 * DONDE SE RESUELVE
 *
 * tr() es de tiempo de ejecucion: vale para lo que se decide al dibujar.
 * T() es un inicializador de tabla, para lo que es constante: la tabla
 * guarda los dos punteros y quien la lee indexa con idioma().
 *
 * NO SE TRADUCE
 *
 * Lo que no es interfaz sino dato o protocolo: prefijos de indicativo,
 * estaciones terrestres de HFDL, palabras de ALE, modos de SSTV, nombres de
 * emisora, y sobre todo las claves de CONFIG.CSV - traducirlas dejaria los
 * ajustes guardados del usuario sin leer.
 *
 * TAMPOCO cambia el formato de los numeros: la frecuencia se sigue viendo
 * 14.090,00 y los anchos 1,8 kHz en los dos idiomas. Decision del usuario el
 * 29/09/2026. El formateo esta escrito a mano byte a byte en una docena de
 * sitios de main.c y cambiarlo es otro trabajo, no este.
 */

/*
 * ======================================================================
 * UN BINARIO POR IDIOMA - 16/11/2026
 * ======================================================================
 *
 * Decision del dueño. La radio llevaba las dos cadenas de cada texto
 * dentro de la misma imagen y elegia en caliente, y eso costaba **16.600
 * bytes medidos** de los 491.520 que caben: con 216 libres, el 3,4% del
 * total estaba en un idioma que ese usuario no va a leer nunca.
 *
 * Con IDIOMA_UNICO_ES o IDIOMA_UNICO_EN:
 *
 *   - IDIOMA_N pasa a 1, asi que texto_t -que es const char *[IDIOMA_N]-
 *     deja de ser un par. Eso parte TAMBIEN las tablas grandes que no usan
 *     tr(): los paises del DXCC, las bandas, los nombres de ajustes, los
 *     temas. Son dos tercios de la ganancia.
 *   - IDIOMA_ES e IDIOMA_EN valen los dos 0. No es una chapuza: son el
 *     indice del unico idioma que hay, y asi los `label[IDIOMA_ES]` que
 *     hay sueltos por main.c siguen indexando dentro de la tabla sin
 *     tocarlos. Lo que SI cambia es que el UART deja de hablar siempre
 *     espanol: habla el idioma de la imagen.
 *   - tr() desaparece: no queda ni la llamada ni la cadena que no toca.
 *   - idioma() es una constante, asi que el compilador dobla los
 *     `nombre[idioma()]` a `nombre[0]` y no queda indexacion en marcha.
 *
 * Y el boton de Idioma se va de Ajustes, porque ya no hay nada que
 * alternar. Decision del dueño tambien: ese hueco vale mas para otra cosa.
 */
#if defined(IDIOMA_UNICO_ES) || defined(IDIOMA_UNICO_EN)
#define IDIOMA_UNICO 1
#define IDIOMA_ES 0U
#define IDIOMA_EN 0U
#define IDIOMA_N  1U
#else
#define IDIOMA_ES 0U
#define IDIOMA_EN 1U
#define IDIOMA_N  2U
#endif

/*
 * El tipo de un texto de tabla. Se declara en el struct como
 *
 *     texto_t nombre;
 *
 * que es un const char *nombre[IDIOMA_N], y se lee con nombre[idioma()].
 */
typedef const char *texto_t[IDIOMA_N];

/* Inicializador de un texto_t. El orden es el mismo que el de los dos
 * argumentos de tr(): espanol primero, siempre. */
#ifdef IDIOMA_UNICO_ES
#define T(es, en) { (es) }
#elif defined(IDIOMA_UNICO_EN)
#define T(es, en) { (en) }
#else
#define T(es, en) { (es), (en) }
#endif

/* Idioma actual, IDIOMA_ES o IDIOMA_EN. Nunca devuelve otra cosa. */
uint8_t idioma(void);

/* Pone el idioma. Un valor fuera de rango se queda en espanol: esto lo
 * llama tambien la carga de CONFIG.CSV, y un fichero editado a mano no
 * puede dejar la interfaz indexando fuera de las tablas. */
void idioma_pon(uint8_t v);

/* Alterna entre los dos y devuelve el que queda. Es lo que hace el boton. */
uint8_t idioma_alterna(void);

/* El texto que toca. Los dos punteros han de ser validos: si falta la
 * traduccion se escribe la misma cadena dos veces, a proposito y a la
 * vista, en vez de dejar un 0 que se vea como hueco en blanco. */
const char *tr(const char *es, const char *en);

/*
 * Con un solo idioma no hay nada que decidir en marcha: el otro literal no
 * llega ni al compilador, asi que no ocupa. Y idioma() es una constante
 * para que los `nombre[idioma()]` se doblen a `nombre[0]`.
 */
#ifdef IDIOMA_UNICO_ES
#define tr(es, en) (es)
#define idioma()   0U
#elif defined(IDIOMA_UNICO_EN)
#define tr(es, en) (en)
#define idioma()   0U
#endif

/*
 * ELEGIR ENTRE DOS TABLAS SUELTAS, las que no pasan por tr() ni por T().
 * Con los dos idiomas se decide en marcha; con uno solo se decide al
 * compilar, que ademas deja la otra tabla sin usar y el enlazador la tira.
 *
 * Hace falta porque con IDIOMA_UNICO los dos indices valen 0, asi que un
 * `idioma() == IDIOMA_EN` escrito a mano es SIEMPRE cierto y elegiria
 * ingles tambien en la imagen espanola. Un fallo mudo: compila, enlaza y
 * enseña el idioma que no es.
 */
/*
 * El `1 ?` y el `0 ?` no son adorno: sin tocar la tabla que no toca, el
 * compilador la da por NO USADA y -Werror=unused-variable tumba la
 * compilacion. Con el ternario constante las dos cuentan como usadas, pero
 * se dobla en tiempo de compilacion y no queda ni una referencia a la otra,
 * asi que el enlazador se la lleva igual. Comprobado midiendo el binario,
 * que es la unica forma de saberlo.
 */
#ifdef IDIOMA_UNICO_ES
#define PAR_IDIOMA(es, en) (1 ? (es) : (en))
#elif defined(IDIOMA_UNICO_EN)
#define PAR_IDIOMA(es, en) (0 ? (es) : (en))
#else
#define PAR_IDIOMA(es, en) ((idioma() == IDIOMA_EN) ? (en) : (es))
#endif

/* Nombre del idioma para el propio boton. En ES dice "Espanol", en EN
 * dice "English": cada uno en su idioma, que es lo que espera quien no
 * entiende el otro. */
const char *idioma_nombre(void);

#endif /* IDIOMA_H */
