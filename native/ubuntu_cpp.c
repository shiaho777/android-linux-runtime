#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <link.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <wchar.h>

extern void arc4random_buf(void *, size_t);

uint32_t arc4random(void) {
    uint32_t value;
    arc4random_buf(&value, sizeof value);
    return value;
}

wchar_t *__wmemcpy_chk(wchar_t *dest, const wchar_t *source, size_t count, size_t capacity) {
    if (count > capacity) abort();
    return count ? wmemcpy(dest, source, count) : dest;
}

wchar_t *__wmemset_chk(wchar_t *dest, wchar_t value, size_t count, size_t capacity) {
    if (count > capacity) abort();
    return count ? wmemset(dest, value, count) : dest;
}

size_t __mbsrtowcs_chk(wchar_t *dest, const char **source, size_t count, mbstate_t *state, size_t capacity) {
    if (dest && count > capacity) abort();
    return mbsrtowcs(dest, source, count, state);
}

int pthread_attr_setaffinity_np(pthread_attr_t *attr, size_t bytes, const cpu_set_t *mask) {
    (void)attr;
    (void)bytes;
    (void)mask;
    return ENOTSUP;
}

int pthread_cond_clockwait(pthread_cond_t *cond, pthread_mutex_t *mutex, clockid_t clock, const struct timespec *deadline) {
    if (clock == CLOCK_REALTIME) return pthread_cond_timedwait(cond, mutex, deadline);
    if (clock != CLOCK_MONOTONIC || deadline->tv_nsec < 0 || deadline->tv_nsec >= 1000000000) return EINVAL;
    struct timespec now, real;
    if (clock_gettime(clock, &now) || clock_gettime(CLOCK_REALTIME, &real)) return errno;
    real.tv_nsec += deadline->tv_nsec - now.tv_nsec;
    real.tv_sec -= now.tv_sec;
    if (real.tv_nsec >= 1000000000) {
        real.tv_sec++;
        real.tv_nsec -= 1000000000;
    } else if (real.tv_nsec < 0) {
        real.tv_sec--;
        real.tv_nsec += 1000000000;
    }
    if (__builtin_add_overflow(real.tv_sec, deadline->tv_sec, &real.tv_sec)) return EOVERFLOW;
    return pthread_cond_timedwait(cond, mutex, &real);
}

struct object_info {
    uint64_t flags;
    uintptr_t start, end;
    struct link_map *map;
    uintptr_t frame;
    uint64_t extra[7];
};

struct lookup {
    uintptr_t pc;
    struct object_info *out;
};

static int search(struct dl_phdr_info *info, size_t size, void *opaque) {
    (void)size;
    struct lookup *query = opaque;
    struct object_info found = {.start = UINTPTR_MAX};
    int contains = 0;
    for (size_t i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = info->dlpi_phdr + i;
        uintptr_t start = info->dlpi_addr + ph->p_vaddr;
        if (ph->p_type == PT_GNU_EH_FRAME) found.frame = start;
        if (ph->p_type != PT_LOAD) continue;
        uintptr_t end = start + ph->p_memsz;
        if (start < found.start) found.start = start;
        if (end > found.end) found.end = end;
        if (start <= query->pc && query->pc < end) contains = 1;
    }
    if (!contains) return 0;
    *query->out = found;
    return 1;
}

int _dl_find_object(void *address, struct object_info *out) {
    struct lookup query = {(uintptr_t)address, out};
    return dl_iterate_phdr(search, &query) ? 0 : -1;
}
