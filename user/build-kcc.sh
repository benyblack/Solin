#!/bin/sh
# Run from the user build directory, with link.ld preprocessed and /programs created.
set -eu

object=${1:-tinycc/libtcc.o}
if [ "$#" -eq 0 ]; then
    gcc $CFLAGS -std=gnu11 -w -DNDEBUG -ffunction-sections -fdata-sections \
        -c tinycc/libtcc.c -o "$object"
fi
gcc $CFLAGS -ffunction-sections -fdata-sections $LDFLAGS \
    -Wl,-T,link.ld,--gc-sections start.S kcc_start.S kcc.c kcc_runtime.c \
    memory.c "$object" -o /programs/kcc.elf
