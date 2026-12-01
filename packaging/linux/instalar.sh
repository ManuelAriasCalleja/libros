#!/bin/bash
# Instala Libros para este usuario, sin permisos de administrador: lo copia a ~/.local/opt/libros y
# pone el icono en el escritorio y en el menú. Con «--quitar», lo desinstala.
#
# El catálogo está en ~/.local/share/libros, que es otra carpeta: ni instalar ni desinstalar lo tocan.
set -euo pipefail
: "${HOME:?}"
here=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
from=$(dirname "$here")
dest=$HOME/.local/opt/libros
# Solo se sustituye o se borra una carpeta que haya puesto este programa.
mark=.puesto-por-el-instalador
new=

# Si se ha abierto pulsando sobre el fichero no hay terminal donde leer nada.
say() {
    printf '%s\n' "$2"
    if [ -t 1 ] || [ -z "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then return 0; fi
    if command -v zenity > /dev/null; then
        zenity "--$1" --no-markup --title=Libros --text="$2" 2> /dev/null || true
    elif command -v kdialog > /dev/null; then
        if [ "$1" = error ]; then kdialog --title Libros --error "$2"; else kdialog --title Libros --msgbox "$2"; fi || true
    elif command -v notify-send > /dev/null; then
        notify-send Libros "$2" || true
    fi
}

fail() {
    trap - ERR
    say error "$1" >&2
    exit 1
}

cleanup() { if [ -n "$new" ]; then rm -rf "$new"; fi; }
trap cleanup EXIT
trap 'fail "No se ha podido terminar. Comprueba que queda sitio en el disco y que se puede escribir en tu carpeta personal."' ERR

is_running() {
    local exe real
    real=$(readlink -f "$dest")
    for exe in /proc/[0-9]*/exe; do
        case $(readlink "$exe" 2> /dev/null || true) in "$real/bin/libros" | "$real/bin/libros-cli") return 0 ;; esac
    done
    return 1
}

if [ -n "${SUDO_USER:-}${PKEXEC_UID:-}" ]; then
    fail "Libros se instala para quien lo va a usar: vuelve a hacerlo sin «sudo»."
fi

case ${1:-} in
--quitar)
    if [ ! -e "$dest/$mark" ]; then fail "Libros no está instalado."; fi
    if is_running; then fail "Libros está abierto. Ciérralo y vuelve a intentarlo."; fi
    "$dest/share/poner-en-el-menu.sh" --quitar > /dev/null
    rm -rf "$dest"
    say info "Libros se ha desinstalado. Tus libros y el catálogo no se han tocado."
    exit 0
    ;;
'') ;;
*) fail "Se usa: $(basename "$0") [--quitar]" ;;
esac

if [ "$(readlink -f "$dest")" = "$from" ]; then fail "Libros ya está instalado."; fi
if { [ -e "$dest" ] || [ -L "$dest" ]; } && [ ! -e "$dest/$mark" ]; then
    fail "Ya hay una carpeta «$dest» que no ha puesto este instalador. No se ha tocado nada."
fi
if is_running; then fail "Libros está abierto. Ciérralo y vuelve a intentarlo."; fi

# Se prepara al lado y se cambia de golpe: si algo falla, se queda lo que había.
mkdir -p "$(dirname "$dest")"
new=$(mktemp -d "$dest.XXXXXX")
cp -R -P --preserve=mode,timestamps "$from/." "$new/"
chmod 755 "$new"
ln -s share/desinstalar.sh "$new/desinstalar.sh"
: > "$new/$mark"
if ! QT_QPA_PLATFORM=offscreen "$new/bin/libros" --version > /dev/null 2>&1; then
    fail "Libros no funciona en este ordenador: el sistema es demasiado antiguo o le falta alguna biblioteca. No se ha instalado nada."
fi
old=
if [ -e "$dest" ]; then
    old=$new.anterior
    mv "$dest" "$old"
fi
if ! mv "$new" "$dest"; then
    if [ -n "$old" ]; then mv "$old" "$dest"; fi
    fail "No se ha podido terminar. Se queda lo que había."
fi
new=
if [ -n "$old" ]; then rm -rf "$old"; fi
result=$("$dest/share/poner-en-el-menu.sh" --escritorio)
say info "Libros se ha instalado.
$result"
