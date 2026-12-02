#include "process_abi.h"
ENTRY(_start)
PHDRS { program PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS {
    . = SOLIN_USER_TEXT;
    .text : { KEEP(*(.text.start)) *(.text*) *(.rodata*) } :program
    ASSERT(_start == SOLIN_USER_TEXT, "unexpected program entry")
    ASSERT(SIZEOF(.text) <= SOLIN_TEXT_SIZE, "program exceeds its code mapping")
    . = SOLIN_USER_DATA;
    .data : { *(.data*) } :data
    .bss (NOLOAD) : { *(.bss*) *(COMMON) } :data
    ASSERT(. <= SOLIN_USER_DATA + SOLIN_DATA_SIZE, "program exceeds its data mapping")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
