ENTRY(_start)
MEMORY {
    code (rx) : ORIGIN = 0x40200000, LENGTH = 64K
    scratch (rw) : ORIGIN = 0x40800000, LENGTH = 5M
}
PHDRS {
    text PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}
SECTIONS {
    .text : { KEEP(*(.text.boot)) *(.text*) } > code :text
    .rodata : { *(.rodata*) } > code :text
    .data : { *(.data*) } > scratch :data
    .bss (NOLOAD) : ALIGN(4096) {
        __bss_start = .;
        *(.bss*) *(COMMON)
        . = ALIGN(16);
        __bss_end = .;
        . += 16K;
        __stack_top = .;
    } > scratch :data
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
