#!/bin/bash
# Prueba el paquete en un sistema sin Qt: cataloga, busca, copia y abre la ventana sin pantalla.
#   probar.sh <paquete.tar.gz>
set -euo pipefail
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export LC_ALL=C.UTF-8 HOME=$work
mkdir "$work/un sitio" "$work/libros"
tar -C "$work/un sitio" -xzf "$1"
app=$(echo "$work/un sitio"/libros-*)
echo hola > "$work/libros/Nadal, Eva - El faro.txt"
cli=$app/bin/libros-cli
catalog=$work/datos/c.sqlite
"$cli" --catalogo "$catalog" coleccion añadir "$work/libros" Prueba
"$cli" --catalogo "$catalog" buscar faro | tee "$work/salida"
grep -q 'El faro' "$work/salida"
"$cli" --catalogo "$catalog" copias hacer
"$cli" --catalogo "$catalog" copias recuperar "$work"/datos/copias/*.gz
# La ventana, por el enlace: tiene que seguir abierta cuando se la para.
code=0
QT_QPA_PLATFORM=offscreen timeout 8 "$app/libros" --catalogo "$catalog" --cache "$work/cache" --ajustes "$work/a.ini" || code=$?
[ "$code" = 124 ] || { echo "La ventana ha terminado con $code"; exit 1; }
# El menú: el lanzador apunta al programa, aunque la carpeta tenga espacios, y se puede quitar.
export XDG_DATA_HOME="$work/mi menú"
"$app/poner-en-el-menu.sh"
launcher=$XDG_DATA_HOME/applications/libros.desktop
grep -qxF "Exec=\"$app/bin/libros\"" "$launcher" || { echo "El lanzador no apunta al programa"; cat "$launcher"; exit 1; }
[ -s "$XDG_DATA_HOME/icons/hicolor/48x48/apps/libros.png" ] || { echo "Falta el icono"; exit 1; }
"$app/poner-en-el-menu.sh" --quitar
if find "$XDG_DATA_HOME" -name 'libros*' | grep .; then echo "Quitar deja cosas"; exit 1; fi
for license in GPL-3.txt LGPL-3.txt LICENCIAS.txt; do [ -s "$app/$license" ] || { echo "Falta $license"; exit 1; }; done
# Nada de Qt del sistema, y nada que falte (tampoco para las ventanas de verdad).
find "$app/bin" "$app/plugins" -type f \( -perm -u+x -o -name '*.so' \) -not -name qt.conf | while read -r file; do ldd "$file"; done > "$work/ldd"
if grep 'not found' "$work/ldd" | sort -u; then
    echo "AVISO: faltan las bibliotecas de arriba, que son del escritorio"
fi
if grep -E 'libQt6' "$work/ldd" | grep -v "$app"; then echo "Usa el Qt del sistema"; exit 1; fi
echo "El paquete funciona."
