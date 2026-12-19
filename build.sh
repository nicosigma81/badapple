#!/usr/bin/sh

set -x

mkdir -p bin/
gcc -Wall -I/usr/include/freetype2 -lfreetype -g -o bin/gen_char_table extras/char_table_gen.c
gcc -Wall -lncurses -lasound -O3 -o bin/badapple src/main.c

set +x

