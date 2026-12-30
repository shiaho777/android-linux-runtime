#pragma once
#include <stdint.h>
#include <stddef.h>

struct child_registers {
    uint64_t tid;
    uint64_t x[31], sp, pc, pstate;
    uint64_t tls, blocked;
    uint64_t vectors[64];
    uint32_t fpsr, fpcr;
    uint64_t reserved;
};

_Static_assert(sizeof(struct child_registers) == 824, "ARM64 thread record");

_Static_assert(offsetof(struct child_registers, sp) == 256, "ARM64 SP offset");
_Static_assert(offsetof(struct child_registers, tls) == 280, "ARM64 TLS offset");
_Static_assert(offsetof(struct child_registers, vectors) == 296, "ARM64 vector offset");
_Static_assert(offsetof(struct child_registers, fpsr) == 808, "ARM64 FPSR offset");
