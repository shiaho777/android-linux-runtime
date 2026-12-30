.text
.space 4194304
.balign 4096
.global answer
.type answer, %function
answer:
    mov w0, #42
    ret
.size answer, . - answer
.ascii "ALR verity page fixture v1"
.space 4194304
