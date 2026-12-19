#!/usr/bin/sh

set -x

mkdir -p bin/
gcc -Wall -I/usr/include/freetype2 -lfreetype -lncurses -lasound -g -o bin/badapple src/main.c

set +x

