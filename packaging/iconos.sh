#!/bin/bash
# Saca del dibujo (app/icons/libros.svg) los PNG y el .ico, que van en el repositorio para que
# compilar no necesite estas herramientas: rsvg-convert e ImageMagick.
set -euo pipefail
cd "$(dirname "$0")/../app/icons"
sizes='16 24 32 48 64 128 256'
for size in $sizes; do
    rsvg-convert -w "$size" -h "$size" libros.svg -o "libros-$size.png"
done
magick $(printf 'libros-%s.png ' $sizes) libros.ico
