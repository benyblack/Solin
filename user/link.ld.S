#include "user_abi.h"
ENTRY(_start)
PHDRS { program PT_LOAD FLAGS(5); }
SECTIONS {
    . = SOLIN_USER_TEXT;
    .text : { KEEP(*(.text.start)) *(.text*) *(.rodata*) } :program
    ASSERT(_start == SOLIN_USER_TEXT, "unexpected program entry")
    ASSERT(SIZEOF(.text) <= SOLIN_PAGE_SIZE, "program exceeds its read-only page")
    .globals : { *(.data*) *(.bss*) *(COMMON) }
    ASSERT(SIZEOF(.globals) == 0, "use the user stack for writable data")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
