.text
.global enter_elf
.type enter_elf, %function
enter_elf:
    mov sp, x0
    mov x9, x1
    mov x0, xzr
    mov x1, xzr
    mov x29, xzr
    mov x30, xzr
    msr tpidr_el0, xzr
    br x9
.size enter_elf, .-enter_elf
.section .note.GNU-stack,"",%progbits
