#ifndef ALR_GLIBC_CHECKPOINT_H
#define ALR_GLIBC_CHECKPOINT_H

#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stddef.h>

struct alr_address {
    uintptr_t image;
    uintptr_t offset;
    uint64_t layout;
};

struct alr_thread_state {
    sigset_t mask;
    int saved_errno;
    int cancel_state;
    int cancel_type;
    uint64_t fpcr;
    uint64_t fpsr;
    uintptr_t key_offset;
};

struct alr_interruption {
    uintptr_t offset;
    uint64_t value, remaining, nzcv, depth;
    uint64_t vectors[4];
    uint32_t fpsr, fpcr;
};

int alr_stream_signal(struct alr_interruption *, void *, int);
uint64_t alr_stream(uint64_t, uint64_t, _Atomic int *, int, unsigned, uint64_t *);

enum alr_storage { ALR_HEAP, ALR_PRIVATE, ALR_SAME_MAPPING, ALR_SAME_MALLOC };
struct alr_span {
    void *base;
    size_t bytes;
    enum alr_storage storage;
};

struct alr_link {
    size_t span, offset;
};

size_t alr_pack(const struct alr_span *, size_t, unsigned char *, size_t);
int alr_unpack(struct alr_span *, size_t, const struct alr_link *, size_t, const unsigned char *, size_t);

struct alr_cursor {
    uint64_t ordinal;
    uint64_t value;
};

struct alr_continuation {
    uintptr_t stack;
    uintptr_t pc;
    uint64_t value;
};

enum { ALR_DONE = 0, ALR_SUSPEND = 1, ALR_CONTINUE = 2 };
typedef int (*alr_step)(void *, struct alr_cursor *);

int alr_describe(uintptr_t, struct alr_address *);
int alr_rebind(const struct alr_address *, uintptr_t, uintptr_t *);
void *alr_region(uintptr_t, size_t);
int alr_thread_save(struct alr_thread_state *, pthread_key_t, const void *, size_t);
int alr_thread_resume(const struct alr_thread_state *, pthread_key_t, void *, size_t);
int alr_dispatch(struct alr_continuation *, void *, void *, alr_step);
extern const unsigned char alr_resume_site[];

#endif
