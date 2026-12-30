#define _GNU_SOURCE
#include "glibc_checkpoint.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <link.h>
#include <malloc.h>
#include <ucontext.h>
#include <asm/sigcontext.h>
#include <sys/mman.h>
#include <unistd.h>

struct query {
    uintptr_t pointer;
    struct alr_address *record;
};

static int describe(struct dl_phdr_info *object, size_t size, void *context) {
    (void)size;
    struct query *query = context;
    if (object->dlpi_addr > query->pointer) return 0;
    uintptr_t offset = query->pointer - object->dlpi_addr;
    int valid = 0;
    uint64_t layout = 0;
    for (int i = 0; i < object->dlpi_phnum; i++) {
        const ElfW(Phdr) *segment = object->dlpi_phdr + i;
        if (segment->p_type != PT_LOAD) continue;
        layout = (layout * 257 + segment->p_vaddr) * 257 + segment->p_filesz;
        layout = (layout * 257 + segment->p_memsz) * 257 + segment->p_flags;
        if ((segment->p_flags & (PF_X | PF_W)) == PF_X && offset >= segment->p_vaddr &&
            offset - segment->p_vaddr < segment->p_filesz) valid++;
    }
    if (valid != 1) return 0;
    *query->record = (struct alr_address){object->dlpi_addr, offset, layout};
    return 1;
}

int alr_describe(uintptr_t pointer, struct alr_address *record) {
    struct query lookup = {pointer, record};
    return !(pointer & 3) && dl_iterate_phdr(describe, &lookup) == 1;
}

int alr_rebind(const struct alr_address *saved, uintptr_t known, uintptr_t *target) {
    struct alr_address now;
    if (!alr_describe(known, &now) || now.layout != saved->layout ||
        now.offset != saved->offset || saved->image > UINTPTR_MAX - saved->offset ||
        *target != saved->image + saved->offset) return 0;
    *target = known;
    return 1;
}

enum { MAX_REGION = 4 << 20 };

void *alr_region(uintptr_t address, size_t length) {
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || !length || length > MAX_REGION || address % page || address > UINTPTR_MAX - length)
        return NULL;
    void *p = mmap((void *)address, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return NULL;
    if (!address || p == (void *)address) return p;
    munmap(p, length);
    return NULL;
}

int alr_thread_save(struct alr_thread_state *state, pthread_key_t key, const void *base, size_t size) {
    state->saved_errno = errno;
    uintptr_t value = (uintptr_t)pthread_getspecific(key);
    if (value < (uintptr_t)base || value - (uintptr_t)base >= size) return 0;
    state->key_offset = value - (uintptr_t)base;
    asm volatile("mrs %0, fpcr" : "=r"(state->fpcr));
    asm volatile("mrs %0, fpsr" : "=r"(state->fpsr));
    if (pthread_sigmask(SIG_SETMASK, NULL, &state->mask) ||
        pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &state->cancel_state) ||
        pthread_setcanceltype(PTHREAD_CANCEL_DEFERRED, &state->cancel_type)) return 0;
    return 1;
}

int alr_thread_resume(const struct alr_thread_state *state, pthread_key_t key, void *base, size_t size) {
    if (state->key_offset >= size || state->cancel_type != PTHREAD_CANCEL_DEFERRED ||
        pthread_setspecific(key, (char *)base + state->key_offset) ||
        pthread_sigmask(SIG_SETMASK, &state->mask, NULL) ||
        pthread_setcanceltype(state->cancel_type, NULL) ||
        pthread_setcancelstate(state->cancel_state, NULL)) return 0;
    asm volatile("msr fpcr, %0" :: "r"(state->fpcr));
    asm volatile("msr fpsr, %0" :: "r"(state->fpsr));
    errno = state->saved_errno;
    return 1;
}

extern const unsigned char alr_stream_loop[], alr_stream_end[], alr_stream_wait[], alr_stream_leave[];

int alr_stream_signal(struct alr_interruption *saved, void *context, int restore) {
    mcontext_t *m = &((ucontext_t *)context)->uc_mcontext;
    uintptr_t start = (uintptr_t)alr_stream_loop;
    size_t size = (uintptr_t)alr_stream_end - start;
    unsigned char *area = m->__reserved;
    size_t left = sizeof m->__reserved;
    struct fpsimd_context *fp = NULL;
    while (left >= sizeof(struct _aarch64_ctx)) {
        struct _aarch64_ctx *header = (void *)area;
        if (!header->magic) break;
        if (header->size < 16 || header->size % 16 || header->size > left) return 0;
        if (header->magic == FPSIMD_MAGIC && header->size == sizeof *fp) fp = (void *)area;
        area += header->size;
        left -= header->size;
    }
    if (!fp || (m->sp & 15) || m->regs[29] != m->sp || m->regs[6] < 2 || m->regs[6] > 8 ||
        m->regs[4] != 257) return 0;
    if (!restore) {
        if (m->pc < start || m->pc - start >= size || m->pc % 4) return 0;
        saved->offset = m->pc - start;
        saved->depth = m->regs[6];
        saved->value = m->regs[0];
        saved->remaining = m->regs[1];
        saved->nzcv = m->pstate & 0xf0000000ul;
        memcpy(saved->vectors, fp->vregs, sizeof saved->vectors);
        saved->fpsr = fp->fpsr;
        saved->fpcr = fp->fpcr;
        m->pc = (uintptr_t)alr_stream_leave;
    } else {
        if (m->pc != (uintptr_t)alr_stream_wait || saved->offset >= size ||
            saved->offset % 4 || saved->depth != m->regs[6] || (saved->nzcv & ~0xf0000000ul) ||
            !saved->remaining || saved->remaining >= m->regs[1]) return 0;
        m->regs[0] = saved->value;
        m->regs[1] = saved->remaining;
        m->pstate = (m->pstate & ~0xf0000000ul) | (saved->nzcv & 0xf0000000ul);
        memcpy(fp->vregs, saved->vectors, 2 * sizeof fp->vregs[0]);
        fp->fpsr = saved->fpsr;
        fp->fpcr = saved->fpcr;
        m->pc = start + saved->offset;
    }
    return 1;
}

static int private_span(enum alr_storage kind) {
    return kind == ALR_PRIVATE || kind == ALR_SAME_MAPPING;
}

static size_t mapped_malloc_size(void *ptr, size_t bytes) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    size_t head = 2 * sizeof(size_t);
    if (page < 4096 || page > 65536 || (uintptr_t)ptr % page != head) return 0;
    size_t available = malloc_usable_size(ptr);
    if (available < bytes || available - bytes >= page || (available + head) % page) return 0;
    size_t info[2];
    memcpy(info, (unsigned char *)ptr - head, head);
    if (info[0] || info[1] != ((available + head) | 2u)) return 0;
    return available + head;
}

static void *same_malloc(uintptr_t target, size_t bytes) {
    size_t head = 2 * sizeof(size_t);
    if (target <= head || bytes < (256u << 10)) return NULL;
    void *ptr = malloc(bytes);
    if (!ptr) return NULL;
    size_t length = mapped_malloc_size(ptr, bytes);
    if (length && target == (uintptr_t)ptr) return memset(ptr, 0, bytes);
    void *hole = length ? alr_region(target - head, length) : NULL;
    if (!hole || mremap((unsigned char *)ptr - head, length, length,
                        MREMAP_MAYMOVE | MREMAP_FIXED, hole) == MAP_FAILED) {
        if (hole) munmap(hole, length);
        free(ptr);
        return NULL;
    }
    return memset((unsigned char *)hole + head, 0, bytes);
}

enum { MAX_SPANS = 256, MAX_BYTES = 16 << 20, CHUNK = 16384 };

static int valid_spans(const struct alr_span *spans, size_t count, int saving) {
    if (!spans || !count || count > MAX_SPANS) return 0;
    size_t total = 0;
    for (size_t i = 0; i < count; i++) {
        const struct alr_span *s = spans + i;
        if (!!s->base != saving || !s->bytes || s->bytes > MAX_BYTES - total ||
            (private_span(s->storage) && s->bytes > MAX_REGION) ||
            (s->storage == ALR_SAME_MALLOC && (s->bytes < (256u << 10) || s->bytes > MAX_REGION - 65536 ||
                (saving && !mapped_malloc_size(s->base, s->bytes)))) ||
            (!private_span(s->storage) && s->storage != ALR_HEAP && s->storage != ALR_SAME_MALLOC)) return 0;
        total += s->bytes;
    }
    return 1;
}

static int distinct_span(const struct alr_span *spans, const uintptr_t *old, size_t i) {
    if (!old[i] || old[i] > UINTPTR_MAX - spans[i].bytes) return 0;
    for (size_t j = 0; j < i; ++j)
        if (old[i] < old[j] + spans[j].bytes && old[j] < old[i] + spans[i].bytes) return 0;
    return 1;
}

size_t alr_pack(const struct alr_span *spans, size_t count, unsigned char *output, size_t limit) {
    static const unsigned char zero[CHUNK];
    if (!output || !valid_spans(spans, count, 1)) return 0;
    size_t used = 0;
    uintptr_t old[MAX_SPANS];
    for (size_t i = 0; i < count; ++i) {
        old[i] = (uintptr_t)spans[i].base;
        if (!distinct_span(spans, old, i) || limit - used < sizeof(uintptr_t)) return 0;
        memcpy(output + used, &old[i], sizeof(uintptr_t));
        used += sizeof(uintptr_t);
        for (size_t start = 0; start < spans[i].bytes; start += CHUNK) {
            size_t n = spans[i].bytes - start;
            if (n > CHUNK) n = CHUNK;
            const unsigned char *data = (unsigned char *)spans[i].base + start;
            int present = memcmp(data, zero, n) != 0;
            if (limit - used < 1 + (present ? n : 0)) return 0;
            output[used++] = present;
            if (present) {
                memcpy(output + used, data, n);
                used += n;
            }
        }
    }
    return used;
}

int alr_unpack(struct alr_span *spans, size_t count, const struct alr_link *links, size_t nlinks,
               const unsigned char *input, size_t length) {
    if (!input || !valid_spans(spans, count, 0) || (nlinks && !links) || nlinks > 65536) return 0;
    uintptr_t old[MAX_SPANS];
    void *fresh[MAX_SPANS] = {0};
    for (size_t i = 0; i < count; ++i) {
        if (length < sizeof(uintptr_t)) goto failed;
        memcpy(&old[i], input, sizeof(uintptr_t));
        if (!distinct_span(spans, old, i)) goto failed;
        input += sizeof(uintptr_t);
        length -= sizeof(uintptr_t);
        if (private_span(spans[i].storage))
            fresh[i] = alr_region(spans[i].storage == ALR_PRIVATE ? 0 : old[i], spans[i].bytes);
        else if (spans[i].storage == ALR_SAME_MALLOC)
            fresh[i] = same_malloc(old[i], spans[i].bytes);
        else fresh[i] = calloc(1, spans[i].bytes);
        if (!fresh[i]) goto failed;
        for (size_t start = 0; start < spans[i].bytes; start += CHUNK) {
            size_t n = spans[i].bytes - start;
            if (n > CHUNK) n = CHUNK;
            if (!length || *input > 1) goto failed;
            --length;
            if (!*input++) continue;
            if (length < n) goto failed;
            memcpy((unsigned char *)fresh[i] + start, input, n);
            length -= n;
            input += n;
        }
    }
    if (length) goto failed;
    for (size_t k = 0; k < nlinks; k++) {
        size_t i = links[k].span, off = links[k].offset;
        if (i >= count || off % sizeof(uintptr_t) || off >= spans[i].bytes ||
            spans[i].bytes - off < sizeof(uintptr_t) ||
            (k && (i < links[k-1].span || (i == links[k-1].span && off <= links[k-1].offset)))) goto failed;
        unsigned char *slot = (unsigned char *)fresh[i] + off;
        uintptr_t address;
        memcpy(&address, slot, sizeof address);
        if (!address) continue;
        size_t j = 0;
        while (j < count && (address < old[j] || address - old[j] >= spans[j].bytes)) ++j;
        if (j == count) goto failed;
        address = (uintptr_t)fresh[j] + (address - old[j]);
        memcpy(slot, &address, sizeof address);
    }
    for (size_t i = 0; i < count; ++i) spans[i].base = fresh[i];
    return 1;
failed:
    for (size_t i = 0; i < count; ++i) {
        if (!fresh[i]) continue;
        if (private_span(spans[i].storage)) munmap(fresh[i], spans[i].bytes);
        else free(fresh[i]);
    }
    return 0;
}
