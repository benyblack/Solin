# TinyCC for Solin

Solin's kernel and user SDK C compiler modes use TinyCC by Fabrice Bellard and its contributors. The vendored sources come from [TinyCC 0.9.28rc, revision `79ba990875c3c316f8cd06672896063e38f40887`](https://github.com/TinyCC/tinycc/tree/79ba990875c3c316f8cd06672896063e38f40887). See [COPYING](COPYING) and the notices in the source files for license terms.

The Solin configuration produces AArch64 relocatable ELF objects for static linking. It uses direct addresses, the freestanding C11 predefinitions, and the guest's `/include` directory. Native programs can use AArch64 floating-point arithmetic. The compiler uses musl to parse floating-point literals. The kernel sources use integer arithmetic. Inline assembly and host-dependent date and time macros are disabled. Solin supplies the C driver, file and memory adapters, and error-return assembly in the parent directory.

The adapted upstream files are `arm64-gen.c`, `libtcc.c`, `tcc.h`, `tccelf.c`, `tccgen.c`, and `tccpp.c`. `config.h` is Solin's build configuration.

## Rebuild or relink

From the Solin source checkout, `docker build --platform linux/arm64 --target user .` rebuilds the compiler from the vendored TinyCC and Solin adapter sources. To use a modified TinyCC, edit the vendored files before building. [build-kcc.sh](../build-kcc.sh) compiles `tinycc/libtcc.c` into `libtcc.o` and links that object into `kcc.elf`. Run `sh build-kcc.sh /path/to/libtcc.o` in the user build stage to link a replacement AArch64 object built with the same configuration. The user stage of the [Dockerfile](../../Dockerfile) provides the flags, linker script, and freestanding memory routines.
