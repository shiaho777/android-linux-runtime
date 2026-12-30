#include "child_registers.h"
#include <linux/futex.h>
#include <linux/sched.h>
#include <asm/unistd.h>
#include <sys/mman.h>

struct region {
    uintptr_t start;
    uint64_t size;
    uint64_t protection;
};

static struct region ranges[4096];

static long operation(long call, long a, long b, long c, long d, long e, long f) {
    register long x8 asm("x8") = call;
    register long x0 asm("x0") = a;
    register long x1 asm("x1") = b;
    register long x2 asm("x2") = c;
    register long x3 asm("x3") = d;
    register long x4 asm("x4") = e;
    register long x5 asm("x5") = f;
    asm volatile("svc 0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8) : "memory", "cc");
    return x0;
}

static int transfer(int output, void *data, uint64_t size) {
    while (size) {
        long n = operation(output ? __NR_write : __NR_read, output, (long)data, size, 0, 0, 0);
        if (n == -4) continue;
        if (n <= 0) return 0;
        data = (char *)data + n;
        size -= n;
    }
    return 1;
}

struct __attribute__((aligned(16))) observed {
    uint64_t pad;
    struct child_registers row;
    int tid;
};

static struct child_registers saved[128];
static struct observed live[128];
_Static_assert(sizeof(struct observed) % 16 == 0, "Thread stack stride");
_Static_assert(__builtin_offsetof(struct observed, row) == 8, "Thread stack anchor");

extern long alr_image_thread(long, long, int *, long, int *,
        const struct child_registers *, struct child_registers *);

static int covers(int count, uint64_t address, int mode) {
    for (int i = 0; i < count; i++) {
        const struct region *r = &ranges[i];
        if (r->protection == (uint64_t)mode && address - r->start < r->size) return 1;
    }
    return 0;
}

#include "image_step.h"

static int threads(int count, int n) {
    if (n > 128 || n < 1 || !transfer(0, saved, n * sizeof(*saved))) return 31;
    for (int i = 0; i < n; i++) {
        const struct child_registers *r = &saved[i];
        if (!r->tid || r->tid > 0x7fffffff || r->reserved || r->pc % 4 || r->sp % 16) return 32;
        if (!covers(count, r->pc, 5)) return 33;
        if (!covers(count, r->sp, 3)) return 34;
        if (!covers(count, r->tls & 0x00ffffffffffffffULL, 3)) return 35;
        for (int j = 0; j < i; j++) if (saved[j].tid == r->tid || saved[j].tls == r->tls) return 36;
    }
    long flags = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
                 CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID;
    for (int i = 0; i < n; i++) {
        struct observed *o = &live[i];
        if (alr_image_thread(flags, saved[i].sp, &o->tid, saved[i].tls, &o->tid, &saved[i], &o->row) < 0)
            return 37;
    }
    for (int i = 0; i < n; i++) {
        struct observed *o = &live[i];
        int tid;
        while ((tid = __atomic_load_n(&o->tid, __ATOMIC_ACQUIRE))) {
            long rc = operation(__NR_futex, (long)&o->tid, FUTEX_WAIT, tid, 0, 0, 0);
            if (rc && rc != -4 && rc != -11) return 38;
        }
        const struct child_registers *r = &saved[i];
        if (o->row.tid != 1 || o->row.sp != r->sp || o->row.tls != r->tls || o->row.blocked != r->blocked)
            return 39;
        if (o->row.pstate != (r->pstate & 0xf0000000) || o->row.fpsr != r->fpsr || o->row.fpcr != r->fpcr)
            return 40;
        for (int j = 0; j < 31; j++) if (o->row.x[j] != r->x[j]) return 41;
        for (int j = 0; j < 64; j++) if (o->row.vectors[j] != r->vectors[j]) return 42;
    }
    return 0;
}

static int restore(void) {
    uint64_t previous = 65536, total = 0, reserved = 0;
    int count = 0;
    while (count < 4096) {
        struct region *r = &ranges[count];
        if (!transfer(0, r, sizeof(*r))) return 21;
        if (!r->size) {
            if (!count || r->protection > 128 ||
                (r->start && (!r->protection || (r->start < 46 || r->start > 53)))) return 22;
            if (r->protection) {
                int result = threads(count, r->protection);
                if (result) return result;
            }
            if (r->start >= 47) {
                int result = restore_channel();
                if (!result && r->start >= 48) result = query_window(r->start);
                if (result) return result;
            }
            char c;
            if (operation(__NR_read, 0, (long)&c, 1, 0, 0, 0)) return 23;
            if (r->start >= 50) {
                int result = rearm_threads(count, r->protection);
                if (result) return result;
            }
            if (r->start) {
                int result = advance(count, r->protection);
                if (result) return result;
            }
            for (int i = 0; i < count; i++) {
                if (!transfer(1, &ranges[i], sizeof(*r)) ||
                    (ranges[i].protection && !transfer(1, (void *)ranges[i].start, ranges[i].size))) return 24;
            }
            return 0;
        }
        if (r->start < previous || r->start >= (1ULL << 52) || ((r->start | r->size) & 4095)) return 25;
        if (!r->protection) {
            if (r->size > (32ULL << 30) - reserved) return 25;
            reserved += r->size;
        } else if (r->size > (512ULL << 20) - total ||
            !(r->protection == 1 || r->protection == 3 || r->protection == 5)) return 25;
        long address = operation(__NR_mmap, r->start, r->size, r->protection ? PROT_READ | PROT_WRITE : PROT_NONE,
            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (address != (long)r->start) return address == -17 ? 26 : 27;
        if (r->protection) {
            if (!transfer(0, (void *)r->start, r->size)) return 28;
            if (operation(__NR_mprotect, address, r->size, PROT_READ, 0, 0, 0)) return 29;
            total += r->size;
        }
        previous = r->start + r->size;
        ++count;
    }
    return 30;
}

__attribute__((noreturn)) void alr_image_main(const unsigned long *stack) {
    const unsigned long *aux = stack + stack[0] + 2;
    while (*aux) ++aux;
    for (++aux; aux[0]; aux += 2)
        if (aux[0] == AT_HWCAP) pac_available = !!(aux[1] & HWCAP_PACA);
    operation(__NR_exit_group, restore(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
