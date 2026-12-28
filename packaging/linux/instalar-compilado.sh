#!/bin/bash
# Compila Libros y lo instala para este usuario, con su icono en el menú y en el escritorio. Es para quien
# tiene el código: usa el Qt del sistema. El instalador que se publica lo hace «empaquetar.sh».
#   instalar-compilado.sh              compila lo que haya cambiado e instala, o actualiza lo instalado
#   instalar-compilado.sh --quitar     lo desinstala
#
# Queda en ~/.local/opt/libros, aparte de la carpeta de compilación: el programa instalado no cambia hasta que
# se vuelve a ejecutar esto. El catálogo no se toca.
set -euo pipefail
: "${HOME:?}"
here=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
repo=$(cd "$here/../.." && pwd)
. "$here/idioma.sh"

# Antes de compilar: si no, en la carpeta de compilación quedarían ficheros del administrador.
if [ "$(id -u)" = 0 ]; then
    t "Libros se instala para quien lo va a usar: vuelve a hacerlo sin «sudo»." \
        "Libros is installed for the person who will use it: try again without “sudo”." >&2
    exit 1
fi
case ${1:-} in
--quitar | --uninstall) exec bash "$here/instalar.sh" --quitar ;;
'') ;;
*)
    t "Se usa: $(basename "$0") [--quitar]" "Usage: $(basename "$0") [--uninstall]" >&2
    exit 2
    ;;
esac

# Si no compila, se queda instalado lo que hubiera.
cd "$repo"
cmake --preset release
cmake --build build-release --target libros libros-cli

# Lo mismo que lleva el paquete, menos las bibliotecas; y lo instala el mismo instalador.
package=$(mktemp -d)
trap 'rm -rf "$package"' EXIT
mkdir "$package/bin" "$package/share"
cp build-release/app/libros build-release/cli/libros-cli "$package/bin/"
cp "$here/instalar.sh" "$here/desinstalar.sh" "$here/poner-en-el-menu.sh" "$here/idioma.sh" "$here/libros.desktop" \
    app/icons/libros-256.png "$package/share/"
bash "$package/share/instalar.sh"

# Con un lanzador hecho a mano que abra lo de la carpeta de compilación, el programa saldría dos veces, y uno de
# los dos sería otra versión.
menu=${XDG_DATA_HOME:-$HOME/.local/share}/applications
desktop=$(xdg-user-dir DESKTOP 2> /dev/null || true)
for launcher in "$menu"/*.desktop "${desktop:-$menu}"/*.desktop; do
    if [ ! -f "$launcher" ]; then continue; fi
    case $(sed -n 's/^Exec=//p' "$launcher" | tr -d '"') in
    "$repo"/build*/app/libros) ;;
    *) continue ;;
    esac
    if gio trash "$launcher" 2> /dev/null; then
        t "«$launcher» abría el programa sin instalar. Está en la papelera." \
            "“$launcher” opened the program that is not installed. It is now in the trash."
    else
        t "«$launcher» abre el programa sin instalar: bórralo para que Libros no salga dos veces." \
            "“$launcher” opens the program that is not installed: delete it so that Libros does not appear twice."
    fi
done
