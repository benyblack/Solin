#include "process_abi.h"

ENTRY(_start)
PHDRS { program PT_LOAD FLAGS(5); }
SECTIONS {
    . = SOLIN_USER_TEXT;
    .text : {
        KEEP(*(.text.start))
        *(.text*) *(.rodata*)
        . = ALIGN(8);
        vm_payload = .;
        LONG(0) LONG(0) LONG(0) LONG(0)
    } :program
    ASSERT(_start == SOLIN_USER_TEXT, "unexpected program entry")
    .globals : { *(.data*) *(.bss*) *(COMMON) }
    ASSERT(SIZEOF(.globals) == 0, "the compiler runtime must use the user heap")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
