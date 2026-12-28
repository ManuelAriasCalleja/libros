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
unset LC_ALL LC_MESSAGES
export LC_CTYPE=C.UTF-8 LANG=es_ES.UTF-8 HOME="$work/casa de Eva"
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
    if find "$HOME/.local/opt" -maxdepth 1 \( -name 'libros.??????*' -o -name '.libros-*' \) 2> /dev/null | grep .; then die "ha dejado restos"; fi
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
# Sin «-q»: con él, grep deja de leer en cuanto lo encuentra, y al programa se le corta la salida.
"$dest/bin/libros-cli" buscar faro | grep 'El faro' > /dev/null || die "no encuentra el libro"
before=$(sha256sum "$catalog" "$work/mis libros"/*)
same() { [ "$before" = "$(sha256sum "$catalog" "$work/mis libros"/*)" ] || die "ha tocado el catálogo o los libros: $1"; }

# Actualizar: se va lo de la versión anterior y queda la nueva.
touch "$dest/de-la-version-anterior"
printf './de-la-version-anterior\0' >> "$dest/.puesto-por-el-instalador"
mkdir "$dest/mis cosas"
echo mío > "$dest/mis cosas/nota 1.txt"
echo mío > "$dest/bin/otra nota.txt"
install || { cat "$work/salida"; die "no actualiza"; }
[ ! -e "$dest/de-la-version-anterior" ] || die "queda lo de la versión anterior"
"$dest/bin/libros-cli" --version > /dev/null || die "no funciona tras actualizar"
no_leftovers
same actualizar
[ -s "$dest/mis cosas/nota 1.txt" ] && [ -s "$dest/bin/otra nota.txt" ] || die "actualizar ha borrado algo que no es suyo"

# Si se quedó a medias entre quitar lo anterior y poner lo nuevo, se recupera.
mv "$dest" "$dest.abc123.anterior"
refuses "Se usa:" --otra
install || { cat "$work/salida"; die "no instala tras quedarse a medias"; }
[ -s "$dest/mis cosas/nota 1.txt" ] || die "quedarse a medias ha perdido algo"
no_leftovers

# Si se cortó después de poner lo nuevo, lo que alguien había guardado vuelve a su sitio.
old=$HOME/.local/opt/.libros-instalando.abc123.anterior
mkdir -p "$old/mis cosas"
echo mío > "$old/mis cosas/nota 2.txt"
install || { cat "$work/salida"; die "no instala tras cortarse al final"; }
[ -s "$dest/mis cosas/nota 2.txt" ] || die "cortarse al final deja escondido lo que alguien había guardado"
no_leftovers

# Una copia hecha por el usuario no es del instalador, aunque lleve su marca.
cp -a "$dest" "$dest.backup"
echo mío > "$dest.backup/recuerdo.txt"
touch -d '2 hours ago' "$dest.backup"
install || { cat "$work/salida"; die "no actualiza con una copia al lado"; }
[ -s "$dest.backup/recuerdo.txt" ] && [ -x "$dest.backup/bin/libros" ] || die "ha tocado la copia del usuario"
rm -r "$dest.backup"

# Llevado a otro disco, con un enlace en su sitio: se actualiza allí.
mkdir "$work/otro disco"
mv "$dest" "$work/otro disco/libros"
ln -s "$work/otro disco/libros" "$dest"
install || { cat "$work/salida"; die "no actualiza a través de un enlace"; }
[ -L "$dest" ] && [ -x "$work/otro disco/libros/bin/libros" ] || die "ha sustituido el enlace"
[ -s "$work/otro disco/libros/mis cosas/nota 1.txt" ] || die "ha perdido algo al otro lado del enlace"
if grep -qF 'quedan ficheros' "$work/salida"; then die "avisa de ficheros que no hay"; fi
rm "$dest"
mv "$work/otro disco/libros" "$dest"
install || die "no actualiza al volver a su sitio"
no_leftovers

# Lo que alguien ha añadido a la orden del menú se respeta al actualizar, y se quita con él.
sed -i 's|^Exec=.*|& --catalogo "/media/eva/c.sqlite"|' "$menu"
install || { cat "$work/salida"; die "no actualiza con el menú cambiado"; }
grep -q '^Exec=.*c.sqlite' "$menu" || die "ha pisado lo que alguien cambió en el menú"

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
rm "$dest/sigue"
no_leftovers
# Con «sudo», se instalaría para otro.
SUDO_USER=eva refuses "sin «sudo»"
refuses "Se usa:" --otra

# Lo instalado se desinstala solo, y no se lleva nada que no sea suyo.
"$dest/desinstalar.sh" > "$work/salida" 2>&1 || { cat "$work/salida"; die "no desinstala"; }
[ ! -e "$menu" ] && [ ! -e "$icon" ] || die "desinstalar deja los iconos"
[ "$(find "$dest" -type f | sort)" = "$dest/bin/otra nota.txt
$dest/mis cosas/nota 1.txt
$dest/mis cosas/nota 2.txt" ] || die "desinstalar no quita lo suyo, o quita lo que no lo es"
grep -qF 'que no son de Libros' "$work/salida" || die "no dice que quedan cosas"
rm -r "$dest"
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

# Uno ajeno en el menú, también; y un enlace preparado para que se escriba en otro sitio no se sigue.
printf '[Desktop Entry]\nName=Otro\nExec=otro\n' > "$menu"
echo mío > "$work/ajeno"
ln -s "$work/ajeno" "$icon.nuevo"
install || { cat "$work/salida"; die "no instala con un lanzador ajeno en el menú"; }
grep -qx 'Exec=otro' "$menu" || die "ha pisado un lanzador ajeno"
[ "$(cat "$work/ajeno")" = mío ] || die "ha escrito a través de un enlace"
install --quitar || die "no desinstala"
grep -qx 'Exec=otro' "$menu" || die "ha borrado un lanzador ajeno"
rm "$menu" "$icon.nuevo"

# Dos a la vez: acaba instalado, entero y sin restos.
install & pids+=($!)
sh "$installer" > "$work/salida2" 2>&1 || true
wait "${pids[0]}" || true
pids=()
"$dest/bin/libros-cli" --version > /dev/null || die "dos a la vez lo dejan roto"
[ ! -e "$dest/$(basename "$dest")" ] && no_leftovers
install --quitar || die "no desinstala"
[ ! -e "$dest" ] || die "queda algo al desinstalar"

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

# En inglés, para quien no tiene el sistema en una lengua de España; y las opciones, también.
export LANG=fr_FR.UTF-8
refuses "is not installed" --uninstall
refuses "Usage:" --other
SUDO_USER=eva refuses "without “sudo”"
installer=$work/medio.run
refuses "was not fully downloaded"
installer=$good
install || { cat "$work/salida"; die "no instala en inglés"; }
grep -qF 'Libros has been installed.' "$work/salida" || die "no lo dice en inglés"
grep -qF 'The Libros icon is on the desktop.' "$work/salida" || die "el icono, no lo dice en inglés"
if grep -E 'instalado|está|menú' "$work/salida"; then die "mezcla los dos idiomas"; fi
install --uninstall || die "no desinstala con --uninstall"
grep -qF 'Libros has been uninstalled.' "$work/salida" || die "no dice en inglés que se ha desinstalado"
[ ! -e "$dest" ] && [ ! -e "$menu" ] || die "--uninstall deja cosas"
LANG=gl_ES.UTF-8 refuses "no está instalado" --quitar
same "al final"
no_leftovers
echo "El instalador funciona."
