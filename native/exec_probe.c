#include <asm/ptrace.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static int trace_start(char **arguments) {
    pid_t child = fork();
    if (child == -1) return 2;
    if (child == 0) {
        if (ptrace(PTRACE_TRACEME, 0, 0, 0) == -1) {
            perror("trace own child");
            _exit(2);
        }
        raise(SIGSTOP);
        execv(arguments[0], arguments);
        _exit(127);
    }
    int status;
    if (waitpid(child, &status, 0) == -1 || !WIFSTOPPED(status)) return 2;
    if (ptrace(PTRACE_SETOPTIONS, child, 0, PTRACE_O_TRACESYSGOOD | PTRACE_O_EXITKILL) == -1) {
        kill(child, SIGKILL);
        waitpid(child, NULL, 0);
        return 2;
    }
    long last_syscall = -1;
    int deliver = 0;
    while (ptrace(PTRACE_SYSCALL, child, 0, deliver) != -1 && waitpid(child, &status, 0) != -1) {
        if (WIFEXITED(status)) return WEXITSTATUS(status);
        if (WIFSIGNALED(status)) {
            printf("NATIVE_TRACE_LAST_SYSCALL=%ld SIGNAL=%d\n", last_syscall, WTERMSIG(status));
            return 128 + WTERMSIG(status);
        }
        if (!WIFSTOPPED(status)) continue;
        deliver = WSTOPSIG(status);
        if (deliver == (SIGTRAP | 0x80)) {
            struct user_pt_regs registers;
            struct iovec buffer = {&registers, sizeof(registers)};
            if (ptrace(PTRACE_GETREGSET, child, (void *)(long)NT_PRSTATUS, &buffer) == 0) {
                last_syscall = registers.regs[8];
            }
            deliver = 0;
        } else if (deliver == SIGSYS) {
            siginfo_t info;
            if (ptrace(PTRACE_GETSIGINFO, child, 0, &info) == 0) {
                printf("NATIVE_TRACE_SIGSYS=%d CODE=%d\n", info.si_syscall, info.si_code);
            }
        } else if (deliver == SIGTRAP) {
            deliver = 0;
        }
    }
    return 2;
}

int main(int argc, char **argv) {
    if (argc > 3 && strcmp(argv[1], "--trace") == 0) return trace_start(argv + 2);
    if (argc != 2) return 2;
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) return 2;
    char context[160] = {0};
    int attr = open("/proc/self/attr/current", O_RDONLY | O_CLOEXEC);
    if (attr >= 0) {
        ssize_t count = read(attr, context, sizeof(context) - 1);
        close(attr);
        if (count > 0) context[strcspn(context, "\n")] = 0;
    }
    printf("ANDROID_UID=%u SELINUX=%s PAGE_SIZE=%ld\n", getuid(), context, page);
    int fd = open(argv[1], O_RDONLY | O_CLOEXEC);
    if (fd == -1) {
        perror("open");
        return 2;
    }
    Elf64_Ehdr header;
    if (pread(fd, &header, sizeof(header), 0) != sizeof(header)
        || memcmp(header.e_ident, ELFMAG, SELFMAG) != 0
        || header.e_ident[EI_CLASS] != ELFCLASS64 || header.e_machine != EM_AARCH64
        || header.e_phentsize != sizeof(Elf64_Phdr) || header.e_phnum > 64) {
        close(fd);
        return 2;
    }
    for (unsigned index = 0; index < header.e_phnum; index++) {
        Elf64_Phdr segment;
        off_t offset = header.e_phoff + index * sizeof(segment);
        if (pread(fd, &segment, sizeof(segment), offset) != sizeof(segment)) {
            close(fd);
            return 2;
        }
        if (segment.p_type != PT_LOAD || !(segment.p_flags & PF_X) || !segment.p_filesz) continue;
        off_t start = segment.p_offset - segment.p_offset % page;
        size_t length = segment.p_filesz + segment.p_offset - start;
        void *mapping = mmap(NULL, length, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, start);
        int error = mapping == MAP_FAILED ? errno : 0;
        printf("FILE_RX_ERRNO=%d (%s) OFFSET=%lld LENGTH=%zu\n", error, strerror(error), (long long)start, length);
        if (!error) munmap(mapping, length);
    }
    close(fd);
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        char *args[] = {argv[1], "echo", "DIRECT_EXEC_OK", NULL};
        execve(argv[1], args, environ);
        int error = errno;
        dprintf(STDOUT_FILENO, "DIRECT_EXEC_ERRNO=%d (%s)\n", error, strerror(error));
        _exit(0);
    }
    if (pid < 0) {
        perror("fork");
        return 2;
    }
    return waitpid(pid, NULL, 0) < 0 ? 2 : 0;
}
