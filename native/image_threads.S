#include <asm/unistd.h>
.text
.macro copy_vectors a,b
    ldp q\a, q\b, [x9], #32
    stp q\a, q\b, [x10], #32
.endm
.macro save_pair a,b
    stp x\a, x\b, [sp, #(16 + 8 * \a)]
.endm
.macro load_pair a,b
    ldp x\a, x\b, [x30], #16
.endm
.global alr_image_thread
.type alr_image_thread,%function
alr_image_thread:
    mov x8, #__NR_clone
    svc #0
    cbz x0, .Lchild
    ret
.Lchild:
    mov x19, x5
    mov x20, x6
    mov x9, sp
    str x9, [x20, #256]
    mrs x9, tpidr_el0
    str x9, [x20, #280]
    mov x0, #2
    add x1, x19, #288
    mov x2, xzr
    mov x3, #8
    mov x8, #__NR_rt_sigprocmask
    svc #0
    cbnz x0, .Lexit
    mov x1, xzr
    add x2, x20, #288
    svc #0
    cbnz x0, .Lexit
    add x9, x19, #296
    add x10, x20, #296
    .irp pair, "0,1", "2,3", "4,5", "6,7", "8,9", "10,11", "12,13", "14,15", "16,17", "18,19", "20,21", "22,23", "24,25", "26,27", "28,29", "30,31"
    copy_vectors \pair
    .endr
    ldr w9, [x19, #808]
    ldr w10, [x19, #812]
    msr fpsr, x9
    msr fpcr, x10
    mrs x9, fpsr
    mrs x10, fpcr
    str w9, [x20, #808]
    str w10, [x20, #812]
    ldr x9, [x19, #272]
    msr nzcv, x9
    mrs x9, nzcv
    str x9, [x20, #272]
    sub sp, x20, #8
    add x30, x19, #8
    .irp pair, "0,1", "2,3", "4,5", "6,7", "8,9", "10,11", "12,13", "14,15", "16,17", "18,19", "20,21", "22,23", "24,25", "26,27", "28,29"
    load_pair \pair
    .endr
    ldr x30, [x30]
    .irp pair, "0,1", "2,3", "4,5", "6,7", "8,9", "10,11", "12,13", "14,15", "16,17", "18,19", "20,21", "22,23", "24,25", "26,27", "28,29"
    save_pair \pair
    .endr
    str x30, [sp, #256]
    mov x0, #1
    str x0, [sp, #8]
.Lexit:
    mov x0, xzr
    mov x8, #__NR_exit
    svc #0
    brk #0
.size alr_image_thread, .-alr_image_thread

.global _start
.type _start,%function
_start:
    mov x0, sp
    bl alr_image_main
    brk #0
.size _start, .-_start

.macro restore_vectors a,b
    ldp q\a, q\b, [x11], #32
.endm
.global alr_wait_thread
.type alr_wait_thread,%function
alr_wait_thread:
    mov x8, #__NR_clone
    svc #0
    cbz x0, .Lwait_child
    ret
.Lwait_child:
    mov x9, x6
    mov x10, x5
    mov x0, #2
    add x1, x10, #288
    mov x2, xzr
    mov x3, #8
    mov x8, #__NR_rt_sigprocmask
    svc #0
    cbnz x0, .Lexit
    add x11, x10, #296
    .irp pair, "0,1", "2,3", "4,5", "6,7", "8,9", "10,11", "12,13", "14,15", "16,17", "18,19", "20,21", "22,23", "24,25", "26,27", "28,29", "30,31"
    restore_vectors \pair
    .endr
    ldr w11, [x10, #808]
    ldr w12, [x10, #812]
    msr fpsr, x11
    msr fpcr, x12
    ldp x19, x20, [x10, #160]
    ldp x21, x22, [x10, #176]
    ldp x23, x24, [x10, #192]
    ldp x25, x26, [x10, #208]
    ldp x27, x28, [x10, #224]
    ldr x29, [x10, #240]
    ldr x11, [x10, #272]
    msr nzcv, x11
    ldr w14, [x9, #96]
    cbz w14, .Lsingle
    mov x15, sp
    ldr x12, [x9, #88]
    mov sp, x12
    mov x29, xzr
    add x13, x9, #104
    mov w16, wzr
    bl .Lframe
    str w16, [x9, #100]
    mov sp, x15
    b .Lcomplete
.Lsingle:
    bl .Lwait_kernel
.Lcomplete:
    mov x1, sp
    mrs x2, tpidr_el0
    str x0, [x9, #56]
    stp x1, x2, [x9, #64]
    mov w3, #1
    add x4, x9, #84
    stlr w3, [x4]
    b .Lexit
.Lframe:
    paciasp
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub w14, w14, #1
    cbz w14, .Linnermost
    ldr w12, [x13, x14, lsl #2]
    sub x12, x12, #16
    sub sp, sp, x12
    bl .Lframe
    b .Lreturn
.Linnermost:
    mov sp, x15
    bl .Lwait_kernel
.Lreturn:
    mov sp, x29
    ldp x29, x30, [sp], #16
    autiasp
    add w16, w16, #1
    ret
.Lwait_kernel:
    paciasp
    ldr x8, [x9]
    ldp x0, x1, [x9, #8]
    ldp x2, x3, [x9, #24]
    ldp x4, x5, [x9, #40]
    svc #0
    autiasp
    ret
.size alr_wait_thread, .-alr_wait_thread
