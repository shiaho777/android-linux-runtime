ENTRY(_start)
PHDRS {
    code PT_LOAD FILEHDR PHDRS FLAGS(5);
    state PT_LOAD FLAGS(6);
    stack PT_GNU_STACK FLAGS(6);
}
SECTIONS {
    . = 0x400000 + SIZEOF_HEADERS;
    .text : {
        __text_begin = .;
        *(.text .text.*)
        __text_end = .;
    } :code
    .rodata : { *(.rodata .rodata.*) } :code
    . = ALIGN(65536);
    .data : {
        __state_begin = .;
        QUAD(0)
        *(.data .data.*)
    } :state
    .bss (NOLOAD) : {
        *(.bss .bss.* COMMON)
        . = ALIGN(16);
        __stack_begin = .;
        . += 262144;
        __state_end = .;
    } :state
    ASSERT(__state_end - __state_begin <= 4194304, "process image too large")
    /DISCARD/ : { *(.note* .eh_frame* .comment) }
}
