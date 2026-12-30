.text
.hidden alr_resume_site
.global alr_resume_site
.global alr_dispatch
.type alr_dispatch,%function
alr_dispatch:
    paciasp
    stp x19, x20, [sp, #-64]!
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x29, x30, [sp, #48]
    mov x19, x0
    mov x20, x2
    mov x21, x3
    mov x22, sp
    sub x1, x1, #16
    ldp x9, x10, [x19]
    cbnz x9, .Lresume
    mov sp, x1
    stp xzr, xzr, [sp]
    mov x23, xzr
    b .Lnext
.Lresume:
    cmp x9, x1
    b.ne .Lbad
    adr x11, alr_resume_site
    cmp x10, x11
    b.ne .Lbad
    ldr x23, [x19, #16]
    mov sp, x9
    br x10
alr_resume_site:
    stp xzr, xzr, [x19]
.Lnext:
    mov x0, x20
    mov x1, sp
    blr x21
    add x23, x23, #1
    cmp w0, #2
    b.eq .Lnext
    cmp w0, #1
    b.ne .Ldone
    mov x9, sp
    adr x10, alr_resume_site
    stp x9, x10, [x19]
    b .Ldone
.Lbad:
    mov w0, #-1
    b .Lreturn
.Ldone:
    str x23, [x19, #16]
.Lreturn:
    mov sp, x22
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x29, x30, [sp, #48]
    ldp x19, x20, [sp], #64
    autiasp
    ret
.size alr_dispatch, .-alr_dispatch
.section .note.GNU-stack,"",%progbits

.text
.balign 16
.global alr_stream
.hidden alr_stream
.type alr_stream,%function
alr_stream:
    sub w6, w4, #2
    cmp w6, #6
    b.ls .Lstream_valid
    mov x0, xzr
    ret
.Lstream_valid:
    mov w6, w4
.Lstream_frame:
    paciasp
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    stp x4, x5, [sp, #16]
    subs w4, w4, #1
    b.eq .Lstream_leaf
    bl .Lstream_frame
    cbz x0, .Lstream_return
    ldr x7, [sp, #16]
    ror x0, x0, #9
    add x0, x7, x0
    b .Lstream_return
.Lstream_leaf:
    mov x4, #257
    dup v0.2d, x0
    dup v1.2d, x4
    mov w5, #1
    cbnz w3, .Lpark
    stlr w5, [x2]
.global alr_stream_loop
.hidden alr_stream_loop
alr_stream_loop:
    madd x0, x0, x4, x1
    add v0.2d, v0.2d, v1.2d
    eor x0, x0, x0, lsr #17
    subs x1, x1, #1
    b.ne alr_stream_loop
.global alr_stream_end
.hidden alr_stream_end
alr_stream_end:
    umov x4, v0.d[1]
    eor x0, x0, x4
    b .Lstream_return
.Lpark:
    stlr w5, [x2]
.global alr_stream_wait
.hidden alr_stream_wait
alr_stream_wait:
    b alr_stream_wait
.global alr_stream_leave
.hidden alr_stream_leave
alr_stream_leave:
    mov x0, #0
.Lstream_return:
    ldp x4, x5, [sp, #16]
    ldr x7, [x5]
    add x7, x4, x7, lsl #4
    str x7, [x5]
    ldp x29, x30, [sp], #32
    autiasp
    ret
.size alr_stream, .-alr_stream
