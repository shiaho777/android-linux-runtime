#define _GNU_SOURCE
#include <stddef.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>

#define MAX_HEADERS 96
#define MAX_ARGUMENTS 256
#define MAX_IMAGE (512UL * 1024 * 1024)
#define STACK_SIZE (1024UL * 1024)

struct image {
    Elf64_Ehdr header;
    Elf64_Phdr segments[MAX_HEADERS];
    uintptr_t bias;
    uintptr_t phdr;
    int interpreter;
};

extern _Noreturn void enter_elf(uintptr_t stack, uintptr_t entry);

static size_t page_size;
#ifdef ALR_PACKAGED
static int use_compat;
static char gnu_adapter[PATH_MAX + 32];
static int imported;
static char search_path[PATH_MAX * 2 + 128] = "LD_LIBRARY_PATH=.";
#endif

static _Noreturn void fail(const char *reason) {
    dprintf(STDERR_FILENO, "ELF startup: %s\n", reason);
    _exit(126);
}

#ifdef ALR_PACKAGED
static void unsupported_feature(int signo, siginfo_t *info, void *frame) {
    ucontext_t *state = frame;
    if (signo == SIGSYS && info->si_code == 1 &&
        (info->si_syscall == __NR_set_robust_list || info->si_syscall == __NR_rseq)) {
        state->uc_mcontext.regs[0] = (uintptr_t)-ENOSYS;
        return;
    }
    if (signo == SIGSYS && info->si_code == 1) {
        char message[] = "Unsupported Linux syscall 0000000000\n";
        unsigned nr = info->si_syscall;
        for (size_t i = sizeof message - 3; i >= sizeof message - 12; --i) {
            message[i] = '0' + nr % 10;
            nr /= 10;
        }
        (void)write(STDERR_FILENO, message, sizeof message - 1);
    }
    _exit(128 + signo);
}

static void glibc_features(void) {
    struct sigaction action = {0};
    sigemptyset(&action.sa_mask);
    action.sa_handler = SIG_DFL;
    for (int signo = 1; signo < NSIG; ++signo) {
        if (signo == SIGKILL || signo == SIGSTOP || (signo > SIGSYS && signo < SIGRTMIN)) continue;
        struct sigaction previous;
        if (sigaction(signo, NULL, &previous)) fail("read entry signal action");
        if (previous.sa_handler != SIG_IGN && previous.sa_handler != SIG_DFL &&
            sigaction(signo, &action, NULL)) fail("reset entry signal action");
    }
    stack_t stack = { .ss_flags = SS_DISABLE };
    if (sigaltstack(&stack, NULL)) fail("reset entry signal stack");
    action.sa_sigaction = unsupported_feature;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGSYS, &action, NULL)) fail("glibc feature notification");
}
#endif

static uintptr_t down(uintptr_t value, size_t alignment) {
    return value & ~(uintptr_t)(alignment - 1);
}

static uintptr_t up(uintptr_t value, size_t alignment) {
    return down(value + alignment - 1, alignment);
}

#ifdef ALR_PACKAGED
#include "elf_trace.h"
#define FIRST_ELF 512
#define MAX_FILES 129
#include <mbedtls/sha256.h>
#include <arpa/inet.h>

#define AUTH_BLOCK 16384
static int page_socket = -1;
static int package_files;

static int package_source(int fd, const struct stat *info, const char *digest) {
    char path[64], target[PATH_MAX];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, target, sizeof target);
    if (n < 10 || (size_t)n >= sizeof target || (info->st_uid != 1000 && info->st_uid != 0)
        || (info->st_mode & 0022) || strncmp(target, "/data/app/", 10)) return 0;
    target[n] = 0;
    const char *prefix = "/lib/arm64/libalr_obj_";
    const char *name = strstr(target, prefix);
    if (!name) return 0;
    name += strlen(prefix);
    return strlen(name) == 67 && !memcmp(name, digest, 64) && !strcmp(name + 64, ".so") &&
        strspn(name, "0123456789abcdef") == 64;
}
static uint32_t verified_blocks;
static uint32_t code_blocks;

static void verify_image(int fd, size_t size, const struct image *image) {
    if (page_socket < 0 || (fd != FIRST_ELF && fd != FIRST_ELF + 1)) return;
    size_t table = ((size + AUTH_BLOCK - 1) / AUTH_BLOCK) * 32;
    unsigned char *expected = malloc(table);
    if (!expected || recv(page_socket, expected, table, MSG_WAITALL) != (ssize_t)table)
        fail("incomplete ELF page table");
    const unsigned char *view = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (view == MAP_FAILED) fail("cannot read ELF pages");
    for (size_t offset = 0; offset < size; offset += AUTH_BLOCK) {
        size_t n = size - offset < AUTH_BLOCK ? size - offset : AUTH_BLOCK;
        unsigned char hash[32];
        if (mbedtls_sha256(view + offset, n, hash, 0) || memcmp(hash, expected + offset / AUTH_BLOCK * 32, 32))
            fail("ELF page mismatch");
        ++verified_blocks;
        for (size_t i = 0; i < image->header.e_phnum; ++i) {
            const Elf64_Phdr *seg = &image->segments[i];
            if (seg->p_type == PT_LOAD && (seg->p_flags & PF_X) && seg->p_filesz &&
                seg->p_offset < offset + n && offset < seg->p_offset + seg->p_filesz) {
                ++code_blocks;
                break;
            }
        }
    }
    free(expected);
    if (munmap((void *)view, size) || (!package_files && fcntl(fd, F_GETLEASE) != F_RDLCK)) fail("ELF pages changed");
}

static void receive_files(const char *id, const char *count_text) {
    const char *endpoint = getenv("ALR_RESOLVER");
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    size_t size = endpoint ? strlen(endpoint) : 0;
    char *end;
    long count = strtol(count_text, &end, 10);
    if (!size || size >= sizeof addr.sun_path || *end || count < 2 || count > MAX_FILES)
        fail("invalid descriptor request");
    memcpy(addr.sun_path + 1, endpoint, size);
    int sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval timeout = {.tv_sec = 5};
    struct ucred peer;
    socklen_t length = sizeof peer;
    if (sock < 0 || setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) ||
        connect(sock, (struct sockaddr *)&addr, offsetof(struct sockaddr_un, sun_path) + 1 + size) ||
        getsockopt(sock, SOL_SOCKET, SO_PEERCRED, &peer, &length) || length != sizeof peer ||
        peer.uid != getuid() || peer.pid != getppid()) fail("invalid ELF provider");
    unsigned char request[256];
    int n = snprintf((char *)request + 2, sizeof request - 2, "handles/%s", id);
    if (n <= 0 || n >= (int)sizeof request - 2) fail("invalid ELF identifier");
    request[0] = 0;
    request[1] = n;
    if (send(sock, request, n + 2, MSG_NOSIGNAL) != n + 2) fail("ELF provider unavailable");
    int total = (int)count;
    for (int index = 0; index < total;) {
        union { struct cmsghdr align; char data[CMSG_SPACE(16 * sizeof(int))]; } control;
        unsigned char amount;
        struct iovec iov = {.iov_base = &amount, .iov_len = 1};
        struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = control.data,
                             .msg_controllen = sizeof control.data};
        if (recvmsg(sock, &msg, MSG_CMSG_CLOEXEC) != 1) fail("missing ELF descriptors");
        if (!index) package_files = amount >> 7;
        if (package_files != (amount >> 7)) fail("mixed ELF sources");
        amount &= 127;
        if (!amount || amount > 16 ||
            index + amount > total || (msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC)))
            fail("incomplete ELF descriptors");
        struct cmsghdr *header = CMSG_FIRSTHDR(&msg);
        if (!header || header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS ||
            header->cmsg_len != CMSG_LEN(amount * sizeof(int)) || CMSG_NXTHDR(&msg, header))
            fail("invalid ELF descriptors");
        int *files = (int *)CMSG_DATA(header);
        char digests[16][64];
        if (package_files && recv(sock, digests, amount * 64, MSG_WAITALL) != amount * 64)
            fail("missing package digests");
        for (int i = 0; i < amount; ++i) {
            int fd = files[i], slot = FIRST_ELF + index++;
            struct stat info;
            if (fcntl(slot, F_GETFD) != -1 || errno != EBADF || fstat(fd, &info) ||
                !S_ISREG(info.st_mode) || info.st_size <= 0 ||
                (uint64_t)info.st_size > MAX_IMAGE || (fcntl(fd, F_GETFL) & O_ACCMODE) != O_RDONLY ||
                (package_files ? !package_source(fd, &info, digests[i]) :
                    (info.st_uid != getuid() || fcntl(fd, F_SETOWN, getpid()) || fcntl(fd, F_GETLEASE) != F_RDLCK)) ||
                dup3(fd, slot, O_CLOEXEC) != slot) fail("unverified ELF descriptor");
            close(fd);
        }
    }
    if (getenv("ALR_PAGE_DATA")) {
        if (strcmp(getenv("ALR_PAGE_DATA"), "2")) fail("invalid page protocol");
        page_socket = sock;
    } else close(sock);
    for (int i = 0; !package_files && i < count; ++i)
        if (fcntl(FIRST_ELF + i, F_GETLEASE) != F_RDLCK) fail("ELF source changed");
}

static int installed_fd(const char *path, const char *entry, size_t directory, const char *expected) {
    char target[PATH_MAX];
    ssize_t length = readlink(path, target, sizeof target);
    int packaged = length >= 0;
    if (packaged) {
        const char prefix[] = "libalr_obj_";
        size_t offset = directory + sizeof prefix - 1;
        if ((size_t)length >= sizeof target || (size_t)length != offset + 67) fail("invalid package object");
        target[length] = 0;
        if (memcmp(entry, target, directory) || memcmp(target + directory, prefix, sizeof prefix - 1) ||
            strspn(target + offset, "0123456789abcdef") != 64 || strcmp(target + offset + 64, ".so") ||
            (expected && (strlen(expected) != 64 || memcmp(target + offset, expected, 64))))
            fail("unexpected package object");
        path = target;
    } else if (errno != EINVAL || expected) fail("missing installed object");
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    struct stat info;
    if (fd < 0 || fstat(fd, &info) || !S_ISREG(info.st_mode)) fail("invalid installed descriptor");
    if (packaged) {
        if ((info.st_uid != 1000 && info.st_uid != 0) || (info.st_mode & 0022))
            fail("writable package object");
    } else if (info.st_uid != getuid() || (info.st_mode & 0222)) fail("unsealed installation");
    return fd;
}
#endif

static void map_image(const char *path, int fd, struct image *image) {
    if (fd < 0) fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) fail(strerror(errno));

    struct stat stat;
    Elf64_Ehdr *header = &image->header;
    if (fstat(fd, &stat) || stat.st_size <= 0 || (uint64_t)stat.st_size > MAX_IMAGE
        || pread(fd, header, sizeof(*header), 0) != sizeof(*header)
        || memcmp(header->e_ident, ELFMAG, SELFMAG) != 0
        || header->e_ident[EI_CLASS] != ELFCLASS64 || header->e_ident[EI_DATA] != ELFDATA2LSB
        || header->e_machine != EM_AARCH64 || header->e_phnum == 0 || header->e_phnum > MAX_HEADERS
        || (header->e_type != ET_DYN && header->e_type != ET_EXEC)
        || header->e_phentsize != sizeof(Elf64_Phdr)
        || header->e_phoff > (size_t)stat.st_size) {
        fail("invalid ARM64 ELF");
    }
    size_t headers_size = header->e_phnum * sizeof(Elf64_Phdr);
    if (pread(fd, image->segments, headers_size, header->e_phoff) != (ssize_t)headers_size) fail("program headers");

    size_t alignment = page_size;
    uintptr_t first = UINTPTR_MAX;
    uintptr_t last = 0;
    int has_entry = 0;

    for (size_t index = 0; index < header->e_phnum; index++) {
        const Elf64_Phdr *segment = &image->segments[index];
        if (segment->p_type == PT_INTERP) image->interpreter = 1;
        if (segment->p_type != PT_LOAD || segment->p_memsz == 0) continue;
        if (segment->p_vaddr > MAX_IMAGE || segment->p_memsz > MAX_IMAGE
            || segment->p_offset > (size_t)stat.st_size || segment->p_filesz > (size_t)stat.st_size - segment->p_offset
            || segment->p_filesz > segment->p_memsz
            || (segment->p_vaddr & (page_size - 1)) != (segment->p_offset & (page_size - 1))
            || !segment->p_align || segment->p_align > MAX_IMAGE || (segment->p_align & (segment->p_align - 1))
            || (segment->p_flags & (PF_X | PF_W)) == (PF_X | PF_W)) {
            fail("unsupported load segment");
        }
        uintptr_t start = down(segment->p_vaddr, page_size);
        uintptr_t end = up(segment->p_vaddr + segment->p_memsz, page_size);
        if (start < first) first = start;
        if (end > last) last = end;
        if (segment->p_align > alignment) alignment = segment->p_align;
        if (header->e_entry >= segment->p_vaddr && header->e_entry < segment->p_vaddr + segment->p_filesz
            && (segment->p_flags & PF_X)) has_entry = 1;
    }
    if (!has_entry || last <= first || last - first > MAX_IMAGE) fail("missing load range or entry");

#ifdef ALR_PACKAGED
    verify_image(fd, stat.st_size, image);
#endif
    size_t span = last - first;
    int fixed = header->e_type == ET_EXEC;
    size_t reserve_length = fixed ? span : span + alignment;
    void *reserved = mmap(fixed ? (void *)first : NULL, reserve_length, PROT_NONE,
                          MAP_PRIVATE | MAP_ANONYMOUS | (fixed ? MAP_FIXED_NOREPLACE : 0), -1, 0);
    if (reserved == MAP_FAILED || (fixed && (uintptr_t)reserved != first)) fail("cannot reserve ELF address range");
    image->bias = fixed ? 0 : up((uintptr_t)reserved - first, alignment);

    for (size_t index = 0; index < header->e_phnum; index++) {
        const Elf64_Phdr *segment = &image->segments[index];
        if (segment->p_type != PT_LOAD || segment->p_memsz == 0) continue;
        uintptr_t address = image->bias + segment->p_vaddr;
        uintptr_t start = down(address, page_size);
        uintptr_t file_end = address + segment->p_filesz;
        uintptr_t mem_end = address + segment->p_memsz;
        uintptr_t anonymous = segment->p_filesz ? up(file_end, page_size) : start;
        int protection = 0;
        if (segment->p_flags & PF_R) protection |= PROT_READ;
        if (segment->p_flags & PF_W) protection |= PROT_WRITE;
        if (segment->p_flags & PF_X) protection |= PROT_EXEC;
        if (segment->p_filesz && mmap((void *)start, anonymous - start, protection, MAP_PRIVATE | MAP_FIXED,
                                    fd, down(segment->p_offset, page_size)) == MAP_FAILED) fail(strerror(errno));
        if (segment->p_filesz && mem_end > file_end && anonymous > file_end) {
            if (!(protection & PROT_WRITE)) fail("read-only load segment requires zero filling");
            memset((void *)file_end, 0, anonymous - file_end);
        }
        if (up(mem_end, page_size) > anonymous
            && mmap((void *)anonymous, up(mem_end, page_size) - anonymous, protection,
                    MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0) == MAP_FAILED) fail(strerror(errno));
        if (header->e_phoff >= segment->p_offset
            && header->e_phoff - segment->p_offset < segment->p_filesz
            && headers_size <= segment->p_filesz - (header->e_phoff - segment->p_offset)) {
            image->phdr = address + header->e_phoff - segment->p_offset;
        }
    }
#ifdef ALR_PACKAGED
    if (!getenv("ALR_FD_COUNT") || (fd != FIRST_ELF && fd != FIRST_ELF + 1))
#endif
        close(fd);
    if (!image->phdr) fail("program headers are not in a loadable segment");
}

static uintptr_t push_string(uintptr_t *top, uintptr_t bottom, const char *value) {
    size_t length = strlen(value) + 1;
    if (length > *top - bottom) fail("argument data exceeds the guest stack");
    *top -= length;
    memcpy((void *)*top, value, length);
    return *top;
}

static uintptr_t guest_stack(const struct image *program, uintptr_t loader, int argc, char **argv) {
    char *base = mmap(NULL, STACK_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (base == MAP_FAILED || mprotect(base, page_size, PROT_NONE)) fail("guest stack");
    uintptr_t top = (uintptr_t)base + STACK_SIZE - 16;
    uintptr_t random = top;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0 || read(fd, (void *)random, 16) != 16) fail("guest random seed");
    close(fd);

    uintptr_t bottom = (uintptr_t)base + STACK_SIZE / 2;
    uintptr_t platform = push_string(&top, bottom, "aarch64");
    uintptr_t home = push_string(&top, bottom, "HOME=/");
    uintptr_t path = push_string(&top, bottom, "PATH=/usr/bin:/bin");
#ifdef ALR_PACKAGED
    if (getenv("ALR_TOOLS")) path = push_string(&top, bottom, "PATH=/usr/sbin:/usr/bin:/sbin:/bin");
    uintptr_t libraries = push_string(&top, bottom, search_path);
    uintptr_t compat = use_compat ? push_string(&top, bottom, "LD_PRELOAD=libalr_c23.so:libgcompat.so.0") : 0;
    if (gnu_adapter[0]) compat = push_string(&top, bottom, gnu_adapter);
    uintptr_t lang = push_string(&top, bottom, "LANG=C.UTF-8");
    uintptr_t vars[64];
    size_t nvars = 0;
    if (imported) {
        const char *keys[] = {"ALR_ROOT", "ALR_DIAGNOSTICS", "LOCPATH", "ALR_LIBS", "ALR_RESOLVER", "ALR_TOOLS", "ALR_SCRIPTS", "ALR_HOOK_DIR", "ALR_UNPACK", "ALR_START_TRACE", "LDCONFIG_NOTRIGGER", "PYTHONHOME", "DPKG_MAINTSCRIPT_NAME", "DPKG_MAINTSCRIPT_ARCH", "DPKG_MAINTSCRIPT_PACKAGE_REFCOUNT", "DPKG_MAINTSCRIPT_PACKAGE_NAME", "DPKG_RUNNING_VERSION", "DPKG_ADMINDIR", "DPKG_ROOT", "DPKG_FORCE", "DEBIAN_FRONTEND", "APT_CONFIG", "DPKG_COLORS", "DPKG_MAINTSCRIPT_PACKAGE", "ALR_X11", "DESKTOP_STARTUP_ID", "DISPLAY", "XAUTHORITY", "TMPDIR", "XFILESEARCHPATH", "XENVIRONMENT", "XLOCALEDIR",
            "XDG_DATA_DIRS", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR", "XDG_DATA_HOME",
            "GSETTINGS_SCHEMA_DIR", "GSETTINGS_BACKEND", "GIO_USE_VFS", "GDK_BACKEND", "NO_AT_BRIDGE",
            "FONTCONFIG_FILE", "FONTCONFIG_PATH", "GTK_THEME", "XDG_CONFIG_DIRS", "GTK_IM_MODULE",
            "QT_QPA_PLATFORM", "QT_XCB_GL_INTEGRATION", "QT_X11_NO_MITSHM", "QT_QPA_PLATFORM_PLUGIN_PATH"};
        _Static_assert(sizeof keys / sizeof keys[0] <= sizeof vars / sizeof vars[0], "environment slots");
        for (size_t k = 0; k < sizeof keys / sizeof keys[0]; k++) {
            const char *value = getenv(keys[k]);
            if (!value) continue;
            char item[PATH_MAX + 32];
            if (snprintf(item, sizeof item, "%s=%s", keys[k], value) >= (int)sizeof item) fail("environment too long");
            vars[nvars++] = push_string(&top, bottom, item);
        }
        if (getenv("ALR_ROOT")) {
            char item[PATH_MAX + 8];
            const char *dir = getenv("HOME");
            if (snprintf(item, sizeof item, "HOME=%s", dir ? dir : "/home/ubuntu") >= (int)sizeof item) fail("home too long");
            home = push_string(&top, bottom, item);
        }
    }
#endif
    uintptr_t arguments[MAX_ARGUMENTS];
    for (int index = 0; index < argc; index++) arguments[index] = push_string(&top, bottom, argv[index]);

    const uintptr_t auxiliary[] = {
        AT_PHDR, program->phdr, AT_PHENT, sizeof(Elf64_Phdr), AT_PHNUM, program->header.e_phnum,
        AT_PAGESZ, page_size, AT_BASE, loader, AT_ENTRY, program->bias + program->header.e_entry,
        AT_UID, getuid(), AT_EUID, geteuid(), AT_GID, getgid(), AT_EGID, getegid(),
        AT_HWCAP, getauxval(AT_HWCAP), AT_HWCAP2, getauxval(AT_HWCAP2), AT_CLKTCK, getauxval(AT_CLKTCK),
        AT_SECURE, 0, AT_RANDOM, random, AT_EXECFN, arguments[0], AT_PLATFORM, platform,
        AT_SYSINFO_EHDR, getauxval(AT_SYSINFO_EHDR), AT_NULL, 0,
    };
    size_t frame_size = (argc + 76) * sizeof(uintptr_t) + sizeof(auxiliary);
    uintptr_t *stack = (uintptr_t *)down(top - frame_size, 16);
    uintptr_t *slot = stack;
    *slot++ = argc;
    for (int index = 0; index < argc; index++) *slot++ = arguments[index];
    *slot++ = 0;
    *slot++ = path;
    *slot++ = home;
#ifdef ALR_PACKAGED
    *slot++ = libraries;
    *slot++ = lang;
    if (compat) *slot++ = compat;
    for (size_t k = 0; k < nvars; k++) *slot++ = vars[k];
#endif
    *slot++ = 0;
    memcpy(slot, auxiliary, sizeof(auxiliary));
    return (uintptr_t)stack;
}

int main(int argc, char **argv) {
    int program_fd = -1, interpreter_fd = -1;
    if (argc < 4 || argc - 3 > MAX_ARGUMENTS) return 2;
#ifdef ALR_PACKAGED
    char executable[PATH_MAX];
    ssize_t size = readlink("/proc/self/exe", executable, sizeof executable - 1);
    if (size <= 0 || (size_t)size >= sizeof executable - 1) fail("invalid executable path");
    executable[size] = 0;
    char *leaf = strrchr(executable, '/');
    if (!leaf || strcmp(leaf, "/libalr_entry.so")) fail("missing packaged entry");
    size_t directory = leaf - executable + 1;
    static const struct { const char *name, *image, *loader; int compat; } packages[] = {
#include "alr_programs.h"
    };
    int allowed = 0;
    for (size_t i = 0; i < sizeof packages / sizeof packages[0]; i++) {
        if (strcmp(argv[3], packages[i].name) || strncmp(argv[1], executable, directory)
            || strcmp(argv[1] + directory, packages[i].image)) continue;
        use_compat = packages[i].compat;
        if (strcmp(packages[i].loader, "-") == 0) allowed = !strcmp(argv[2], "-");
        else allowed = !strncmp(argv[2], executable, directory) && !strcmp(argv[2] + directory, packages[i].loader);
        break;
    }
    int glibc = !strcmp(argv[2], "glibc");
    char ld_path[PATH_MAX], imported_file[PATH_MAX];
    if (!allowed && !strncmp(argv[1], "installed/", 10) && (glibc || (!strncmp(argv[2], executable, directory)
        && !strcmp(argv[2] + directory, "libalr_musl.so")))) {
        const char *digest = argv[1] + 10;
        if (strspn(digest, "0123456789abcdef") != 64 || digest[64] != '/' ||
            strcmp(digest + 65, argv[3]) || !argv[3][0] || argv[3][0] == '.' || strchr(argv[3], '/'))
            fail("invalid installed path");
        const char *libs = getenv("ALR_LIBS");
        if (libs) {
            if (*libs != '/' || strpbrk(libs, ":;") || snprintf(imported_file, sizeof imported_file, "%s/%s", libs, argv[1]) >= (int)sizeof imported_file)
                fail("invalid command installation");
            argv[1] = imported_file;
        }
        const char *count = getenv("ALR_FD_COUNT");
        if (count) {
            if (!glibc || !libs) fail("invalid descriptor launch");
            receive_files(digest, count);
            program_fd = FIRST_ELF;
            interpreter_fd = FIRST_ELF + 1;
        } else {
            program_fd = installed_fd(argv[1], executable, directory, getenv("ALR_ENTRY_OBJECT"));
        }
        if (glibc) {
            if (!libs || snprintf(ld_path, sizeof ld_path, "%s/installed/%.64s/lib/ld-linux-aarch64.so.1", libs, digest)
                    >= (int)sizeof ld_path) fail("invalid glibc root");
            if (snprintf(gnu_adapter, sizeof gnu_adapter, "LD_PRELOAD=%.*slibalr_gnu.so", (int)directory, executable)
                    >= (int)sizeof gnu_adapter) fail("adapter path too long");
            if (!count) interpreter_fd = installed_fd(ld_path, executable, directory, getenv("ALR_LD_OBJECT"));
            argv[2] = ld_path;
            snprintf(search_path, sizeof search_path, "LD_LIBRARY_PATH=%s/installed/%.64s/lib", libs, digest);
        } else {
            if (libs) snprintf(search_path, sizeof search_path, "LD_LIBRARY_PATH=%s:%s/installed/%.64s/lib", libs, libs, digest);
            else snprintf(search_path, sizeof search_path, "LD_LIBRARY_PATH=.:installed/%.64s/lib", digest);
            use_compat = 1;
        }
        imported = allowed = 1;
    }
    if (!allowed) fail("unknown packaged tool");
#endif
    page_size = sysconf(_SC_PAGESIZE);
    if (page_size < 4096 || page_size > 65536) return 2;
    struct image program = {0};
    struct image interpreter = {0};
    map_image(argv[1], program_fd, &program);
    uintptr_t entry = program.bias + program.header.e_entry;
    if (program.interpreter) {
        if (strcmp(argv[2], "-") == 0) fail("missing ELF interpreter");
        const char *loader = argv[2];
#ifdef ALR_PACKAGED
        if (imported && !glibc && program.header.e_type == ET_EXEC) {
            if (directory + sizeof "libalr_fixed.so" > sizeof executable) fail("interpreter path too long");
            strcpy(executable + directory, "libalr_fixed.so");
            loader = executable;
        }
#endif
        map_image(loader, interpreter_fd, &interpreter);
        if (interpreter.interpreter) fail("nested interpreter");
        entry = interpreter.bias + interpreter.header.e_entry;
    }
#ifdef ALR_PACKAGED
    if (page_socket >= 0) {
        uint32_t report[] = {htonl(verified_blocks), htonl(code_blocks)};
        if (!program.interpreter || !code_blocks ||
            send(page_socket, report, sizeof report, MSG_NOSIGNAL) != sizeof report)
            fail("ELF validation report failed");
        close(page_socket);
    }
    if (glibc) glibc_features();
    if (page_socket >= 0) elf_trace('L');
#endif
    enter_elf(guest_stack(&program, interpreter.bias, argc - 3, argv + 3), entry);
}
