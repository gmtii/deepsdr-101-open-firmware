#ifndef VLF_H
#define VLF_H

#include <stdint.h>

/*
 * ======================================================================
 * MUESTREO DIRECTO DE VLF, DE 10 A 43 kHz - 07/12/2026.
 * ======================================================================
 *
 * *** QUE ES, Y POR QUE NO ES "BAJAR EL OSCILADOR UN POCO MAS". ***
 *
 * Por debajo de 300 kHz el oscilador local lo hace un temporizador del
 * propio GD32 -lo_gen_gd32.c, PA6 y PA7 en cuadratura- y por debajo de
 * unos 10 kHz ese temporizador ya no llega: el periodo no cabe en el ARR
 * de 16 bits y, mucho antes de eso, el escalon de frecuencia se come la
 * sintonia. Hoy la radio se para en 30 kHz por eso.
 *
 * El muestreo directo no intenta arreglar el oscilador: lo PARA. Con el
 * temporizador quieto y las dos patillas en un nivel fijo, los
 * interruptores del mezclador dejan de conmutar y la antena llega al
 * convertidor tal cual. Entonces NO HAY MEZCLA, y lo que se digitaliza es
 * la señal en banda base, REAL. La sintonia se hace entera en el
 * procesador, sobre las muestras.
 *
 * ----------------------------------------------------------------------
 * LAS TRES CONSECUENCIAS DE QUE LA SEÑAL SEA REAL
 * ----------------------------------------------------------------------
 *
 *   1. EL ESPECTRO ES SIMETRICO. Una señal real tiene la misma energia en
 *      +f y en -f, asi que la mitad de los bins de la transformada es una
 *      copia matematica de la otra. Enseñarla seria enseñar dos veces lo
 *      mismo y hacer creer que hay el doble de banda. De ahi las funciones
 *      de VISTA de mas abajo, que recortan la ventana que se pinta.
 *
 *   2. NO HAY PAR EN CUADRATURA QUE EQUILIBRAR. El corrector de imagen
 *      -iqbal- mide el desequilibrio entre I y Q para matar el espejo. Aqui
 *      no hay espejo que matar: el espejo ES la señal, por simetria, y lo
 *      que el corrector mediria son dos canales del convertidor que ya no
 *      llevan la misma señal. Hay que apagarlo; ver sdr_rx_iqbal().
 *
 *   3. SOLO UN CANAL DEL CONVERTIDOR TRAE SEÑAL. Con los interruptores
 *      quietos, uno de los dos brazos del mezclador queda conduciendo y el
 *      otro no -cual de los dos depende del nivel en que se dejen PA6 y
 *      PA7-. Ver sdr_rx_par_real().
 *
 * ----------------------------------------------------------------------
 * DE DONDE SALE EL 43, QUE NO ES UN NUMERO REDONDO
 * ----------------------------------------------------------------------
 *
 * Del filtro de diezmado del propio codec. La nota de User/main.c del
 * 09/10/2026 -la que esta junto a NCO_OFF_MAX_96K y explica por que el
 * paseo del NCO se limito de 44 a 40 kHz- lo dice medido: ese filtro es
 * plano hasta aproximadamente 0,45*Fs, o sea 43,2 kHz a 96 kHz de
 * muestreo, y a partir de ahi cae.
 *
 * Asi que por encima de ~43 kHz lo que apareciera en pantalla ya no seria
 * la señal: seria la señal menos la caida del antialias del chip, con la
 * radio dando por buena una lectura que el propio codec esta recortando.
 * Poner el techo en 43 kHz es quedarse DENTRO de la zona plana por 200 Hz.
 *
 * Y NO ES EL LIMITE DE NYQUIST. Nyquist a 96 kHz son 48 kHz y la
 * transformada enseña hasta ahi; lo que esta acotado es el DIAL, no la
 * vista. En el espectro se seguiran viendo los bins de 43 a 48 kHz, con
 * la caida del codec encima. Se ven y no se pueden sintonizar, igual que
 * hoy se ve lo que hay fuera del margen del NCO.
 *
 * ----------------------------------------------------------------------
 * LO QUE ESTE FICHERO NO SABE
 * ----------------------------------------------------------------------
 *
 * Nada de aqui se ha medido con una antena puesta EN ESTA CASA. Esto es
 * la REGLA -que se puede comprobar entera en el simulador, y se
 * comprueba: ver deepsdr-ui/sim/vlf_regla.c y sim/vlf_vista.c-, no una
 * medida de sensibilidad. Si el camino analogico de esta placa deja o no
 * pasar 20 kHz con los interruptores quietos es una pregunta de banco de
 * pruebas con antena, y no la contesta ningun barrido de numeros.
 *
 * Lo unico medido con antena, y por otro, es el suelo: ver VLF_MIN_HZ.
 */

/*
 * EL SUELO DEL DIAL EN MUESTREO DIRECTO.
 *
 * Aqui ponia 10.000, y el motivo escrito era que por debajo no llega nada
 * con nivel: que el filtro de entrada del codec y el acoplo de la antena
 * cortan mucho antes, y que de 0 a 10 kHz vive la continua del propio
 * convertidor.
 *
 * *** ESO ERA UN RAZONAMIENTO, NO UNA MEDIDA, Y LA MEDIDA DIJO OTRA COSA
 * - 13/12/2026. ***
 *
 * El colaborador que bajo el suelo a 100 Hz lo ha comprobado en su
 * receptor de dos formas distintas: oyendo sfericos -los chasquidos de
 * los rayos, que es señal natural de verdad- con una antena de VLF
 * exterior, y metiendole tonos por la entrada desde la tarjeta de sonido
 * de un PC. Con ese segundo metodo la caida de sensibilidad no empieza en
 * los 10 kHz que aqui se daban por supuestos: empieza alrededor de los
 * VEINTE HERCIOS.
 *
 * Asi que el suelo son 100 Hz y el tramo de 100 Hz a 10 kHz no es
 * teorico: hay recepcion confirmada ahi abajo.
 *
 * LO QUE SIGUE SIN SABERSE es como se porta CADA placa. Es una medida en
 * UN receptor, y el camino analogico de entrada y las tolerancias de los
 * componentes cambian de unidad a unidad; el que lo midio lo dice
 * tambien. En esta casa no esta medido. Que entre con nivel en la tuya se
 * averigua como lo averiguo el: con antena y con un generador.
 */
#define VLF_MIN_HZ   100UL

/* Y no sube de aqui: la zona plana del diezmador del codec. Ver arriba. */
#define VLF_MAX_HZ   43000UL

/* En directo la tasa son estos y punto: el techo de 43 kHz esta calculado
 * contra 0,45*Fs con Fs = 96 kHz, y la ventana de 512 muestras seguidas
 * que alimenta la transformada solo existe con el bloque de 256, que es el
 * de 96 kHz. A 48 kHz no cabe la banda; a 192 kHz el bloque ya es de 512 y
 * la cuenta del techo seria otra. */
#define VLF_TASA_HZ  96000UL

/* El suelo de siempre, el de los caminos que NO son directos: es el
 * TUNE_MIN_HZ de main.c, repetido aqui para que vlf_clamp() se pueda medir
 * sin arrastrar main.c. Si alla cambia, aqui tiene que cambiar; el banco
 * sim/vlf_regla.c lo comprueba contra el valor que main.c usa de verdad. */
#define VLF_SUELO_HZ 30000UL

/*
 * LA REGLA: 1 cuando toca muestreo directo.
 *
 * Las tres condiciones son independientes y las tres hacen falta:
 *   - no WFM, porque WFM vive a 192 kHz y no baja aqui jamas;
 *   - tasa de 96 kHz, por lo que dice VLF_TASA_HZ;
 *   - y el dial dentro de [VLF_MIN_HZ, VLF_MAX_HZ].
 *
 * Fuera de esas tres, cero, y el camino normal de la radio no se entera de
 * que este fichero existe. Eso es lo que mide sim/vlf_regla.c barriendo el
 * dial entero hasta 480 MHz.
 */
static inline uint8_t vlf_directo(uint32_t dial_hz, uint8_t es_wfm,
                                  uint32_t tasa_hz)
{
    return (uint8_t)((es_wfm == 0U) && (tasa_hz == VLF_TASA_HZ)
                     && (dial_hz >= VLF_MIN_HZ) && (dial_hz <= VLF_MAX_HZ));
}

/*
 * QUE EL DIAL NO SE SALGA POR ABAJO.
 *
 * Dos suelos, no uno: con la tasa de 96 kHz y sin WFM el suelo baja a
 * VLF_MIN_HZ, que es lo que abre este camino; en cualquier otra
 * combinacion se queda el de siempre, VLF_SUELO_HZ.
 *
 * NO TOCA EL TECHO. Arriba sigue mandando TUNE_MAX_HZ de main.c, que esta
 * mucho mas lejos y no tiene nada que ver con esto.
 *
 * EL ORDEN IMPORTA y es siempre el mismo: primero vlf_fija_tasa(), que
 * decide la tasa; luego vlf_clamp() con ESA tasa ya puesta; y por ultimo
 * vlf_directo(). Al reves, un dial de 12 kHz con 192 kHz puestos se
 * subiria a 30 kHz antes de que nadie mirase si habia que bajar la tasa.
 */
static inline uint32_t vlf_clamp(uint32_t dial_hz, uint8_t es_wfm,
                                 uint32_t tasa_hz)
{
    uint32_t suelo = ((es_wfm == 0U) && (tasa_hz == VLF_TASA_HZ))
                     ? VLF_MIN_HZ : VLF_SUELO_HZ;

    return (dial_hz < suelo) ? suelo : dial_hz;
}

/*
 * 1 = hay que poner la tasa en VLF_TASA_HZ y no dejar cambiarla.
 *
 * Se mira ANTES de acotar el dial, y por eso no lleva suelo: cualquier
 * dial por debajo del techo de VLF, con WFM apagado, pide los 96 kHz. Un
 * dial de 3 kHz pedira 96 kHz y acto seguido vlf_clamp() lo subira a
 * VLF_MIN_HZ, que es justo el resultado que se quiere.
 *
 * Esto SI cambia algo entre 30 y 43 kHz respecto a lo de hoy: ahi se podia
 * estar a 48 o a 192 kHz y ahora no. Es el precio de que el tramo entero
 * de 10 a 43 kHz se comporte igual en vez de partirse en dos mitades con
 * reglas distintas. Por encima de VLF_MAX_HZ no cambia nada.
 */
static inline uint8_t vlf_fija_tasa(uint32_t dial_hz, uint8_t es_wfm)
{
    return (uint8_t)((es_wfm == 0U) && (dial_hz <= VLF_MAX_HZ));
}

/*
 * ======================================================================
 * LA VISTA DEL ESPECTRO
 * ======================================================================
 *
 * EL EJE. fft_compute_db_iq() entrega sus bins en orden DESPLAZADO: el
 * indice 0 es -Fs/2, el indice n/2 es la continua y el ultimo es justo por
 * debajo de +Fs/2. Ver fft.h.
 *
 * Con señal real, la mitad de abajo -indices 0 a n/2-1, o sea las
 * frecuencias negativas- es la copia espejo de la de arriba. No lleva
 * informacion ninguna: es la misma señal reflejada. Asi que la ventana que
 * se pinta empieza en n/2 y de ahi para arriba.
 *
 * ----------------------------------------------------------------------
 * EL ZOOM AQUI ES UN RECORTE, NO LA CADENA DE DIEZMADO
 * ----------------------------------------------------------------------
 *
 * Y es una decision, no una casualidad. El zoom del espectro de la radio
 * -zoom_process_block()- remezcla a la frecuencia sintonizada y DESPUES
 * diezma. Sobre una señal real eso hace dos cosas malas a la vez:
 *
 *   - la remezcla por e^-j2pi*f_dial lleva la copia espejo, que esta en
 *     -f_dial, hasta -2*f_dial. Con el dial en 10 kHz eso son -20 kHz, que
 *     con el zoom a 2x -ventana de +/-24 kHz- se queda DENTRO de lo que se
 *     ve. O sea que el recorte deja de servir justamente ahi;
 *   - y el diezmador que viene detras pliega hacia dentro lo que quede
 *     fuera de su paso de banda, asi que esa copia puede acabar en
 *     cualquier sitio.
 *
 * El recorte no tiene ninguno de los dos problemas, no cuesta ni una
 * multiplicacion, y no baja la cadencia de cuadros -la cadena de diezmado
 * la divide por el zoom, porque cada ventana tarda mas en llenarse-.
 *
 * LO QUE EL RECORTE NO DA, Y HAY QUE DECIRLO: resolucion. Recortar reparte
 * los MISMOS bins sobre las mismas columnas de pantalla; no hay un hercio
 * mas de detalle que en 1x. Es una lupa, no un microscopio. Lo que da
 * detalle de verdad es la ventana de 512 muestras seguidas -187,5 Hz por
 * bin a 96 kHz en vez de 375- y esa ya esta puesta en sdr_rx.c desde antes
 * de todo esto.
 *
 * ----------------------------------------------------------------------
 * Y NO, LAS DE LA VERSION AJENA NO VALEN TAL CUAL
 * ----------------------------------------------------------------------
 *
 * La version ajena que hizo esto antes resuelve la vista con tres
 * funciones equivalentes. En 1x coincide con esta: primer bin n/2, n/2
 * bins. Con zoom no, y por dos motivos:
 *
 *   - su primer bin pasa a n/4 y el numero de bins se queda en n/2, o sea
 *     que la ventana se corre a -Fs/4..+Fs/4 y vuelve a enseñar un cuarto
 *     de la copia espejo, que es exactamente lo que el recorte existe para
 *     tapar;
 *   - y su ventana no sigue al dial: es fija. Con el zoom puesto, mover el
 *     dial no mueve lo que se ve.
 *
 * Eso encaja en su casa -su zoom va por su cadena de diezmado y esos
 * indices son de otra transformada, centrada en otro sitio- y no en la
 * nuestra. Asi que de las suyas se queda el caso de 1x, que es el mismo, y
 * el resto esta escrito aqui de otra manera.
 */

/* El factor de zoom tal cual: 1, 2, 4 u 8. NO es el indice del enumerado
 * de main.c; quien llame convierte con 1 << s_spec_zoom. Cualquier otro
 * valor se trata como 1, que es el caso seguro. */
static inline uint32_t vlf_zoom_valido(uint32_t zoom)
{
    return ((zoom == 2UL) || (zoom == 4UL) || (zoom == 8UL)) ? zoom : 1UL;
}

/* Los hercios del bin `bin` de la transformada desplazada de `n_bins`
 * puntos. Por debajo de n/2 estan las frecuencias negativas, que en
 * directo son la copia espejo: se devuelve 0.
 *
 * Sin 64 bits a proposito: el mayor producto posible aqui es
 * (512-256)*96000 = 24,5 millones, que cabe de sobra en 32. */
static inline uint32_t vlf_bin_hz(uint32_t n_bins, uint32_t bin)
{
    uint32_t mitad = n_bins / 2UL;

    if ((n_bins == 0UL) || (bin <= mitad)) { return 0UL; }
    if (bin >= n_bins) { bin = n_bins - 1UL; }
    return ((bin - mitad) * VLF_TASA_HZ) / n_bins;
}

/* Y al reves: el bin de la transformada desplazada mas proximo a `hz`.
 * Redondea, no trunca, para que el bin que se toca en pantalla sea el que
 * tiene el dial encima y no el de al lado. */
static inline uint32_t vlf_hz_bin(uint32_t n_bins, uint32_t hz)
{
    uint32_t mitad = n_bins / 2UL;
    uint32_t k;

    if (n_bins < 2UL) { return 0UL; }
    if (hz > (VLF_TASA_HZ / 2UL)) { hz = VLF_TASA_HZ / 2UL; }
    k = ((hz * n_bins) + (VLF_TASA_HZ / 2UL)) / VLF_TASA_HZ;
    /* El tope es mitad-1 y no mitad: el ultimo bin de la transformada es el
     * n-1, que son Fs/2 MENOS un bin. Devolver n seria un indice fuera del
     * array, y lo seria justo en el borde, que es donde nadie mira. */
    if (k > (mitad - 1UL)) { k = mitad - 1UL; }
    return mitad + k;
}

/* Cuantos bins se pintan. En 1x la mitad de la transformada -la util-; con
 * el zoom, esa mitad partida por el factor. Nunca menos de uno. */
static inline uint32_t vlf_vista_cuantos(uint32_t n_bins, uint32_t zoom)
{
    uint32_t cuantos = (n_bins / 2UL) / vlf_zoom_valido(zoom);

    return (cuantos < 1UL) ? 1UL : cuantos;
}

/*
 * El primer bin que se pinta. La ventana se centra en el dial y se pega al
 * borde cuando no cabe: por abajo nunca pasa de n/2 -ahi empieza la copia
 * espejo- y por arriba nunca se sale de la transformada.
 *
 * En 1x la cuenta da siempre n/2, porque la ventana ya ocupa todo lo util
 * y los dos topes la clavan ahi. O sea que no hay un caso especial escrito
 * para 1x: sale solo.
 */
static inline uint32_t vlf_vista_primero(uint32_t n_bins, uint32_t zoom,
                                         uint32_t dial_hz)
{
    uint32_t mitad   = n_bins / 2UL;
    uint32_t cuantos = vlf_vista_cuantos(n_bins, zoom);
    uint32_t centro  = vlf_hz_bin(n_bins, dial_hz);
    uint32_t tope    = n_bins - cuantos;
    uint32_t primero;

    if (n_bins == 0UL) { return 0UL; }
    primero = (centro > (cuantos / 2UL)) ? (centro - (cuantos / 2UL)) : 0UL;
    if (primero < mitad) { primero = mitad; }
    if (primero > tope)  { primero = tope; }
    return primero;
}

/* El tramo que se pinta, en hercios. */
static inline uint32_t vlf_vista_span_hz(uint32_t n_bins, uint32_t zoom)
{
    if (n_bins == 0UL) { return 0UL; }
    return (vlf_vista_cuantos(n_bins, zoom) * VLF_TASA_HZ) / n_bins;
}

/*
 * El CENTRO en hercios de la ventana que se pinta de verdad, que es lo que
 * necesita la regla de frecuencias.
 *
 * No es el dial: cerca de los bordes la ventana se pega y el dial se queda
 * descentrado dentro de ella. Se calcula del primer bin de verdad, no de
 * una formula paralela, para que la regla y los bins no puedan discrepar.
 */
static inline uint32_t vlf_vista_centro_hz(uint32_t n_bins, uint32_t zoom,
                                           uint32_t dial_hz)
{
    uint32_t primero = vlf_vista_primero(n_bins, zoom, dial_hz);
    uint32_t cuantos = vlf_vista_cuantos(n_bins, zoom);

    return vlf_bin_hz(n_bins, primero + (cuantos / 2UL));
}

/*
 * ======================================================================
 * LAS OCHO SONDAS
 * ======================================================================
 *
 * NO SE SABE, Y NO SE PUEDE AVERIGUAR LEYENDO. Hay dos cosas sueltas:
 *
 *   - en que nivel hay que dejar PA6 y PA7 para que el mezclador deje
 *     pasar la antena. Son cuatro combinaciones -00, 01, 10, 11- y cual
 *     sirve depende de como esten cableados los interruptores y de en que
 *     sentido conduzcan sin reloj;
 *   - y cual de los dos canales del convertidor es el que acaba llevando
 *     esa señal.
 *
 * Cuatro por dos son ocho. Ninguna de las dos preguntas la contesta el
 * codigo: hay que poner una antena, sintonizar una emisora conocida de VLF
 * y recorrerlas mirando el espectro. Por eso estan las ocho accesibles en
 * vez de una elegida a dedo.
 *
 * Estas dos funciones son el reparto, para que la pantalla de Informacion
 * recorra 0..VLF_SONDAS-1 y no tenga que saber la aritmetica.
 */
/*
 * Y CUAL ES LA BUENA: LA 4, CANAL IZQUIERDO Y LAS DOS PATILLAS ALTAS.
 * 09/12/2026, corregido.
 *
 * El 08/12 puse aqui que era la 1 -canal izquierdo, patillas a 00- porque
 * eso es lo que hacian los dos caminos que tenia delante. Estaba mirando
 * una version vieja: en la suya de ahora la busqueda se ha terminado y la
 * sonda esta FIJADA, y no es esa.
 *
 *     "0=normal IQ, 4=real ADC L with both LO pins HIGH"
 *
 * O sea canal izquierdo y PA6/PA7 las dos ALTAS, que en esta numeracion es
 * la sonda 4 -indice 3-. El ya no deja las ocho: entra siempre por esa.
 *
 * Y lo dice con reception confirmada: emisoras reales de VLF y sfericos
 * recibidos en su DEEPSDR 101, que es esta misma placa. Lo que el da por
 * no confirmado todavia son las resonancias de Schumann y ZEVS, que estan
 * mucho mas abajo.
 *
 * Las ocho se quedan como RESPALDO, no como busqueda: se empieza por la
 * que el tiene probada y solo si aqui no sale nada se prueban las demas.
 * Lo que sigue sin medida en ESTA radio es la sensibilidad.
 *
 * LA LECCION, que ya va dos veces: la respuesta estaba en su codigo las
 * dos veces, y las dos la saque de un fichero que no era el ultimo.
 */
#define VLF_SONDAS 8U
#define VLF_SONDA_BUENA 3U   /* la 4: canal izquierdo, patillas a 11 */

/* 1 = canal izquierdo del convertidor, 2 = derecho. Ver sdr_rx_par_real(). */
static inline uint8_t vlf_sonda_canal(uint8_t i)
{
    return (uint8_t)(((i % VLF_SONDAS) < 4U) ? 1U : 2U);
}

/* Los dos bits de nivel de PA6/PA7. Ver lo_gen_gd32_directo(). */
static inline uint8_t vlf_sonda_patillas(uint8_t i)
{
    return (uint8_t)((i % VLF_SONDAS) & 3U);
}

#endif /* VLF_H */
