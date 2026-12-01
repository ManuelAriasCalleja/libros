#!/bin/bash
# Pone Libros en el menú, solo para este usuario, sin copiar el programa: si se mueve la carpeta, hay
# que volver a ejecutarlo.
#   --escritorio   también un icono en el escritorio
#   --quitar       quita los dos, si son de este programa
set -euo pipefail
here=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
root=$(dirname "$here")
menu=${XDG_DATA_HOME:-$HOME/.local/share}/applications

# La ruta, entre comillas y con lo que la norma de los .desktop obliga a escapar: \ " ` $ y %; y las
# barras invertidas, otra vez, por ir dentro de un texto.
quoted=$(printf '%s' "$root/bin/libros" | sed -e 's/[\\"`$]/\\&/g' -e 's/%/%%/g' -e 's/\\/\\\\/g')
exec_line="Exec=\"$quoted\""
# Con la ruta entera: los iconos que se añaden al tema a veces no se ven hasta volver a entrar.
icon_line="Icon=$(printf '%s' "$here/libros-256.png" | sed 's/\\/\\\\/g')"

# La carpeta del escritorio, que se llama de una forma en cada idioma. Nada, si no hay.
desktop_folder() {
    local dir=
    local settings=${XDG_CONFIG_HOME:-$HOME/.config}/user-dirs.dirs
    if [ -r "$settings" ]; then
        dir=$(sed -n 's/^[[:space:]]*XDG_DESKTOP_DIR="\(.*\)"[[:space:]]*$/\1/p' "$settings" | tail -1)
        case $dir in '$HOME'*) dir=$HOME${dir#'$HOME'} ;; esac
    elif [ -d "$HOME/Escritorio" ]; then
        dir=$HOME/Escritorio
    else
        dir=$HOME/Desktop
    fi
    # Quien no usa escritorio tiene puesta ahí su carpeta personal.
    if [ -d "$dir" ] && [ "$(readlink -f "$dir")" != "$(readlink -f "$HOME")" ]; then printf '%s\n' "$dir"; fi
}

is_ours() { [ -f "$1" ] && grep -qxF -- "$exec_line" "$1"; }

write_launcher() {
    local line
    # A un fichero nuevo: si el que hay es un enlace, se sustituye el enlace y no a lo que apunta.
    while IFS= read -r line; do
        case $line in
        Exec=*) printf '%s\n' "$exec_line" ;;
        Icon=*) printf '%s\n' "$icon_line" ;;
        *) printf '%s\n' "$line" ;;
        esac
    done < "$here/libros.desktop" > "$1.nuevo"
    chmod 755 "$1.nuevo"
    mv -f "$1.nuevo" "$1"
}

# Cada escritorio decide a su manera si se fía de un icono que abre un programa; además de que sea
# ejecutable, GNOME pide una marca y Xfce otra con la suma del fichero.
trust() {
    command -v gio > /dev/null || return 0
    gio set "$1" metadata::trusted true 2> /dev/null || true
    gio set -t string "$1" metadata::xfce-exe-checksum "$(sha256sum "$1" | cut -d' ' -f1)" 2> /dev/null || true
}

desktop=$(desktop_folder)
case ${1:-} in
--quitar)
    if is_ours "$menu/libros.desktop"; then rm -f "$menu/libros.desktop"; fi
    if [ -n "$desktop" ] && is_ours "$desktop/libros.desktop"; then rm -f "$desktop/libros.desktop"; fi
    echo "Libros ya no está en el menú. El programa y el catálogo no se han tocado."
    ;;
'' | --escritorio)
    mkdir -p "$menu"
    write_launcher "$menu/libros.desktop"
    echo "Libros ya está en el menú."
    if [ "${1:-}" = --escritorio ]; then
        icon=$desktop/libros.desktop
        if [ -z "$desktop" ]; then
            echo "No hay carpeta de escritorio donde poner el icono."
        elif [ -e "$icon" ] && ! grep -qx 'StartupWMClass=libros' "$icon"; then
            echo "En el escritorio ya hay un «libros.desktop» que no es de este programa. No se ha tocado."
        else
            write_launcher "$icon"
            trust "$icon"
            echo "El icono de Libros está en el escritorio."
        fi
    fi
    ;;
*)
    echo "Se usa: $(basename "$0") [--escritorio | --quitar]" >&2
    exit 2
    ;;
esac
# Para que se note sin cerrar la sesión, si el escritorio tiene con qué.
if command -v update-desktop-database > /dev/null; then update-desktop-database "$menu" 2> /dev/null || true; fi
