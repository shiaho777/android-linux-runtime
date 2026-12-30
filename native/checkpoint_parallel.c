#include <stdint.h>
#include <linux/futex.h>
#include <linux/sched.h>
#include <asm/unistd.h>

enum { THREADS = 4, SIDE = 256, PASSES = 8, SPLIT = 3, STACK = 65536 };
struct worker {
    int tid;
    int index;
    uintptr_t saved;
    uint64_t digest;
    int trace[PASSES];
};

extern unsigned char __state_begin[], __state_end[], __stack_begin[];
extern void alr_checkpoint(void);
extern void alr_write(const void *, unsigned long);
extern long alr_spawn(long, void *, int *, struct worker *, int *);
extern int alr_pid(void);

static struct worker team[THREADS];
static unsigned arrivals, epoch;
static int initial, pause_at_split;
static unsigned char frame[2][SIDE][SIDE];

#ifdef ALR_XSESSION
extern int alr_main(uint64_t, int);
static uint64_t session;
static int gate, contenders, completed;
#endif

static long call(long number, long a, long b, long c) {
    register long op asm("x8") = number;
    register long x asm("x0") = a;
    register long y asm("x1") = b;
    register long z asm("x2") = c;
    register long timeout asm("x3") = 0;
    asm volatile("svc #0" : "+r"(x) : "r"(op), "r"(y), "r"(z), "r"(timeout) : "memory", "cc");
    return x;
}

static void fail(void) {
    call(__NR_exit_group, 74, 0, 0);
    __builtin_unreachable();
}

static void wait_value(void *addr, int expected, int private) {
    long result = call(__NR_futex, (long)addr, private ? FUTEX_WAIT_PRIVATE : FUTEX_WAIT, expected);
    if (result && result != -11 && result != -4) fail();
}

static void synchronize(unsigned pass) {
    if (__atomic_fetch_add(&arrivals, 1, __ATOMIC_ACQ_REL) == THREADS - 1) {
        __atomic_store_n(&arrivals, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&epoch, pass + 1, __ATOMIC_RELEASE);
        if (call(__NR_futex, (long)&epoch, FUTEX_WAKE_PRIVATE, THREADS) < 0) fail();
    } else {
        while (__atomic_load_n(&epoch, __ATOMIC_ACQUIRE) == pass) wait_value(&epoch, pass, 1);
    }
}

static struct worker *current(void) {
    struct worker *worker;
    asm volatile("mrs %0, tpidr_el0" : "=r"(worker));
    return worker;
}

void alr_process(void) {
    struct worker *worker = current();
    int index = worker->index;
    volatile int history[PASSES];
    uint64_t digest = worker->digest;
    for (int pass = 0; pass < PASSES; pass++) {
        if (worker != current() || worker->digest != digest) fail();
        history[pass] = call(__NR_gettid, 0, 0, 0);
        if (history[pass] != worker->tid) fail();
        unsigned char (*src)[SIDE] = frame[pass & 1];
        unsigned char (*dst)[SIDE] = frame[1 - (pass & 1)];
        for (int y = 1 + index; y < SIDE - 1; y += THREADS)
            for (int x = 1; x < SIDE - 1; x++) {
                int pixel = (4 * src[y][x] + src[y-1][x] + src[y+1][x] + src[y][x-1] + src[y][x+1]) / 8;
                dst[y][x] = pixel;
                digest = digest * 257 + pixel;
            }
        worker->digest = digest;
#ifdef ALR_XSESSION
        if (pass == 0 && index == 0) __atomic_store_n(&gate, history[0], __ATOMIC_RELEASE);
        if (pass + 1 == SPLIT && index) {
            if (__atomic_load_n(&gate, __ATOMIC_ACQUIRE) <= 0) fail();
            __atomic_add_fetch(&contenders, 1, __ATOMIC_ACQ_REL);
        }
#endif
        synchronize(pass);
        if (pause_at_split && pass + 1 == SPLIT) {
#ifdef ALR_XSESSION
            if (index == 0) {
                if (alr_main(session, 1)) fail();
                int old = history[0];
                int next = call(__NR_gettid, 0, 0, 0);
                if (next != current()->tid || contenders != THREADS - 1 ||
                    !__atomic_compare_exchange_n(&gate, &old, next, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) fail();
                __atomic_store_n(&gate, 0, __ATOMIC_RELEASE);
                if (call(__NR_futex, (long)&gate, FUTEX_WAKE_PRIVATE, THREADS) < 0) fail();
            } else {
                alr_checkpoint();
                int owner;
                while ((owner = __atomic_load_n(&gate, __ATOMIC_ACQUIRE))) wait_value(&gate, owner, 1);
                __atomic_add_fetch(&completed, 1, __ATOMIC_ACQ_REL);
            }
#else
            alr_checkpoint();
#endif
        }
    }
    for (int pass = 0; pass < PASSES; pass++) worker->trace[pass] = history[pass];
}

static void read_all(unsigned char *data, long size) {
    while (size) {
        long count = call(__NR_read, 0, (long)data, size);
        if (count == -4) continue;
        if (count <= 0) fail();
        data += count;
        size -= count;
    }
}

int alr_team(int argc) {
    long size = (uintptr_t)__state_end - (uintptr_t)__state_begin;
    if (argc == 2) {
        read_all(__state_begin, size);
        if (initial <= 0 || epoch != SPLIT || arrivals || pause_at_split != 1) fail();
    } else {
        if (argc != 1 && argc != 3) fail();
        uint64_t seed;
        read_all((unsigned char *)&seed, sizeof seed);
#ifdef ALR_XSESSION
        session = seed;
#endif
        initial = alr_pid();
        pause_at_split = argc == 1;
        for (unsigned y = 0; y < SIDE; y++)
            for (unsigned x = 0; x < SIDE; x++)
                frame[0][y][x] = (uint8_t)((x * y + x + y * 3) ^ (seed >> ((x & 7) * 8)));
        for (int i = 0; i < THREADS; i++) {
            team[i].index = i;
            team[i].digest = seed + i;
        }
    }
#ifdef ALR_XSESSION
    if (argc == 2 && (gate <= 0 || contenders != THREADS - 1 || completed)) fail();
#endif
    for (int i = 0; i < THREADS; i++) {
        struct worker *w = &team[i];
        uintptr_t base = (uintptr_t)__stack_begin + i * STACK;
        if (w->index != i || w->tid || (argc == 2 && (w->saved < base ||
                w->saved > base + STACK - 176 || (w->saved & 15)))) fail();
    }
    long flags = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
                 CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID;
    for (int i = 0; i < THREADS; i++) {
        struct worker *w = &team[i];
        if (alr_spawn(flags, __stack_begin + (i+1)*STACK, &w->tid, w, &w->tid) <= 0) fail();
    }
    for (int i = 0; i < THREADS; i++) {
        int tid;
        while ((tid = __atomic_load_n(&team[i].tid, __ATOMIC_ACQUIRE))) wait_value(&team[i].tid, tid, 0);
    }
    if (argc == 1) {
        if (epoch != SPLIT || arrivals) fail();
        alr_write(__state_begin, size);
        return 75;
    }
    if (epoch != PASSES || arrivals) fail();
#ifdef ALR_XSESSION
    if (gate || completed != THREADS - 1) fail();
#endif
    alr_write(&initial, sizeof initial);
    for (int i = 0; i < THREADS; i++) {
        alr_write(team[i].trace, sizeof team[i].trace);
        alr_write(&team[i].digest, sizeof team[i].digest);
    }
    alr_write(frame[0], sizeof frame[0]);
    return 0;
}
