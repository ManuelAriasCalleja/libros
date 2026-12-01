#!/bin/bash
# Pone Libros en el menú del escritorio, solo para este usuario, o lo quita con «--quitar».
# No copia el programa: si se mueve la carpeta, hay que volver a ejecutarlo.
set -euo pipefail
here=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
data=${XDG_DATA_HOME:-$HOME/.local/share}
apps=$data/applications
icons=$data/icons/hicolor

if [ "${1:-}" = --quitar ]; then
    rm -f "$apps/libros.desktop" "$icons"/*x*/apps/libros.png "$icons/scalable/apps/libros.svg"
    echo "Libros ya no está en el menú. El programa y el catálogo no se han tocado."
else
    program=$(dirname "$here")/bin/libros
    # Entre comillas, con lo que la norma de los .desktop obliga a escapar: \ " ` $ y %.
    quoted=$(printf '%s' "$program" | sed -e 's/[\\"`$]/\\&/g' -e 's/%/%%/g')
    mkdir -p "$apps" "$icons/scalable/apps"
    while IFS= read -r line; do
        case $line in
        Exec=*) printf 'Exec="%s"\n' "${quoted//\\/\\\\}" ;;
        *) printf '%s\n' "$line" ;;
        esac
    done < "$here/libros.desktop" > "$apps/libros.desktop"
    for size in 16 24 32 48 64 128 256; do
        mkdir -p "$icons/${size}x$size/apps"
        cp "$here/libros-$size.png" "$icons/${size}x$size/apps/libros.png"
    done
    cp "$here/libros.svg" "$icons/scalable/apps/libros.svg"
    echo "Libros ya está en el menú."
fi
# Para que se note sin cerrar la sesión, si el escritorio tiene con qué.
if command -v update-desktop-database > /dev/null; then update-desktop-database "$apps" 2> /dev/null || true; fi
# La caché de iconos, solo si ya la hay: una nueva escondería los iconos que se pongan después.
if [ -e "$icons/icon-theme.cache" ] && command -v gtk-update-icon-cache > /dev/null; then gtk-update-icon-cache -q -f -t "$icons" 2> /dev/null || true; fi
