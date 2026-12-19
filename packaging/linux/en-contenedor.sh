#!/bin/bash
# Compila y empaqueta dentro de un contenedor de Debian 12, la distribución más antigua que se
# admite (Qt 6.4, biblioteca de C 2.36):
#
#   docker run --rm -v "$PWD":/src:ro -v "$PWD/salida":/out debian:12 \
#       bash /src/packaging/linux/en-contenedor.sh <versión>
set -euo pipefail
version=$1
export DEBIAN_FRONTEND=noninteractive QT_QPA_PLATFORM=offscreen LC_ALL=C.UTF-8
apt-get update -qq
apt-get install -y -qq qt6-base-dev qt6-tools-dev qt6-tools-dev-tools qt6-l10n-tools qt6-translations-l10n qt6-wayland \
    qt6-image-formats-plugins libqt6sql6-sqlite zlib1g-dev cmake ninja-build g++ patchelf file binutils > /dev/null
mkdir /w
cd /src
tar --exclude=./.git --exclude='./build*' --exclude=./salida -cf - . | tar -C /w -xf -
cd /w
cmake -S . -B b -G Ninja -DCMAKE_BUILD_TYPE=Release -DLIBROS_BUILD_TESTS=ON
cmake --build b
ctest --test-dir b --output-on-failure
packaging/linux/empaquetar.sh b /out "$version"
