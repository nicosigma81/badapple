# Bad Apple

Bad Apple in the terminal. Currently only works on linux.

## Usage

Build and run the executable

```shell
$ ./build.sh
$ ./bin/badapple
```

You can also modify the file `src/char_table.c` in order to change the mapping
between 8-bit grayscale values and ASCII characters. A utility to generate this
table with the default mapping is also included, and can be run using

```shell
$ ./bin/gen_char_table src/char_table.c
```

### Dependencies

The main executable depends on `ncurses`, and it runs `ffmpeg`. The utility to
build the character table depends on `freetype2`, and looks for 
`/usr/share/fonts/TTF/JetBrainsMono-Regular.ttf` by defualt; this can be 
changed by modifying the `FONT_PATH` macro.

