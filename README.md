# Bad Apple

Bad Apple in the terminal. Currently only works on linux.

## Usage

```shell
$ ./build.sh
```
```shell
$ ./bin/badapple
```

You can also modify the file `src/char_table.c` in order to change the mapping
between 8-bit grayscale values and ASCII characters. A utility to generate this
table with the default mapping is also included, and can be run using

```shell
$ ./bin/gen_char_table src/char_table.c
```

