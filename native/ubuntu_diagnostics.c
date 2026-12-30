#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <ucontext.h>
#include <unistd.h>

static char *hex(char *out, uintptr_t number) {
    for (int shift = 60; shift >= 0; shift -= 4)
        *out++ = "0123456789abcdef"[(number >> shift) & 15];
    return out;
}

static uintptr_t address(const char **input) {
    const char *p = *input;
    uintptr_t value = 0;
    for (;;) {
        unsigned char c = *p;
        if (c >= '0' && c <= '9') value = value * 16 + c - '0';
        else if (c >= 'a' && c <= 'f') value = value * 16 + 10 + c - 'a';
        else break;
        ++p;
    }
    *input = p;
    return value;
}

static void mapping(char *line, uintptr_t pc, uintptr_t lr) {
    const char *p = line;
    uintptr_t start = address(&p);
    if (*p++ != '-') return;
    uintptr_t end = address(&p);
    if ((pc < start || pc >= end) && (lr < start || lr >= end)) return;
    if (*p++ != ' ') return;
    while (*p && *p != ' ') ++p;
    if (!*p) return;
    ++p;
    uintptr_t offset = address(&p);
    const char *name = NULL;
    while (*p) {
        if (*p++ == '/') name = p;
    }
    if (!name || p - name > 127) return;
    char message[200] = "ALR map ";
    char *dst = hex(message + 8, start);
    *dst++ = ' ';
    dst = hex(dst, offset);
    *dst++ = ' ';
    while (name < p) *dst++ = *name++;
    *dst++ = '\n';
    (void)write(STDERR_FILENO, message, dst - message);
}

static void fault(int signal, siginfo_t *info, void *opaque) {
    mcontext_t *cpu = &((ucontext_t *)opaque)->uc_mcontext;
    uintptr_t pc = cpu->pc, lr = cpu->regs[30] & 0x0000ffffffffffffUL;
    char report[180] = "ALR fault ";
    char *dst = report + 10;
    uintptr_t fields[] = {signal, info->si_code, getpid(), gettid(), (uintptr_t)info->si_addr, pc, lr, cpu->sp};
    for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++) {
        dst = hex(dst, fields[i]);
        *dst++ = ' ';
    }
    dst[-1] = '\n';
    (void)write(STDERR_FILENO, report, dst - report);
    int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        char data[1024], line[1024];
        size_t used = 0;
        ssize_t n;
        while ((n = read(fd, data, sizeof data)) > 0) {
            for (ssize_t i = 0; i < n; i++) {
                if (data[i] == '\n') {
                    if (used < sizeof line) {
                        line[used] = 0;
                        mapping(line, pc, lr);
                    }
                    used = 0;
                } else if (used < sizeof line) line[used++] = data[i];
            }
        }
        close(fd);
    }
    if (raise(signal)) _exit(128 + signal);
}

__attribute__((constructor)) static void diagnostics(void) {
    const char *value = getenv("ALR_DIAGNOSTICS");
    if (!value || value[0] != '1' || value[1]) return;
    struct sigaction action = { .sa_sigaction = fault, .sa_flags = SA_SIGINFO | SA_RESETHAND };
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGSEGV, &action, NULL) || sigaction(SIGBUS, &action, NULL)) _exit(126);
}
