#!/bin/bash
# Desinstala Libros. Los libros y el catálogo no se tocan.
exec bash "$(dirname "$(readlink -f "$0")")/instalar.sh" --quitar
