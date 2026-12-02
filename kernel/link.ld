ENTRY(_start)
MEMORY {
    ram (rwx) : ORIGIN = 0x40080000, LENGTH = 1536K
}
PHDRS {
    code PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}
SECTIONS {
    .text : { KEEP(*(.text.boot)) *(.text*) } > ram :code
    .rodata : { *(.rodata*) } > ram :code
    .data ALIGN(4096) : { *(.data*) } > ram :data
    .bss ALIGN(4096) (NOLOAD) : {
        __bss_start = .;
        *(.bss*) *(COMMON)
        . = ALIGN(16);
        __bss_end = .;
        . += 16K;
        __stack_top = .;
    } > ram :data
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
