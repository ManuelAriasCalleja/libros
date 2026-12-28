#!/bin/bash
# Pone Libros en el menú, solo para este usuario, sin copiar el programa: si se mueve la carpeta, hay
# que volver a ejecutarlo.
#   --escritorio, --desktop   también un icono en el escritorio
#   --quitar, --uninstall     quita los dos, si son de este programa
set -euo pipefail
here=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
root=$(dirname "$here")
. "$here/idioma.sh"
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

# ¿Hay ahí un lanzador que no es de este programa?
is_foreign() { [ -e "$1" ] && ! grep -qx 'StartupWMClass=libros' "$1"; }

# Abre este programa, aunque alguien le haya añadido algo a la orden.
is_ours() { [ -f "$1" ] && grep '^Exec=' "$1" | grep -F -- "$quoted" > /dev/null; }

write_launcher() {
    local line new
    # Si lo han cambiado a mano y sigue abriendo este programa, se queda como está.
    if is_ours "$1" && ! grep -qxF -- "$exec_line" "$1"; then return 0; fi
    # A un fichero nuevo: si el que hay es un enlace, se sustituye el enlace y no a lo que apunta.
    new=$(mktemp "$1.XXXXXX")
    while IFS= read -r line; do
        case $line in
        Exec=*) printf '%s\n' "$exec_line" ;;
        Icon=*) printf '%s\n' "$icon_line" ;;
        *) printf '%s\n' "$line" ;;
        esac
    done < "$here/libros.desktop" > "$new" && chmod 755 "$new" && mv -f "$new" "$1" && return 0
    rm -f "$new"
    t "No se ha podido escribir en «$(dirname "$1")». Comprueba que queda sitio en el disco." \
        "Could not write to “$(dirname "$1")”. Check that there is free disk space." >&2
    exit 1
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
--quitar | --uninstall)
    if is_ours "$menu/libros.desktop"; then rm -f "$menu/libros.desktop"; fi
    if [ -n "$desktop" ] && is_ours "$desktop/libros.desktop"; then rm -f "$desktop/libros.desktop"; fi
    t "Libros ya no está en el menú. El programa y el catálogo no se han tocado." \
        "Libros is no longer in the menu. The program and the catalog have not been touched."
    ;;
'' | --escritorio | --desktop)
    mkdir -p "$menu"
    if is_foreign "$menu/libros.desktop"; then
        t "En el menú ya hay un «libros.desktop» que no es de este programa. No se ha tocado." \
            "The menu already has a “libros.desktop” that does not belong to this program. It has not been touched."
    else
        write_launcher "$menu/libros.desktop"
        t "Libros ya está en el menú." "Libros is now in the menu."
    fi
    if [ -n "${1:-}" ]; then
        icon=$desktop/libros.desktop
        if [ -z "$desktop" ]; then
            t "No hay carpeta de escritorio donde poner el icono." "There is no desktop folder for the icon."
        elif is_foreign "$icon"; then
            t "En el escritorio ya hay un «libros.desktop» que no es de este programa. No se ha tocado." \
                "The desktop already has a “libros.desktop” that does not belong to this program. It has not been touched."
        else
            write_launcher "$icon"
            trust "$icon"
            t "El icono de Libros está en el escritorio." "The Libros icon is on the desktop."
        fi
    fi
    ;;
*)
    t "Se usa: $(basename "$0") [--escritorio | --quitar]" "Usage: $(basename "$0") [--desktop | --uninstall]" >&2
    exit 2
    ;;
esac
# Para que se note sin cerrar la sesión, si el escritorio tiene con qué.
if command -v update-desktop-database > /dev/null; then update-desktop-database "$menu" 2> /dev/null || true; fi
