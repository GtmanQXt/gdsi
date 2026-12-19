#!/usr/bin/env bash
# GDSi: elige una escena de Godot y crea la ROM de DS/DSi con ella.
#
#   ./gdsi.sh                      abre una ventana para elegir el archivo .tscn
#   ./gdsi.sh ruta/a/escena.tscn   usa esa escena directamente
#
# Variables opcionales: GODOT=ruta/a/godot   TEXMAX=128 (tamaño máximo de textura)

set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"
GDSI_DIR=$PWD

rojo() { printf '\033[31m%s\033[0m\n' "$*" >&2; }
verde() { printf '\033[32m%s\033[0m\n' "$*"; }
paso() { printf '\n\033[1m== %s\033[0m\n' "$*"; }
fallo() { rojo "Error: $*"; exit 1; }

# --- 1. Elegir la escena ---------------------------------------------------
elegir_en_terminal() {
    local base
    read -r -p "Carpeta de tu proyecto de Godot: " base
    base=${base/#\~/$HOME}
    [ -d "$base" ] || fallo "no existe la carpeta $base"
    mapfile -t escenas < <(find "$base" -name '*.tscn' -not -path '*/.godot/*' | sort)
    [ ${#escenas[@]} -gt 0 ] || fallo "no hay archivos .tscn en $base"
    echo "Escenas encontradas:" >&2
    PS3="Número de la escena: "
    select e in "${escenas[@]}"; do
        [ -n "${e:-}" ] && { echo "$e"; return; }
    done
    exit 1
}

if [ $# -ge 1 ]; then
    ESCENA=$1
elif [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ] && command -v zenity >/dev/null; then
    ESCENA=$(zenity --file-selection --title="Elige la escena de tu juego (.tscn)" \
        --file-filter="Escenas de Godot | *.tscn" --filename="$HOME/") || { echo "Cancelado."; exit 1; }
elif [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ] && command -v kdialog >/dev/null; then
    ESCENA=$(kdialog --title "Elige la escena de tu juego" --getopenfilename "$HOME" "*.tscn") \
        || { echo "Cancelado."; exit 1; }
else
    ESCENA=$(elegir_en_terminal)
fi

ESCENA=$(readlink -f "$ESCENA")
[ -f "$ESCENA" ] || fallo "no existe $ESCENA"
[[ "$ESCENA" == *.tscn ]] || fallo "tiene que ser un archivo .tscn (una escena de Godot)"

# La carpeta del proyecto es la que tiene project.godot (subiendo desde la escena).
PROYECTO=$(dirname "$ESCENA")
while [ ! -f "$PROYECTO/project.godot" ]; do
    [ "$PROYECTO" = / ] && fallo "no encuentro project.godot encima de $ESCENA"
    PROYECTO=$(dirname "$PROYECTO")
done
RELATIVA=${ESCENA#"$PROYECTO"/}
verde "Proyecto: $PROYECTO"
verde "Escena:   $RELATIVA"

# --- 2. Comprobar lo necesario --------------------------------------------
paso "Comprobando herramientas"
if [ -z "${GODOT:-}" ]; then
    for g in godot godot4 godot-4; do
        command -v "$g" >/dev/null && { GODOT=$g; break; }
    done
fi
if [ -z "${GODOT:-}" ] && command -v flatpak >/dev/null && flatpak info org.godotengine.Godot >/dev/null 2>&1; then
    GODOT="flatpak run --filesystem=$GDSI_DIR --filesystem=$PROYECTO org.godotengine.Godot"
fi
[ -n "${GODOT:-}" ] || fallo "no encuentro Godot 4. Instálalo (sudo dnf install godot) o usa GODOT=ruta/a/godot ./gdsi.sh"
echo "Godot:  $GODOT"

command -v python3 >/dev/null || fallo "falta python3"
python3 -c 'import PIL' 2>/dev/null || fallo "falta pillow: pip install --user pillow meshoptimizer"
command -v docker >/dev/null || fallo "falta Docker: sudo dnf install docker (o podman-docker)"
docker info >/dev/null 2>&1 || fallo "Docker no responde. Prueba: sudo systemctl start docker (y añade tu usuario al grupo docker)"
echo "Python, pillow y Docker: bien"

# Revisar los scripts antes de nada, para dar los errores pronto.
mapfile -t gds < <(find "$PROYECTO" -name '*.gd' -not -path '*/.godot/*' -not -path '*/addons/*' \
    -not -name export_scene.gd)
if [ ${#gds[@]} -gt 0 ]; then
    paso "Revisando ${#gds[@]} scripts"
    python3 tools/gdsc.py --check "${gds[@]}" || rojo "Hay scripts que no se pueden convertir (ver arriba). Solo fallará si la escena los usa."
fi

# --- 3. Exportar y empaquetar ---------------------------------------------
paso "Exportando la escena"
tenia_exportador=0
[ -f "$PROYECTO/export_scene.gd" ] && tenia_exportador=1
rm -f nitrofs/scenes/demo.gsc.s*
make scene GODOT="$GODOT" PROJECT="$PROYECTO" SCENE="$RELATIVA" TEXMAX="${TEXMAX:-128}" || {
    [ $tenia_exportador = 1 ] || rm -f "$PROYECTO/export_scene.gd" "$PROYECTO/export_scene.gd.uid"
    fallo "no se pudo exportar la escena (mira los mensajes de arriba)"
}
[ $tenia_exportador = 1 ] || rm -f "$PROYECTO/export_scene.gd" "$PROYECTO/export_scene.gd.uid"

# --- 4. Compilar la ROM ----------------------------------------------------
paso "Compilando la ROM (la primera vez descarga BlocksDS, tarda un poco)"
make docker >build/docker.log 2>&1 || { tail -30 build/docker.log; fallo "falló la compilación (log completo en build/docker.log)"; }

NOMBRE=$(basename "$ESCENA" .tscn)
cp gdsi.nds "$NOMBRE.nds"
verde ""
verde "Listo: $GDSI_DIR/$NOMBRE.nds"

# --- 5. Abrir en un emulador, si hay -------------------------------------
for emu in melonDS desmume; do
    if command -v "$emu" >/dev/null; then
        read -r -p "¿Abrirla en $emu? [S/n] " r
        [[ "${r,,}" == n* ]] || ("$emu" "$NOMBRE.nds" >/dev/null 2>&1 &)
        exit 0
    fi
done
if command -v flatpak >/dev/null && flatpak info net.kuribo64.melonDS >/dev/null 2>&1; then
    read -r -p "¿Abrirla en melonDS? [S/n] " r
    [[ "${r,,}" == n* ]] || (flatpak run net.kuribo64.melonDS "$GDSI_DIR/$NOMBRE.nds" >/dev/null 2>&1 &)
    exit 0
fi
echo "Ábrela con melonDS o DeSmuME, o cópiala a la SD de tu DSi (TWiLight Menu++)."
