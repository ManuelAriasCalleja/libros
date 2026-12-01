#!/bin/bash
# Prueba el instalador en un sistema sin Qt: instalar, actualizar, negarse cuando toca y desinstalar,
# sin tocar el catálogo ni nada que no sea suyo.
#   probar-instalador.sh <instalador.run>
set -euo pipefail
work=$(mktemp -d)
pids=()
finish() {
    for pid in "${pids[@]}"; do kill "$pid" 2> /dev/null || true; done
    rm -rf "$work"
}
trap finish EXIT
installer=$(readlink -f "$1")
unset XDG_DATA_HOME XDG_CONFIG_HOME DISPLAY WAYLAND_DISPLAY SUDO_USER PKEXEC_UID
export LC_ALL=C.UTF-8 HOME="$work/casa de Eva"
dest=$HOME/.local/opt/libros
menu=$HOME/.local/share/applications/libros.desktop
icon="$HOME/Mi escritorio/libros.desktop"
catalog=$HOME/.local/share/libros/catalogo.sqlite

die() { echo "MAL: $*" >&2; exit 1; }
install() { sh "$installer" "$@" > "$work/salida" 2>&1; }
refuses() { # <texto que tiene que decir> [opciones]
    local text=$1
    shift
    if install "$@"; then cat "$work/salida"; die "tenía que negarse: $text"; fi
    grep -qF "$text" "$work/salida" || { cat "$work/salida"; die "no dice «$text»"; }
}
no_leftovers() {
    if find "$HOME/.local/opt" -maxdepth 1 -name 'libros.*' 2> /dev/null | grep .; then die "ha dejado restos"; fi
}

mkdir -p "$HOME/Mi escritorio" "$HOME/.config" "$work/mis libros"
echo 'XDG_DESKTOP_DIR="$HOME/Mi escritorio"' > "$HOME/.config/user-dirs.dirs"
echo hola > "$work/mis libros/Nadal, Eva - El faro.txt"
echo mío > "$HOME/Mi escritorio/notas.txt"

# Instalar.
install || { cat "$work/salida"; die "no instala"; }
cat "$work/salida"
for launcher in "$menu" "$icon"; do
    grep -qxF "Exec=\"$dest/bin/libros\"" "$launcher" || die "$launcher no apunta al programa"
    [ -s "$(sed -n 's/^Icon=//p' "$launcher")" ] || die "falta el dibujo de $launcher"
    [ -x "$launcher" ] || die "$launcher no es ejecutable"
done
for file in GPL-3.txt LGPL-3.txt LICENCIAS.txt desinstalar.sh; do [ -s "$dest/$file" ] || die "falta $file"; done
no_leftovers

# Funciona, y el catálogo está donde lo guarda el programa.
"$dest/bin/libros-cli" coleccion añadir "$work/mis libros" Prueba > /dev/null
[ -s "$catalog" ] || die "el catálogo no está donde se esperaba"
"$dest/bin/libros-cli" buscar faro | grep -q 'El faro' || die "no encuentra el libro"
before=$(sha256sum "$catalog" "$work/mis libros"/*)
same() { [ "$before" = "$(sha256sum "$catalog" "$work/mis libros"/*)" ] || die "ha tocado el catálogo o los libros: $1"; }

# Actualizar: se va lo de la versión anterior y queda la nueva.
touch "$dest/de-la-version-anterior"
install || { cat "$work/salida"; die "no actualiza"; }
[ ! -e "$dest/de-la-version-anterior" ] || die "queda lo de la versión anterior"
"$dest/bin/libros-cli" --version > /dev/null || die "no funciona tras actualizar"
no_leftovers
same actualizar

# Con el programa abierto, ni actualizar ni desinstalar.
QT_QPA_PLATFORM=offscreen "$dest/bin/libros" --catalogo "$work/otro/c.sqlite" --cache "$work/cache" --ajustes "$work/a.ini" > /dev/null 2>&1 &
pids+=($!)
sleep 3
kill -0 "${pids[0]}" || die "el programa no arranca"
refuses "está abierto"
refuses "está abierto" --quitar
kill "${pids[0]}"
wait "${pids[0]}" 2> /dev/null || true
pids=()

# A medio descargar, se queda lo que había.
touch "$dest/sigue"
good=$installer
head -c $(($(stat -c %s "$good") / 2)) "$good" > "$work/medio.run"
installer=$work/medio.run
refuses "no se ha descargado entero"
installer=$good
[ -e "$dest/sigue" ] || die "una descarga a medias ha tocado lo instalado"
no_leftovers
# Con «sudo», se instalaría para otro.
SUDO_USER=eva refuses "sin «sudo»"
refuses "Se usa:" --otra

# Lo instalado se desinstala solo, y no se lleva nada que no sea suyo.
"$dest/desinstalar.sh" > "$work/salida" 2>&1 || { cat "$work/salida"; die "no desinstala"; }
[ ! -e "$dest" ] && [ ! -e "$menu" ] && [ ! -e "$icon" ] || die "desinstalar deja el programa o sus iconos"
[ -e "$HOME/Mi escritorio/notas.txt" ] || die "ha borrado algo del escritorio"
same desinstalar
refuses "no está instalado" --quitar

# Una carpeta que no es suya, ni se sustituye ni se borra.
mkdir -p "$dest"
echo mío > "$dest/importante"
refuses "que no ha puesto este instalador"
refuses "no está instalado" --quitar
[ -s "$dest/importante" ] || die "ha tocado una carpeta que no es suya"
rm -r "$dest"
no_leftovers

# Un icono ajeno con el mismo nombre se respeta, al poner y al quitar.
printf '[Desktop Entry]\nName=Otro\nExec=otro\n' > "$icon"
install || { cat "$work/salida"; die "no instala con un icono ajeno"; }
grep -qx 'Exec=otro' "$icon" || die "ha pisado un icono ajeno"
install --quitar || die "no desinstala con el fichero del instalador"
grep -qx 'Exec=otro' "$icon" || die "ha borrado un icono ajeno"
rm "$icon"

# Sin carpeta de escritorio, se instala igual; y nunca se pone en la carpeta personal.
for setting in '$HOME/' '$HOME/No existe'; do
    echo "XDG_DESKTOP_DIR=\"$setting\"" > "$HOME/.config/user-dirs.dirs"
    install || { cat "$work/salida"; die "no instala sin escritorio"; }
    grep -q 'No hay carpeta de escritorio' "$work/salida" || die "no lo dice"
    [ -s "$menu" ] && [ ! -e "$HOME/libros.desktop" ] || die "el menú o la carpeta personal, mal"
    install --quitar || die "no desinstala"
done

# Sin user-dirs.dirs, por el nombre.
rm "$HOME/.config/user-dirs.dirs"
mkdir "$HOME/Escritorio"
install || die "no instala sin user-dirs.dirs"
[ -x "$HOME/Escritorio/libros.desktop" ] || die "no pone el icono en Escritorio"
install --quitar || die "no desinstala"
same "al final"
no_leftovers
echo "El instalador funciona."
