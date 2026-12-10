#!/usr/bin/env bash
#
# COMPILA ELFMON.BIN PARA ESTA RADIO.
# =====================================================================
#
#   tools/compila_elfmon.sh <arbol monitor del modulo> [salida]
#
# El arbol que se le pasa es el "monitor/" del paquete R7-M1, que NO vive
# en este repositorio: son miles de ficheros con su propia procedencia.
# Esto no lo copia, lo compila donde este y deja el .BIN aqui.
#
# QUE HACE, Y POR QUE CADA COSA
# -----------------------------
#
# 1. QUITA -DDEEPSDR_COMPACT_GLYPHS de su reglas.mk.
#
#    Esa bandera empaqueta gfx2_glyph_t a siete bytes con el
#    desplazamiento en 16 bits. Las fuentes de ESTA radio son del formato
#    largo: doce bytes y 32 bits. El modulo va a leer las nuestras, asi
#    que tiene que compilarse con nuestro formato o todo el texto sale
#    ilegible sin que nada se caiga. Lo para ademas un _Static_assert en
#    User/modulo_fuentes.c.
#
# 2. METE User/modulo_fuentes.c EN SU COMPILACION.
#
#    Ahi se definen los cuatro objetos de fuente que su codigo usa, y un
#    constructor los rellena leyendo modulo_tabla en 0x08008210 antes de
#    que corra su main(). Su arranque llama a __libc_init_array(), asi que
#    entra solo: no se toca ni una linea de su codigo.
#
#    Por eso NO se usa su --defsym con las direcciones de nuestras
#    fuentes: eso ataria el modulo a una compilacion exacta, que es justo
#    lo que esta tabla viene a quitar.
#
# 3. LE PONE NUESTRA CABECERA con tools/empaqueta_modulo.py: magia MDL1,
#    tamaño, CRC, version minima de firmware y version de contrato. Sin
#    CRC del anfitrion.
#
# El .BIN que sale vale para cualquier firmware de esta radio igual o
# posterior al fw_min que se le ponga. No hay que volver a compilarlo en
# cada version.
#
set -euo pipefail

ARBOL=${1:-}
SALIDA=${2:-Mod/ELFMON.BIN}
FWMIN=${FWMIN:-677}

if [ -z "$ARBOL" ] || [ ! -f "$ARBOL/GD32F450VE_RAM_MODULE.ld" ]; then
    cat >&2 <<'FIN'
uso: tools/compila_elfmon.sh <arbol monitor> [salida.BIN]

El <arbol monitor> es la carpeta "monitor/" del paquete R7-M1, y NO esta
en este repositorio: son miles de ficheros con su propia procedencia y no
son nuestros para redistribuirlos. Esto no los copia: los compila donde
esten y deja el .BIN aqui.

Se reconoce porque dentro tiene GD32F450VE_RAM_MODULE.ld.

Y LO NORMAL ES NO NECESITAR ESTO. Mod/ELFMON.BIN ya va en el repositorio,
ya empaquetado y probado, y vale para cualquier firmware de la 6.77 en
adelante: un modulo no se recompila en cada version. Esto solo hace falta
si quieres rehacerlo desde su fuente.
FIN
    exit 2
fi
AQUI=$(cd -- "$(dirname -- "$0")/.." && pwd)

# 1. la bandera de los glifos compactos, fuera
if grep -q 'DEEPSDR_COMPACT_GLYPHS' "$ARBOL/reglas.mk"; then
    sed -i 's/-DDEEPSDR_COMPACT_GLYPHS //' "$ARBOL/reglas.mk"
    echo "  quitada -DDEEPSDR_COMPACT_GLYPHS de su reglas.mk"
fi

# 2. nuestro puente a la tabla, dentro de su arbol
cp "$AQUI/User/modulo_fuentes.c" "$ARBOL/User/modulo_fuentes.c"
echo "  copiado User/modulo_fuentes.c"

( cd "$ARBOL" && make -B -j"${JOBS:-8}" build_module/firmware.bin \
    BUILD_DIR=build_module LDSCRIPT=GD32F450VE_RAM_MODULE.ld \
    DEFS_EXTRA="-DMODULO_INVITADO -DRU_FONT_PROFILE=3 -DDEEPSDR_ELF_EXPERIMENT -DDEEPSDR_ELF_RAM_MODULE -DELF_HISTORY_ROWS=48 -DGFX2_BAND_H=4" \
    MODULE_ASFLAGS='-DDEEPSDR_ELF_RAM_MODULE' \
    MODULE_EXCLUDE='User/fonts_data.c' ) >"$ARBOL/build_elfmon.log" 2>&1 \
  || { tail -n 25 "$ARBOL/build_elfmon.log" >&2; echo "FALLO: ver $ARBOL/build_elfmon.log" >&2; exit 1; }

mkdir -p "$(dirname "$AQUI/$SALIDA")"
python3 "$AQUI/tools/empaqueta_modulo.py" \
        "$ARBOL/build_module/firmware.bin" "$AQUI/$SALIDA" --fwmin "$FWMIN"
