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
# Solo se sustituye o se borra una carpeta que haya puesto este programa; y, de ella, lo que puso: la
# marca lleva la lista. Lo que alguien haya guardado dentro no es suyo.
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

# La lista de lo que hay en una carpeta, con ceros: un nombre puede llevar cualquier otra cosa.
contents() { (cd "$1" && find . -mindepth 1 ! -type d ! -path "./$mark" -print0); }

# Quita de una carpeta lo que puso el instalador, y las carpetas que se queden vacías.
remove_installed() {
    local file
    while IFS= read -r -d '' file; do
        case $file in ./*) ;; *) continue ;; esac
        case $file/ in */../*) continue ;; esac
        rm -f "$1/$file"
    done < "$1/$mark"
    rm -f "$1/$mark"
    find "$1" -depth -type d -empty -delete
}

# Si una vez se quedó a medias, se deja como estaba antes de empezar.
recover() {
    local left
    for left in "$dest".??????.anterior; do
        if [ ! -e "$left/$mark" ]; then continue; fi
        if [ ! -e "$dest" ] && [ ! -L "$dest" ]; then mv -T "$left" "$dest"; else remove_installed "$left"; fi
    done
    # Lo que se estaba preparando, si ya no hay nadie preparándolo.
    find "$(dirname "$dest")" -mindepth 1 -maxdepth 1 -type d -name "$(basename "$dest").??????" -mmin +60 2> /dev/null |
        while IFS= read -r left; do if [ -e "$left/$mark" ]; then rm -rf "$left"; fi; done || true
}

if [ -n "${SUDO_USER:-}${PKEXEC_UID:-}" ]; then
    fail "Libros se instala para quien lo va a usar: vuelve a hacerlo sin «sudo»."
fi

case ${1:-} in
--quitar)
    recover
    if [ ! -e "$dest/$mark" ]; then fail "Libros no está instalado."; fi
    if is_running; then fail "Libros está abierto. Ciérralo y vuelve a intentarlo."; fi
    "$dest/share/poner-en-el-menu.sh" --quitar > /dev/null
    remove_installed "$dest"
    kept=
    if [ -e "$dest" ]; then kept="
En «$dest» quedan ficheros que no son de Libros. No se han tocado."; fi
    say info "Libros se ha desinstalado. Tus libros y el catálogo no se han tocado.$kept"
    exit 0
    ;;
'') ;;
*) fail "Se usa: $(basename "$0") [--quitar]" ;;
esac

recover
if [ "$(readlink -f "$dest")" = "$from" ]; then fail "Libros ya está instalado."; fi
if { [ -e "$dest" ] || [ -L "$dest" ]; } && [ ! -e "$dest/$mark" ]; then
    fail "Ya hay una carpeta «$dest» que no ha puesto este instalador. No se ha tocado nada."
fi
if is_running; then fail "Libros está abierto. Ciérralo y vuelve a intentarlo."; fi

# Se prepara al lado y se cambia de golpe: si algo falla, se queda lo que había.
mkdir -p "$(dirname "$dest")"
new=$(mktemp -d "$dest.XXXXXX")
: > "$new/$mark"
cp -R -P --preserve=mode,timestamps "$from/." "$new/"
chmod 755 "$new"
ln -sfn share/desinstalar.sh "$new/desinstalar.sh"
contents "$new" > "$new/$mark"
if ! QT_QPA_PLATFORM=offscreen "$new/bin/libros" --version > /dev/null 2>&1; then
    fail "Libros no funciona en este ordenador: el sistema es demasiado antiguo o le falta alguna biblioteca. No se ha instalado nada."
fi
old=
if [ -e "$dest" ]; then
    old=$new.anterior
    mv -T "$dest" "$old"
fi
# «-T»: si otro lo está instalando a la vez, falla en lugar de meterse dentro.
if ! mv -T "$new" "$dest"; then
    if [ -n "$old" ] && [ ! -e "$dest" ]; then mv -T "$old" "$dest"; fi
    fail "No se ha podido terminar. Se queda lo que había."
fi
new=
if [ -n "$old" ]; then
    remove_installed "$old"
    # Lo que no puso el instalador vuelve a su sitio.
    if [ -e "$old" ]; then
        contents "$old" | while IFS= read -r -d '' file; do
            mkdir -p "$dest/$(dirname "$file")" 2> /dev/null && mv -n "$old/$file" "$dest/$file" || true
        done
        find "$old" -depth -type d -empty -delete
        if [ -e "$old" ]; then say info "En «$old» quedan ficheros que no son de Libros y no han cabido en su sitio."; fi
    fi
fi
result=$("$dest/share/poner-en-el-menu.sh" --escritorio)
say info "Libros se ha instalado.
$result"
