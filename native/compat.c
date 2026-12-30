#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static const char *binary(const char *s, int base, int *negative) {
    if (base && base != 2) return NULL;
    while (isspace((unsigned char)*s)) s++;
    *negative = *s == '-';
    if (*s == '-' || *s == '+') s++;
    return s[0] == '0' && (s[1] == 'b' || s[1] == 'B') && (s[2] == '0' || s[2] == '1') ? s + 2 : NULL;
}

unsigned long __isoc23_strtoul(const char *s, char **end, int base) {
    int negative;
    const char *digits = binary(s, base, &negative);
    if (!digits) return strtoul(s, end, base);
    int saved = errno;
    errno = 0;
    unsigned long n = strtoul(digits, end, 2);
    if (errno == ERANGE) return ULONG_MAX;
    errno = saved;
    return negative ? 0UL - n : n;
}

long __isoc23_strtol(const char *s, char **end, int base) {
    int negative;
    const char *digits = binary(s, base, &negative);
    if (!digits) return strtol(s, end, base);
    unsigned long n = strtoul(digits, end, 2);
    if (n > (unsigned long)LONG_MAX + negative) {
        errno = ERANGE;
        return negative ? LONG_MIN : LONG_MAX;
    }
    if (n == (unsigned long)LONG_MAX + 1) return LONG_MIN;
    return negative ? -(long)n : (long)n;
}

intmax_t __isoc23_strtoimax(const char *s, char **end, int base) {
    return __isoc23_strtol(s, end, base);
}

uintmax_t __isoc23_strtoumax(const char *s, char **end, int base) {
    return __isoc23_strtoul(s, end, base);
}

size_t __fread_unlocked_chk(void *buf, size_t capacity, size_t size, size_t count, FILE *stream) {
    if (size && count > capacity / size) abort();
    return fread_unlocked(buf, size, count, stream);
}

#include <stdarg.h>
#include <unistd.h>
#include <string.h>
#include <sys/random.h>

int __isoc23_sscanf(const char *s, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vsscanf(s, format, ap);
    va_end(ap);
    return n;
}

int __isoc23_fscanf(FILE *stream, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vfscanf(stream, format, ap);
    va_end(ap);
    return n;
}

void arc4random_buf(void *data, size_t length) {
    while (length) {
        ssize_t n = getrandom(data, length, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) abort();
        data = (char *)data + n;
        length -= (size_t)n;
    }
}

int __wctomb_chk(char *dest, wchar_t c, size_t size) {
    if (!dest) return wctomb(NULL, c);
    char temp[MB_LEN_MAX];
    int n = wctomb(temp, c);
    if (n > 0) {
        if ((size_t)n > size) abort();
        memcpy(dest, temp, n);
    }
    return n;
}

void closefrom(int low) {
    int saved = errno;
    long limit = sysconf(_SC_OPEN_MAX);
    for (long i = low > 0 ? low : 0; i < limit; i++) close((int)i);
    errno = saved;
}

int rpmatch(const char *s) {
    if (*s == 'Y' || *s == 'y') return 1;
    if (*s == 'N' || *s == 'n') return 0;
    return -1;
}

#include <locale.h>
#include <fcntl.h>
#include <sys/epoll.h>
#include <resolv.h>

long long __isoc23_strtoll(const char *s, char **end, int base) {
    return __isoc23_strtol(s, end, base);
}

unsigned long long __isoc23_strtoull(const char *s, char **end, int base) {
    return __isoc23_strtoul(s, end, base);
}

long long __isoc23_strtoll_l(const char *s, char **end, int base, locale_t locale) {
    locale_t saved = uselocale(locale);
    long long value = __isoc23_strtoll(s, end, base);
    uselocale(saved);
    return value;
}

unsigned long long __isoc23_strtoull_l(const char *s, char **end, int base, locale_t locale) {
    locale_t saved = uselocale(locale);
    unsigned long long value = __isoc23_strtoull(s, end, base);
    uselocale(saved);
    return value;
}

int __isoc23_vfscanf(FILE *stream, const char *format, va_list ap) {
    return vfscanf(stream, format, ap);
}

int __openat_2(int dir, const char *path, int flags) {
    if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) abort();
    return openat(dir, path, flags);
}

int __openat64_2(int dir, const char *path, int flags) {
    return __openat_2(dir, path, flags);
}

ssize_t __readlinkat_chk(int dir, const char *path, char *buf, size_t len, size_t capacity) {
    if (len > capacity) abort();
    return readlinkat(dir, path, buf, len);
}

int epoll_pwait2(int fd, struct epoll_event *events, int count, const struct timespec *ts, const sigset_t *mask) {
    int timeout = -1;
    if (ts) {
        if (ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000) {
            errno = EINVAL;
            return -1;
        }
        long ms = ts->tv_sec > INT_MAX / 1000 ? INT_MAX : ts->tv_sec * 1000 + (ts->tv_nsec + 999999) / 1000000;
        timeout = ms > INT_MAX ? INT_MAX : (int)ms;
    }
    return epoll_pwait(fd, events, count, timeout, mask);
}

int res_nquery(void *state, const char *domain, int class, int type, unsigned char *answer, int length) {
    (void)state;
    return res_query(domain, class, type, answer, length);
}

void *__memcpy_chk(void *dst, const void *src, size_t bytes, size_t capacity) {
    if (!bytes) return dst;
    if (bytes > capacity || !src || !dst) abort();
    return memcpy(dst, src, bytes);
}

void *__memmove_chk(void *dst, const void *src, size_t bytes, size_t capacity) {
    if (!bytes) return dst;
    if (bytes > capacity || !src || !dst) abort();
    return memmove(dst, src, bytes);
}

#include <pthread.h>

size_t __strlcpy_chk(char *dest, const char *src, size_t length, size_t capacity) {
    if (length > capacity) abort();
    return strlcpy(dest, src, length);
}

int res_nsearch(void *state, const char *domain, int class, int type, unsigned char *answer, int length) {
    (void)state;
    return res_search(domain, class, type, answer, length);
}

int pthread_rwlockattr_setkind_np(pthread_rwlockattr_t *attr, int kind) {
    if (!attr || kind < 0 || kind > 2) return EINVAL;
    return kind == 0 ? 0 : ENOTSUP;
}

struct object_stack {
    long size;
    void *chunk;
    char *base, *next, *limit;
};

extern void _obstack_newchunk(struct object_stack *, int);

int obstack_vprintf(struct object_stack *stack, const char *format, va_list args) {
    char *data;
    int n = vasprintf(&data, format, args);
    if (n < 0) return -1;
    if (stack->limit - stack->next < n) _obstack_newchunk(stack, n);
    memcpy(stack->next, data, n);
    stack->next += n;
    free(data);
    return n;
}

#include <wchar.h>
#include <wctype.h>
#include <semaphore.h>

long __isoc23_wcstol(const wchar_t *s, wchar_t **end, int base) {
    const wchar_t *start = s;
    while (iswspace(*s)) s++;
    int negative = *s == L'-';
    if (negative || *s == L'+') s++;
    if ((base && base != 2) || *s != L'0' || (s[1] != L'b' && s[1] != L'B') ||
        (s[2] != L'0' && s[2] != L'1')) return wcstol(start, end, base);
    unsigned long n = wcstoul(s+2, end, 2);
    if (n > (unsigned long)LONG_MAX + negative) {
        errno = ERANGE;
        return negative ? LONG_MIN : LONG_MAX;
    }
    if (n > LONG_MAX) return LONG_MIN;
    return negative ? -(long)n : (long)n;
}

int sem_clockwait(sem_t *sem, clockid_t clock, const struct timespec *limit) {
    if (clock == CLOCK_REALTIME) return sem_timedwait(sem, limit);
    if (clock != CLOCK_MONOTONIC || limit->tv_nsec < 0 || limit->tv_nsec >= 1000000000) {
        errno = EINVAL;
        return -1;
    }
    struct timespec now, wall;
    if (clock_gettime(clock, &now) || clock_gettime(CLOCK_REALTIME, &wall)) return -1;
    long nanos = wall.tv_nsec + limit->tv_nsec - now.tv_nsec;
    long extra = nanos < 0 ? -1 : nanos >= 1000000000;
    wall.tv_nsec = nanos - extra * 1000000000;
    if (__builtin_add_overflow(limit->tv_sec, wall.tv_sec - now.tv_sec + extra, &wall.tv_sec)) {
        errno = EOVERFLOW;
        return -1;
    }
    return sem_timedwait(sem, &wall);
}
