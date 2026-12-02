ENTRY(_start)
MEMORY {
    boot (rx) : ORIGIN = 0x40080000, LENGTH = 1536K
    ram (rw) : ORIGIN = 0x40400000, LENGTH = 4M
}
PHDRS {
    code PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}
SECTIONS {
    .text : { KEEP(*(.text.boot)) *(.text*) } > boot :code
    .rodata : { *(.rodata*) } > boot :code
    __kernel_code_end = .;
    __kernel_data_base = ORIGIN(ram);
    .data : ALIGN(4096) { *(.data*) } > ram :data
    .bss (NOLOAD) : ALIGN(4096) {
        __bss_start = .;
        *(.bss*) *(COMMON)
        . = ALIGN(16);
        __bss_end = .;
        . += 16K;
        __stack_top = .;
    } > ram :data
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
