.text
.global _start
.type _start,%function
_start:
    ldr x19, [sp]
#ifdef ALR_XSESSION
    cmp x19, #2
    b.lo .Linvalid
    cmp x19, #3
    b.hi .Linvalid
    ldr x0, [sp, x19, lsl #3]
    bl alr_transport
    cbz w0, .Linvalid
    sub x19, x19, #1
#endif
#ifdef ALR_PARALLEL
    mov x0, x19
    bl alr_team
    b .Lexit
.size _start, .-_start

.global alr_spawn
.type alr_spawn,%function
alr_spawn:
    mov x8, #220
    svc #0
    cbz x0, .Lchild
    ret
.Lchild:
    mrs x9, tpidr_el0
    ldr x9, [x9, #8]
    cbnz x9, .Lvalidate
    mov x29, xzr
    bl alr_process
    mov x0, xzr
    b .Lexit
#else
    adr x20, __state_begin
    adrp x21, __state_end
    add x21, x21, :lo12:__state_end
    cmp x19, #2
    b.eq .Lrestore
    cmp x19, #1
    b.eq .Lstart
    cmp x19, #3
    b.ne .Linvalid
.Lstart:
    mov sp, x21
    mov x29, xzr
    sub sp, sp, #16
    mov x1, sp
    mov x2, #8
    mov x8, #63
    bl .Lstream
    ldr x0, [sp], #16
    cmp x19, #1
    cset w1, eq
    bl alr_main
    b .Lexit
.Lrestore:
    mov x1, x20
    sub x2, x21, x20
    mov x8, #63
    bl .Lstream
    ldr x9, [x20]
    tst x9, #15
    b.ne .Linvalid
    adrp x10, __stack_begin
    add x10, x10, :lo12:__stack_begin
    cmp x9, x10
    b.lo .Linvalid
    sub x10, x21, #176
    cmp x9, x10
    b.hi .Linvalid
#endif
.Lvalidate:
    ldr x10, [x9, #88]
    tst x10, #3
    b.ne .Linvalid
    adr x11, __text_begin
    cmp x10, x11
    b.lo .Linvalid
    adr x11, __text_end
    cmp x10, x11
    b.hs .Linvalid
    mov sp, x9
    ldp x19, x20, [sp]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    ldp d8, d9, [sp, #96]
    ldp d10, d11, [sp, #112]
    ldp d12, d13, [sp, #128]
    ldp d14, d15, [sp, #144]
    ldp x9, x10, [sp, #160]
    msr fpcr, x9
    msr fpsr, x10
    add sp, sp, #176
    ret
#ifdef ALR_PARALLEL
.size alr_spawn, .-alr_spawn
#else
.size _start, .-_start
#endif

.global alr_checkpoint
.type alr_checkpoint,%function
alr_checkpoint:
    sub sp, sp, #176
    stp x19, x20, [sp]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    mrs x9, fpcr
    mrs x10, fpsr
    stp x9, x10, [sp, #160]
#ifdef ALR_PARALLEL
    mrs x1, tpidr_el0
    mov x9, sp
    str x9, [x1, #8]
    mov x0, xzr
#else
    adr x1, __state_begin
    mov x9, sp
    str x9, [x1]
    adrp x2, __state_end
    add x2, x2, :lo12:__state_end
    sub x2, x2, x1
    mov x8, #64
    bl .Lstream
    mov w0, #75
#endif
    b .Lexit
.size alr_checkpoint, .-alr_checkpoint

.global alr_write
.type alr_write,%function
alr_write:
    mov x2, x1
    mov x1, x0
    mov x8, #64
.Lstream:
    cmp x8, #64
    cset x0, eq
    svc #0
    cmn x0, #4
    b.eq .Lstream
    cmp x0, #0
    b.le .Linvalid
    add x1, x1, x0
    subs x2, x2, x0
    b.ne .Lstream
    ret
.Linvalid:
    mov w0, #74
#ifdef ALR_PARALLEL
    mov x8, #94
    svc #0
#endif
.Lexit:
    mov x8, #93
    svc #0
    brk #0
.size alr_write, .-alr_write

.global alr_pid
.type alr_pid,%function
alr_pid:
    mov x8, #172
    svc #0
    ret
.size alr_pid, .-alr_pid
.section .note.GNU-stack,"",%progbits
