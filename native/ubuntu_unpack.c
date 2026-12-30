#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

extern ssize_t __write(int, const void *, size_t);
extern int __close(int);
extern void SHA256Init(void *) __attribute__((weak));
extern void SHA256Update(void *, const unsigned char *, size_t) __attribute__((weak));
extern void SHA256Final(unsigned char *, void *) __attribute__((weak));

struct unpack_file {
    struct unpack_file *next;
    char *path;
    char digest[65];
    _Alignas(16) unsigned char state[256];
    long bytes;
    int fd, slot, finished;
    dev_t dev;
    ino_t ino;
};

static struct unpack_file *plan;
static pid_t owner;
static int writers;

__attribute__((constructor)) static void prepare_unpack(void) {
    const char *path = getenv("ALR_UNPACK");
    if (!path) return;
    if (!SHA256Init || !SHA256Update || !SHA256Final) _exit(125);
    int fd = syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    FILE *input = fd < 0 ? NULL : fdopen(fd, "r");
    if (!input) _exit(125);
    char row[4224];
    int n = 0;
    while (fgets(row, sizeof row, input)) {
        size_t len = strlen(row);
        if (len < 67 || row[len - 1] != '\n' || row[64] != '\t' || ++n > 16384) _exit(125);
        row[len - 1] = 0;
        struct unpack_file *item = calloc(1, sizeof *item);
        if (!item || !(item->path = strdup(row + 65))) _exit(125);
        memcpy(item->digest, row, 64);
        item->slot = n;
        item->fd = -1;
        item->next = plan;
        plan = item;
    }
    if (ferror(input) || fclose(input)) _exit(125);
    unsetenv("ALR_UNPACK");
    owner = getpid();
}

void alr_unpack_open(int fd, const char *name) {
    if (!plan || fd < 0 || owner != syscall(SYS_gettid)) return;
    size_t n = strlen(name);
    if (n <= 9 || strcmp(name + n - 9, ".dpkg-new")) return;
    char link[64], path[4096];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t len = syscall(SYS_readlinkat, AT_FDCWD, link, path, sizeof path);
    if (len <= 9 || len >= (ssize_t)sizeof path || memcmp(path + len - 9, ".dpkg-new", 9)) return;
    path[len - 9] = 0;
    for (struct unpack_file *item = plan; item; item = item->next) {
        if (strcmp(item->path, path)) continue;
        struct stat st;
        if (item->fd != -1 || fstat(fd, &st) || !S_ISREG(st.st_mode)) _exit(125);
        if (item->finished && (item->dev != st.st_dev || item->ino != st.st_ino || item->bytes != st.st_size))
            _exit(125);
        item->dev = st.st_dev;
        item->ino = st.st_ino;
        item->fd = fd;
        SHA256Init(item->state);
        writers++;
        break;
    }
}

ssize_t write(int fd, const void *data, size_t size) {
    ssize_t n = __write(fd, data, size);
    if (n > 0 && writers && owner == syscall(SYS_gettid)) {
        for (struct unpack_file *item = plan; item; item = item->next) {
            if (fd != item->fd) continue;
            if (item->finished) _exit(125);
            SHA256Update(item->state, data, n);
            item->bytes += n;
            break;
        }
    }
    return n;
}

int close(int fd) {
    if (fd >= 0 && writers && owner == syscall(SYS_gettid)) {
        for (struct unpack_file *item = plan; item; item = item->next) {
            if (item->fd != fd) continue;
            unsigned char sum[32];
            char actual[65], line[128];
            struct stat st;
            if (item->finished) {
                if (fstat(fd, &st) || st.st_size != item->bytes) _exit(125);
                writers--;
                item->fd = -1;
                return __close(fd);
            }
            SHA256Final(sum, item->state);
            for (int i = 0; i < 32; i++) snprintf(actual + 2 * i, 3, "%02x", sum[i]);
            if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size != item->bytes ||
                    strcmp(item->digest, actual)) _exit(125);
            item->fd = -1;
            item->finished = 1;
            writers--;
            int result = __close(fd);
            if (!result) {
                int n = snprintf(line, sizeof line, "ALR_UNPACK_OK %d %ld %s\n", item->slot, item->bytes, actual);
                if (__write(STDERR_FILENO, line, n) != n) _exit(125);
            }
            return result;
        }
    }
    return __close(fd);
}
