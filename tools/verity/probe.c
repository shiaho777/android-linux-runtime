#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include "elf_verity.h"
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static void require(int ok, const char *what) {
    if (!ok) {
        fprintf(stderr, "FAIL %s errno=%d\n", what, errno);
        exit(1);
    }
}

static int present(void *page, size_t size) {
    int fd = open("/proc/self/pagemap", O_RDONLY);
    uint64_t value;
    require(fd >= 0 && pread(fd, &value, sizeof value, (uintptr_t)page / size * 8) == sizeof value, "pagemap");
    close(fd);
    return value >> 63;
}

int main(int argc, char **argv) {
    require(argc == 4, "mode and measurement required");
    setbuf(stdout, NULL);
    int fd = open("/data/libanswer.so", O_RDONLY | O_NOFOLLOW);
    require(fd >= 0, "open");
    int install = !strcmp(argv[1], "install");
    int broken = !strcmp(argv[1], "broken");
    if (install) require(!elf_verity_enable(fd), "enable");
    unsigned char digest[32];
    require(!elf_verity_measure(fd, digest), "measure");
    char hex[65];
    for (unsigned i = 0; i < 32; ++i) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    require(strcmp(hex, argv[2]) == 0, "measurement mismatch");
    require(open("/data/libanswer.so", O_WRONLY) == -1 && errno == EPERM, "write opened");
    require(!fcntl(fd, F_SETLEASE, F_RDLCK) && fcntl(fd, F_GETLEASE) == F_RDLCK, "lease");
    printf("mode=%s digest=%s write=denied lease=read\n", argv[1], hex);
    if (install) return 0;
    char path[64];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    require(handle != NULL, "dlopen");
    int (*answer)(void) = (int (*)(void))dlsym(handle, "answer");
    require(answer != NULL, "dlsym");
    size_t size = sysconf(_SC_PAGESIZE);
    void *page = (void *)((uintptr_t)answer & ~(size - 1));
    require(!present(page, size), "code already mapped");
    pid_t child = fork();
    require(child >= 0, "fork");
    if (!child) {
        require(!present(page, size), "child code already mapped");
        int result = answer();
        require(present(page, size), "code missing after call");
        _exit(result);
    }
    int status;
    require(waitpid(child, &status, 0) == child, "join");
    if (broken) {
        require(WIFSIGNALED(status) && WTERMSIG(status) == SIGBUS, "expected SIGBUS");
        char byte;
        require(pread(fd, &byte, 1, strtol(argv[3], NULL, 10)) < 0 && errno == EIO, "expected EIO");
        puts("page_before=0 call=SIGBUS read=EIO");
    } else {
        require(WIFEXITED(status) && WEXITSTATUS(status) == 42, "wrong result");
        puts("page_before=0 page_after=1 call=42");
    }
    return 0;
}
