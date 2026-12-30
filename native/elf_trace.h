#pragma once
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static void elf_trace(char phase) {
    const char *path = getenv("ALR_START_TRACE");
    if (!path || strncmp(path, "/data/user/", 11) || !strstr(path, "/cache/elf-timing-")) return;
    struct timespec t;
    struct rusage usage;
    if (clock_gettime(CLOCK_BOOTTIME, &t) || getrusage(RUSAGE_SELF, &usage)) return;
    int fd = syscall(SYS_openat, AT_FDCWD, path, O_WRONLY | O_APPEND | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return;
    struct stat st;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == getuid() && st.st_nlink == 1 && st.st_size < 256) {
        char row[112];
        int n = snprintf(row, sizeof row, "%c %ld %ld %ld\n", phase, t.tv_sec * 1000000L + t.tv_nsec / 1000,
            usage.ru_minflt, usage.ru_majflt);
        if (n > 0 && (size_t)n < sizeof row) syscall(SYS_write, fd, row, n);
    }
    syscall(SYS_close, fd);
}
