#!/bin/bash
# Paquete autocontenido para Linux (NF-15): una carpeta con el programa y todo lo que necesita, en
# un .tar.gz. Se descomprime donde se quiera y se ejecuta «libros». Y, con lo mismo, un instalador en
# un solo fichero.
#
#   empaquetar.sh <carpeta de compilación> <carpeta de salida> <versión>
#
# Se hace en la distribución más antigua que se quiera admitir: la biblioteca de C es la del sistema.
set -euo pipefail

build=$1
out=$2
version=$3
here=$(cd "$(dirname "$0")" && pwd)
name=libros-$version-linux-$(uname -m)
root=$out/$name
qmake=$(command -v qmake6)
plugins=$("$qmake" -query QT_INSTALL_PLUGINS)
translations=$("$qmake" -query QT_INSTALL_TRANSLATIONS)

rm -rf "$root"
mkdir -p "$root/bin" "$root/lib" "$root/plugins" "$root/translations" "$root/share"
cp "$build/app/libros" "$build/cli/libros-cli" "$root/bin/"
cp "$here/../LICENCIAS.txt" "$here/../LGPL-3.txt" "$root/"
cp "$here/../../LICENSE" "$root/GPL-3.txt"

# Para instalarlo y ponerlo en el menú y en el escritorio.
cp "$here/instalar.sh" "$here/desinstalar.sh" "$here/poner-en-el-menu.sh" "$here/idioma.sh" "$here/libros.desktop" \
    "$here/../../app/icons/libros-256.png" "$root/share/"

# Los complementos que se usan; los que no estén en esta versión de Qt, no hacen falta.
for plugin in platforms/libqxcb.so platforms/libqoffscreen.so platforms/libqwayland-generic.so \
    platforms/libqwayland-egl.so sqldrivers/libqsqlite.so imageformats/libqjpeg.so imageformats/libqgif.so \
    imageformats/libqwebp.so platforminputcontexts/libcomposeplatforminputcontextplugin.so \
    platforminputcontexts/libibusplatforminputcontextplugin.so platformthemes/libqxdgdesktopportal.so \
    xcbglintegrations/libqxcb-glx-integration.so xcbglintegrations/libqxcb-egl-integration.so \
    wayland-shell-integration/libxdg-shell.so wayland-decoration-client/libbradient.so \
    wayland-graphics-integration-client/libqt-plugin-wayland-egl.so; do
    if [ -e "$plugins/$plugin" ]; then
        mkdir -p "$root/plugins/$(dirname "$plugin")"
        cp "$plugins/$plugin" "$root/plugins/$plugin"
    fi
done
for needed in platforms/libqxcb.so sqldrivers/libqsqlite.so imageformats/libqjpeg.so; do
    [ -e "$root/plugins/$needed" ] || { echo "Falta $needed" >&2; exit 1; }
done
for language in es de fr it pt_BR; do cp "$translations/qtbase_$language.qm" "$root/translations/"; done

# Lo que tiene que ser del sistema: la biblioteca de C y lo que depende del servidor gráfico, de
# los controladores o de la configuración del escritorio. libOpenGL no, que no todos la traen.
system='^(ld-linux.*|libc|libm|libdl|libpthread|librt|libresolv|libutil|libanl|libGL|libEGL|libGLX|libGLdispatch|libdrm|libgbm|libX11|libX11-xcb|libxcb|libwayland-client|libfontconfig|libfreetype|libexpat|libz)\.so.*$'
find "$root/bin" "$root/plugins" -type f | while read -r file; do
    # ldd ya da también lo que necesitan las que necesita.
    ldd "$file"
done | awk '/=> \//{print $3} /not found/{print "FALTA " $1; bad=1} END{exit bad}' | sort -u | while read -r lib; do
    case $lib in FALTA*) echo "$lib" >&2; exit 1 ;; esac
    if ! [[ $(basename "$lib") =~ $system ]]; then
        cp -L "$lib" "$root/lib/$(basename "$lib")"
    fi
done

# La licencia de cada biblioteca incluida, del paquete de Debian del que sale.
mkdir "$root/licencias"
for lib in "$root"/lib/*; do
    package=$(dpkg -S "*/$(basename "$lib")" 2>/dev/null | head -1 | cut -d: -f1)
    if [ -z "$package" ] || [ ! -e "/usr/share/doc/$package/copyright" ]; then
        echo "No se sabe la licencia de $(basename "$lib")" >&2
        exit 1
    fi
    cp -L "/usr/share/doc/$package/copyright" "$root/licencias/$package.txt"
done

# Esos textos remiten a las licencias que Debian guarda en un solo sitio: van también.
mkdir "$root/licencias/textos"
grep -rhoE '/usr/share/common-licenses/[A-Za-z0-9.+-]*[A-Za-z0-9]' "$root/licencias" | sort -u | while read -r text; do
    if [ -e "$text" ]; then cp -L "$text" "$root/licencias/textos/$(basename "$text").txt"; fi
done

for file in "$root"/bin/*; do patchelf --set-rpath '$ORIGIN/../lib' "$file"; done
for file in "$root"/lib/*; do patchelf --set-rpath '$ORIGIN' "$file"; done
find "$root/plugins" -name '*.so' -exec patchelf --set-rpath '$ORIGIN/../../lib' {} \;
strip --strip-unneeded "$root"/bin/* "$root"/lib/* 2>/dev/null || true
printf '[Paths]\nPrefix = ..\nPlugins = plugins\nTranslations = translations\n' > "$root/bin/qt.conf"
ln -s bin/libros "$root/libros"
ln -s share/poner-en-el-menu.sh "$root/poner-en-el-menu.sh"
ln -s share/instalar.sh "$root/instalar.sh"
tar -C "$out" -czf "$out/$name.tar.gz" "$name"
echo "$out/$name.tar.gz"

# El instalador: una cabecera que se ejecuta y, detrás, ese mismo paquete.
installer=$out/Libros-$version-instalar.run
sed -e "s/@VERSION@/$version/g" -e "s/@MAQUINA@/$(uname -m)/g" -e "s/@NOMBRE@/$name/g" \
    -e "s/@LINEA@/$(($(wc -l < "$here/cabecera.run") + 1))/" "$here/cabecera.run" > "$installer"
cat "$out/$name.tar.gz" >> "$installer"
chmod +x "$installer"
echo "$installer"
