#!/bin/sh
# Run from the user build directory, with link.ld preprocessed and /programs created.
set -eu

object=${1:-tinycc/libtcc.o}
if [ "$#" -eq 0 ]; then
    compiler_flags=$(echo "$CFLAGS" | sed 's/-mgeneral-regs-only//')
    gcc $compiler_flags -std=gnu11 -w -DNDEBUG -ffunction-sections -fdata-sections \
        -c tinycc/libtcc.c -o "$object"
fi
gcc $CFLAGS -ffunction-sections -fdata-sections $LDFLAGS \
    -Wl,-T,link.ld,--gc-sections start.S kcc_start.S kcc.c kcc_runtime.c \
    memory.c "$object" -Wl,--start-group /usr/lib/aarch64-linux-musl/libc.a -lgcc -Wl,--end-group -o /programs/kcc.elf
