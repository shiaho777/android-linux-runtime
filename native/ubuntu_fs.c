#define _GNU_SOURCE
#include <dlfcn.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <limits.h>
#include <fcntl.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#ifdef ALR_GNU
#include <stdint.h>
#include "elf_trace.h"
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/time.h>
#include <utime.h>
#include <time.h>
#endif

static const char *translate(const char *path, char *out) {
    if (!path || *path != '/') return path;
    if (!strncmp(path, "/data/", 6) || !strncmp(path, "/proc/", 6) || !strncmp(path, "/dev/", 5)) return path;
    const char *root = getenv("ALR_ROOT");
    if (!root) return path;
#ifdef ALR_GNU
    if (!path[1]) return root;
#endif
    static const char *mounts[] = {"/usr", "/etc", "/tmp", "/var", "/home", "/opt", "/bin", "/lib", "/sbin"};
    for (size_t i = 0; i < sizeof mounts / sizeof mounts[0]; i++) {
        size_t len = strlen(mounts[i]);
        if (strncmp(path, mounts[i], len) || (path[len] && path[len] != '/')) continue;
        for (const char *p = path; *p; p++) {
            if (*p == '/' && p[1] == '.' && p[2] == '.' && (!p[3] || p[3] == '/')) {
                errno = EINVAL;
                return NULL;
            }
        }
        size_t base = strlen(root), length = strlen(path);
        if (base >= PATH_MAX || length >= PATH_MAX - base) {
            errno = ENAMETOOLONG;
            return NULL;
        }
        memcpy(out, root, base);
        memcpy(out + base, path, length + 1);
        return out;
    }
    return path;
}

static int mapped_open(int dirfd, const char *path, int flags, va_list ap) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    if (!name) return -1;
    if ((flags & O_TMPFILE) == O_TMPFILE && !(flags & O_EXCL) && getenv("ALR_TOOLS")) {
        errno = EOPNOTSUPP;
        return -1;
    }
    int mode = ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) ? va_arg(ap, int) : 0;
    int fd = syscall(SYS_openat, dirfd, name, flags, mode);
#ifdef ALR_GNU
    extern void alr_unpack_open(int, const char *);
    if (fd >= 0 && (flags & O_ACCMODE) != O_RDONLY) alr_unpack_open(fd, name);
#endif
    return fd;
}

int open(const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    int fd = mapped_open(AT_FDCWD, path, flags, ap);
    va_end(ap);
    return fd;
}

int openat(int dirfd, const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    int fd = mapped_open(dirfd, path, flags, ap);
    va_end(ap);
    return fd;
}

int fstatat(int dirfd, const char *path, struct stat *st, int flags) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_newfstatat, dirfd, name, st, flags) : -1;
}

int stat(const char *path, struct stat *st) {
    return fstatat(AT_FDCWD, path, st, 0);
}

int lstat(const char *path, struct stat *st) {
    return fstatat(AT_FDCWD, path, st, AT_SYMLINK_NOFOLLOW);
}

int access(const char *path, int mode) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_faccessat, AT_FDCWD, name, mode) : -1;
}

#ifdef ALR_GNU
static const char *visible_path(const char *path);

static int unix_address(const struct sockaddr **address, socklen_t *length, struct sockaddr_un *out) {
    const size_t prefix = offsetof(struct sockaddr_un, sun_path);
    if (!*address || *length <= prefix || *length > sizeof *out || (*address)->sa_family != AF_UNIX) return 0;
    const char *path = ((const struct sockaddr_un *)*address)->sun_path;
    if (*path != '/') return 0;
    char guest[sizeof out->sun_path + 1], translated[PATH_MAX];
    size_t size = strnlen(path, *length - prefix);
    memcpy(guest, path, size);
    guest[size] = 0;
    const char *name = translate(guest, translated);
    if (!name) return -1;
    if (name == guest) return 0;
    size = strlen(name);
    if (size >= sizeof out->sun_path) {
        errno = ENAMETOOLONG;
        return -1;
    }
    out->sun_family = AF_UNIX;
    memcpy(out->sun_path, name, size + 1);
    *address = (const struct sockaddr *)out;
    *length = prefix + size + 1;
    return 0;
}

int bind(int fd, const struct sockaddr *address, socklen_t length) {
    struct sockaddr_un local;
    if (unix_address(&address, &length, &local)) return -1;
    return syscall(SYS_bind, fd, address, length);
}

ssize_t sendto(int fd, const void *data, size_t size, int flags, const struct sockaddr *address, socklen_t length) {
    struct sockaddr_un local;
    if (unix_address(&address, &length, &local)) return -1;
    static __typeof__(&sendto) original;
    __typeof__(&sendto) send = __atomic_load_n(&original, __ATOMIC_ACQUIRE);
    if (!send) {
        send = dlsym(RTLD_NEXT, "sendto");
        if (send) __atomic_store_n(&original, send, __ATOMIC_RELEASE);
    }
    if (!send) {
        errno = ENOSYS;
        return -1;
    }
    return send(fd, data, size, flags, address, length);
}

ssize_t sendmsg(int fd, const struct msghdr *message, int flags) {
    static __typeof__(&sendmsg) original;
    __typeof__(&sendmsg) send_message = __atomic_load_n(&original, __ATOMIC_ACQUIRE);
    if (!send_message) {
        send_message = dlsym(RTLD_NEXT, "sendmsg");
        if (send_message) __atomic_store_n(&original, send_message, __ATOMIC_RELEASE);
    }
    if (!send_message) {
        errno = ENOSYS;
        return -1;
    }
    if (!message || !message->msg_name) return send_message(fd, message, flags);
    struct msghdr copy = *message;
    struct sockaddr_un local;
    const struct sockaddr *address = copy.msg_name;
    if (unix_address(&address, &copy.msg_namelen, &local)) return -1;
    copy.msg_name = (void *)address;
    return send_message(fd, &copy, flags);
}

static void export_address(struct sockaddr_storage *storage, socklen_t size, void *address, socklen_t *length) {
    const size_t prefix = offsetof(struct sockaddr_un, sun_path);
    struct sockaddr_un *local = (struct sockaddr_un *)storage;
    if (size > prefix && size <= sizeof *local && local->sun_family == AF_UNIX &&
        local->sun_path[0] == '/' && !local->sun_path[size - prefix - 1]) {
        const char *guest = visible_path(local->sun_path);
        size = prefix + strlen(guest) + 1;
        memmove(local->sun_path, guest, size - prefix);
    }
    size_t bytes = size < *length ? size : *length;
    memcpy(address, storage, bytes < sizeof *storage ? bytes : sizeof *storage);
    *length = size;
}

ssize_t recvfrom(int fd, void *data, size_t count, int flags, struct sockaddr *address, socklen_t *length) {
    static __typeof__(&recvfrom) original;
    __typeof__(&recvfrom) receive = __atomic_load_n(&original, __ATOMIC_ACQUIRE);
    if (!receive) {
        receive = dlsym(RTLD_NEXT, "recvfrom");
        if (receive) __atomic_store_n(&original, receive, __ATOMIC_RELEASE);
    }
    if (!receive) {
        errno = ENOSYS;
        return -1;
    }
    if (!address || !length) return receive(fd, data, count, flags, address, length);
    struct sockaddr_storage storage = {0};
    socklen_t size = sizeof storage;
    ssize_t result = receive(fd, data, count, flags, (struct sockaddr *)&storage, &size);
    if (result >= 0) export_address(&storage, size, address, length);
    return result;
}

ssize_t recvmsg(int fd, struct msghdr *message, int flags) {
    static __typeof__(&recvmsg) original;
    __typeof__(&recvmsg) receive = __atomic_load_n(&original, __ATOMIC_ACQUIRE);
    if (!receive) {
        receive = dlsym(RTLD_NEXT, "recvmsg");
        if (receive) __atomic_store_n(&original, receive, __ATOMIC_RELEASE);
    }
    if (!receive) {
        errno = ENOSYS;
        return -1;
    }
    if (!message || !message->msg_name) return receive(fd, message, flags);
    struct sockaddr_storage storage = {0};
    struct msghdr copy = *message;
    copy.msg_name = &storage;
    copy.msg_namelen = sizeof storage;
    ssize_t result = receive(fd, &copy, flags);
    if (result >= 0) {
        message->msg_controllen = copy.msg_controllen;
        message->msg_flags = copy.msg_flags;
        export_address(&storage, copy.msg_namelen, message->msg_name, &message->msg_namelen);
    }
    return result;
}

static int socket_name(int operation, int fd, struct sockaddr *address, socklen_t *length) {
    if (!address || !length) return syscall(operation, fd, address, length);
    struct sockaddr_storage storage = {0};
    socklen_t size = sizeof storage;
    if (syscall(operation, fd, &storage, &size)) return -1;
    export_address(&storage, size, address, length);
    return 0;
}

int getsockname(int fd, struct sockaddr *address, socklen_t *length) {
    return socket_name(SYS_getsockname, fd, address, length);
}

int getpeername(int fd, struct sockaddr *address, socklen_t *length) {
    return socket_name(SYS_getpeername, fd, address, length);
}
#endif

#ifdef ALR_GNU
#include "editor_loop.h"

struct endpoint {
    uint32_t kind, first, second, options;
    uint64_t inode, peer, device;
    char path[472];
};

_Static_assert(sizeof(struct endpoint) == 512, "Checkpoint endpoint");

static void remember_endpoint(int fd, int peer, int type, const char *path) {
    static struct endpoint *table;
    static unsigned cursor;
    const char *mode = getenv("ALR_X11");
    if (!mode || strncmp(mode, "queue:/", 7) || fd < 3 || fd > 4095) return;
    struct stat src, dst;
    if (syscall(SYS_fstat, fd, &src)) return;
    if (path) {
        if (path[0] != '/' || strlen(path) >= sizeof(table->path) ||
            syscall(SYS_newfstatat, AT_FDCWD, path, &dst, AT_SYMLINK_NOFOLLOW) || !S_ISDIR(dst.st_mode)) return;
    } else if (peer < 3 || peer > 4095 || syscall(SYS_fstat, peer, &dst)) return;
    struct endpoint *records = __atomic_load_n(&table, __ATOMIC_ACQUIRE);
    if (!records) {
        struct endpoint *area = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (area == MAP_FAILED) return;
        if (prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, area, 65536UL, "alr-wait-endpoints")) {
            munmap(area, 65536);
            return;
        }
        if (__atomic_compare_exchange_n(&table, &records, area, 0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE))
            records = area;
        else munmap(area, 65536);
    }
    unsigned slot = __atomic_fetch_add(&cursor, 1, __ATOMIC_RELAXED);
    if (slot >= 128) return;
    struct endpoint *item = &records[slot];
    item->first = fd;
    item->second = peer;
    item->options = type;
    item->inode = src.st_ino;
    item->peer = dst.st_ino;
    item->device = dst.st_dev;
    if (path) strcpy(item->path, path);
    __atomic_store_n(&item->kind, path ? 2U : 1U, __ATOMIC_RELEASE);
}

int socketpair(int family, int type, int protocol, int pair[2]) {
    int result = syscall(SYS_socketpair, family, type, protocol, pair);
    if (!result && family == AF_UNIX && protocol == 0) {
        int prior = errno;
        remember_endpoint(pair[0], pair[1], type & ~(SOCK_NONBLOCK | SOCK_CLOEXEC), NULL);
        errno = prior;
    }
    return result;
}

static int checkpoint_channel(int fd) {
    struct ucred owner;
    socklen_t size = sizeof owner;
    int flags = fcntl(fd, F_GETFD);
    if (flags < 0 || getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &owner, &size) ||
        size != sizeof owner || owner.uid != getuid()) {
        errno = EACCES;
        return -1;
    }
    int header[] = {0x58534631, fd, flags};
    struct iovec data = {header, sizeof header};
    union {
        struct cmsghdr align;
        char bytes[CMSG_SPACE(sizeof(int))];
    } control = {0};
    struct msghdr msg = {.msg_iov = &data, .msg_iovlen = 1,
        .msg_control = control.bytes, .msg_controllen = sizeof control};
    struct cmsghdr *item = CMSG_FIRSTHDR(&msg);
    item->cmsg_level = SOL_SOCKET;
    item->cmsg_type = SCM_RIGHTS;
    item->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(item), &fd, sizeof fd);
    ssize_t sent;
    do sent = sendmsg(fd, &msg, MSG_NOSIGNAL); while (sent == -1 && errno == EINTR);
    if (sent == sizeof header) return 0;
    if (sent >= 0) errno = EIO;
    return -1;
}
#endif

int connect(int fd, const struct sockaddr *address, socklen_t length) {
    struct sockaddr_un x11 = { .sun_family = AF_UNIX };
    const size_t prefix = offsetof(struct sockaddr_un, sun_path);
    const char *socket = getenv("ALR_X11");
#ifdef ALR_GNU
    int checkpoint = socket && !strncmp(socket, "queue:/", 7);
    int pending = socket && !strncmp(socket, "wait:/", 6);
    if (checkpoint) socket += 6;
    if (pending) socket += 5;
#endif
    if (socket && address && length > prefix + 1 && length <= sizeof x11 && address->sa_family == AF_UNIX) {
        const char *path = ((const struct sockaddr_un *)address)->sun_path;
        size_t size = length - prefix;
        if (!path[0]) {
            path++;
            size--;
        }
        if (size && !path[size - 1]) size--;
        if (size == strlen("/tmp/.X11-unix/X1") && !memcmp(path, "/tmp/.X11-unix/X1", size)) {
            if (strlen(socket) >= sizeof x11.sun_path) {
                errno = ENAMETOOLONG;
                return -1;
            }
            strcpy(x11.sun_path, socket);
            address = (const struct sockaddr *)&x11;
            length = prefix + strlen(socket) + 1;
        }
    }
#ifdef ALR_GNU
    struct sockaddr_un local;
    if (address != (const struct sockaddr *)&x11 && unix_address(&address, &length, &local)) return -1;
    __typeof__(&connect) connect_to = dlsym(RTLD_NEXT, "connect");
    if (!connect_to) {
        errno = ENOSYS;
        return -1;
    }
    if (pending && address == (const struct sockaddr *)&x11) {
        extern int resolve_child(const char *, const char *, char *);
        const char *endpoint = getenv("ALR_RESOLVER");
        char reply[PATH_MAX];
        if (!endpoint || resolve_child(endpoint, "display/ready", reply) || strcmp(reply, socket)) {
            errno = ECONNREFUSED;
            return -1;
        }
    }
    int result = connect_to(fd, address, length);
    if (!result && address == (const struct sockaddr *)&x11) {
        static int traced;
        if (!__atomic_exchange_n(&traced, 1, __ATOMIC_RELAXED)) {
            int saved = errno;
            elf_trace('X');
            errno = saved;
        }
        if (checkpoint) return checkpoint_channel(fd);
    }
    return result;
#else
    return syscall(SYS_connect, fd, address, length);
#endif
}

int unlinkat(int dirfd, const char *path, int flags) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_unlinkat, dirfd, name, flags) : -1;
}

int unlink(const char *path) {
    return unlinkat(AT_FDCWD, path, 0);
}

int rmdir(const char *path) {
    return unlinkat(AT_FDCWD, path, AT_REMOVEDIR);
}

int mkdirat(int dirfd, const char *path, mode_t mode) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_mkdirat, dirfd, name, mode) : -1;
}

int mkdir(const char *path, mode_t mode) {
    return mkdirat(AT_FDCWD, path, mode);
}

int truncate(const char *path, off_t size) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_truncate, name, size) : -1;
}

int chmod(const char *path, mode_t mode) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_fchmodat, AT_FDCWD, name, mode) : -1;
}

int renameat(int a, const char *src, int b, const char *dest) {
    char first[PATH_MAX], second[PATH_MAX];
    const char *from = translate(src, first);
    const char *to = translate(dest, second);
    return from && to ? syscall(SYS_renameat, a, from, b, to) : -1;
}

int rename(const char *src, const char *dest) {
    return renameat(AT_FDCWD, src, AT_FDCWD, dest);
}

static int copy_backup(int a, const char *from, int b, const char *to) {
    int src = syscall(SYS_openat, a, from, O_RDONLY | O_CLOEXEC | O_NOFOLLOW, 0);
    if (src < 0) return -1;
    struct stat info;
    int dst = -1;
    if (fstat(src, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == getuid())
        dst = syscall(SYS_openat, b, to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, info.st_mode & 0777);
    if (dst < 0) {
        int error = errno;
        close(src);
        errno = error ? error : EPERM;
        return -1;
    }
    char buffer[16384];
    int error = 0;
    for (;;) {
        ssize_t count = read(src, buffer, sizeof buffer);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) error = errno;
        if (count <= 0) break;
        for (ssize_t offset = 0; offset < count;) {
            ssize_t written = write(dst, buffer + offset, count - offset);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) {
                error = written ? errno : EIO;
                break;
            }
            offset += written;
        }
        if (error) break;
    }
    struct timespec times[2] = {info.st_atim, info.st_mtim};
    if (!error && fchmod(dst, info.st_mode & 0777)) error = errno;
    if (!error && futimens(dst, times)) error = errno;
    if (!error && fsync(dst)) error = errno;
    if (close(dst) && !error) error = errno;
    close(src);
    if (!error) return 0;
    syscall(SYS_unlinkat, b, to, 0);
    errno = error;
    return -1;
}

int linkat(int a, const char *src, int b, const char *dest, int flags) {
    char first[PATH_MAX], second[PATH_MAX];
    const char *from = translate(src, first);
    const char *to = translate(dest, second);
    if (!from || !to) return -1;
    int result = syscall(SYS_linkat, a, from, b, to, flags);
    if (result && !flags && (errno == EPERM || errno == EACCES) && getenv("ALR_TOOLS") &&
        !strcmp(src, "/var/lib/dpkg/status") && !strcmp(dest, "/var/lib/dpkg/status-old") &&
        from == first && to == second) return copy_backup(a, from, b, to);
    if (result && !flags && (errno == EPERM || errno == EACCES) && getenv("ALR_RESOLVER") && a == b) {
        const char *root = getenv("ALR_ROOT");
        size_t size = strlen(from);
        if (root && *root && !strncmp(to, from, size) && !strcmp(to + size, ".dpkg-tmp") &&
            !strstr(from, "/../") && !strncmp(from, root, strlen(root)) && from[strlen(root)] == '/')
            return copy_backup(a, from, b, to);
    }
    return result;
}

int link(const char *src, const char *dest) {
    return linkat(AT_FDCWD, src, AT_FDCWD, dest, 0);
}

int symlinkat(const char *target, int fd, const char *linkname) {
    char first[PATH_MAX], second[PATH_MAX];
    const char *from = translate(target, first);
    const char *to = translate(linkname, second);
    return from && to ? syscall(SYS_symlinkat, from, fd, to) : -1;
}

int symlink(const char *target, const char *linkname) {
    return symlinkat(target, AT_FDCWD, linkname);
}

ssize_t readlinkat(int fd, const char *path, char *buffer, size_t length) {
    char translated[PATH_MAX], result[PATH_MAX];
    const char *name = translate(path, translated);
    if (!name) return -1;
    const char *root = getenv("ALR_ROOT");
    if (!root || !length) return syscall(SYS_readlinkat, fd, name, buffer, length);
    ssize_t n = syscall(SYS_readlinkat, fd, name, result, sizeof result);
    if (n <= 0) return n;
    size_t offset = strlen(root);
    if ((size_t)n <= offset || result[offset] != '/' || memcmp(result, root, offset)) offset = 0;
    size_t count = (size_t)n - offset;
    if (count > length) count = length;
    memcpy(buffer, result + offset, count);
    return count;
}

ssize_t readlink(const char *path, char *buffer, size_t length) {
    return readlinkat(AT_FDCWD, path, buffer, length);
}

FILE *fopen(const char *path, const char *mode) {
    int flags;
    switch (*mode) {
        case 'r': flags = O_RDONLY; break;
        case 'w': flags = O_WRONLY | O_CREAT | O_TRUNC; break;
        case 'a': flags = O_WRONLY | O_CREAT | O_APPEND; break;
        default: errno = EINVAL; return NULL;
    }
    if (strchr(mode, '+')) flags = (flags & ~O_ACCMODE) | O_RDWR;
    if (strchr(mode, 'e')) flags |= O_CLOEXEC;
    if (strchr(mode, 'x')) flags |= O_EXCL;
    int fd = open(path, flags, 0666);
    if (fd < 0) return NULL;
    FILE *stream = fdopen(fd, mode);
    if (!stream) {
        int error = errno;
        close(fd);
        errno = error;
    }
    return stream;
}

int faccessat(int dirfd, const char *path, int mode, int flags) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    if (!name) return -1;
    if ((flags & AT_EACCESS) && getuid() == geteuid() && getgid() == getegid()) flags &= ~AT_EACCESS;
    if (flags & AT_SYMLINK_NOFOLLOW) {
        struct stat st;
        if (syscall(SYS_newfstatat, dirfd, name, &st, AT_SYMLINK_NOFOLLOW)) return -1;
        if (S_ISLNK(st.st_mode)) {
            if (!(flags & ~AT_SYMLINK_NOFOLLOW) && !mode) return 0;
        } else flags &= ~AT_SYMLINK_NOFOLLOW;
    }
    if (!flags) return syscall(SYS_faccessat, dirfd, name, mode);
    errno = EOPNOTSUPP;
    return -1;
}

#include <dirent.h>

#ifdef ALR_GNU
static _Thread_local char *module_error;
static char *(*original_error)(void);

__attribute__((constructor)) static void load_errors(void) {
    original_error = dlsym(RTLD_NEXT, "dlerror");
}

char *dlerror(void) {
    if (module_error) {
        char *reason = module_error;
        module_error = NULL;
        return reason;
    }
    return original_error ? original_error() : NULL;
}

static void *reject_module(void) {
    module_error = "Unverified Ubuntu module or dependency";
    errno = ELIBBAD;
    return NULL;
}
#endif

void *dlopen(const char *path, int mode) {
#ifdef ALR_GNU
    module_error = NULL;
#endif
    void *(*load)(const char *, int) = dlsym(RTLD_NEXT, "dlopen");
    if (!load) return NULL;
    if (path && getenv("ALR_ROOT") && (
        !strcmp(path, "/usr/lib/aarch64-linux-gnu/gio/modules/libdconfsettings.so") ||
        !strcmp(path, "/usr/lib/aarch64-linux-gnu/mousepad/plugins/libmousepad-plugin-gspell.so") ||
        !strcmp(path, "/usr/lib/aarch64-linux-gnu/mousepad/plugins/libmousepad-plugin-shortcuts.so"))) {
        path = strrchr(path, '/') + 1;
    }
#ifdef ALR_GNU
    const char *endpoint = getenv("ALR_RESOLVER");
    const char *root = getenv("ALR_ROOT");
    const char *libs = getenv("ALR_LIBS");
    const char *search = getenv("LD_LIBRARY_PATH");
    if (path && root && libs && search && endpoint && !(mode & RTLD_NOLOAD)) {
        size_t size = strlen(root);
        const char *guest = strncmp(path, root, size) == 0 ? path + size : path;
        if (!strncmp(guest, "/usr/lib/", 9) && strstr(guest, ".so")) {
            extern int resolve_child(const char *, const char *, char *);
            size_t prefix = strlen(libs);
            if (strncmp(search, libs, prefix) || strncmp(search + prefix, "/installed/", 11))
                return reject_module();
            const char *id = search + prefix + 11;
            char request[PATH_MAX], reply[PATH_MAX];
            if (strspn(id, "0123456789abcdef") != 64 || strcmp(id + 64, "/lib") ||
                    snprintf(request, sizeof request, "module/%.64s%s", id, guest) >= (int)sizeof request ||
                    resolve_child(endpoint, request, reply) || strncmp(reply, libs, prefix) ||
                    strncmp(reply + prefix, "/installed/", 11))
                return reject_module();
            return load(reply, mode);
        }
    }
#endif
    return load(path, mode);
}

DIR *opendir(const char *path) {
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return NULL;
    DIR *dir = fdopendir(fd);
    if (!dir) {
        int error = errno;
        close(fd);
        errno = error;
    }
    return dir;
}

int chdir(const char *path) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_chdir, name) : -1;
}

int utimensat(int fd, const char *path, const struct timespec times[2], int flags) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_utimensat, fd, name, times, flags) : -1;
}

int fchmodat(int fd, const char *path, mode_t mode, int flags) {
    if (flags) {
        errno = flags == AT_SYMLINK_NOFOLLOW ? EOPNOTSUPP : EINVAL;
        return -1;
    }
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_fchmodat, fd, name, mode) : -1;
}

int close_range(unsigned int first, unsigned int last, int flags) {
    if (first > last || (flags & ~6)) {
        errno = EINVAL;
        return -1;
    }
    if (flags & 2) {
        errno = ENOSYS;
        return -1;
    }
    DIR *list = opendir("/proc/self/fd");
    if (!list) return -1;
    int own = dirfd(list);
    for (;;) {
        errno = 0;
        struct dirent *item = readdir(list);
        if (!item) break;
        if (item->d_name[0] == '.') continue;
        unsigned int fd = strtoul(item->d_name, NULL, 10);
        if (fd == (unsigned)own || fd < first || fd > last) continue;
        if (flags & 4) fcntl(fd, F_SETFD, FD_CLOEXEC);
        else close(fd);
    }
    int error = errno;
    closedir(list);
    errno = error;
    return error ? -1 : 0;
}

#ifdef ALR_GNU
extern __typeof(truncate64) truncate64 __attribute__((alias("truncate")));

int euidaccess(const char *path, int mode) {
    return faccessat(AT_FDCWD, path, mode, AT_EACCESS);
}

extern __typeof(eaccess) eaccess __attribute__((alias("euidaccess")));

int scandir(const char *path, struct dirent ***items, int (*filter)(const struct dirent *),
            int (*compare)(const struct dirent **, const struct dirent **)) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    if (!name) return -1;
    __typeof__(&scandir) scan = dlsym(RTLD_NEXT, "scandir");
    if (!scan) {
        errno = ENOSYS;
        return -1;
    }
    return scan(name, items, filter, compare);
}

extern __typeof(scandir64) scandir64 __attribute__((alias("scandir")));

#endif
int scandirat(int dir, const char *path, struct dirent ***items, int (*filter)(const struct dirent *),
              int (*compare)(const struct dirent **, const struct dirent **)) {
    int fd = openat(dir, path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    char proc[64];
    snprintf(proc, sizeof proc, "/proc/self/fd/%d", fd);
    int count = scandir(proc, items, filter, compare);
    int error = errno;
    close(fd);
    errno = error;
    return count;
}

#ifdef ALR_GNU
extern __typeof(scandirat64) scandirat64 __attribute__((alias("scandirat")));
#endif

#include <spawn.h>

int posix_spawn_file_actions_addopen(posix_spawn_file_actions_t *actions, int fd, const char *path,
                                     int flags, mode_t mode) {
    __typeof__(&posix_spawn_file_actions_addopen) add = dlsym(RTLD_NEXT, "posix_spawn_file_actions_addopen");
    if (!add) return ENOSYS;
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? add(actions, fd, name, flags, mode) : errno;
}

int posix_spawn_file_actions_addchdir_np(posix_spawn_file_actions_t *actions, const char *path) {
    __typeof__(&posix_spawn_file_actions_addchdir_np) add = dlsym(RTLD_NEXT, "posix_spawn_file_actions_addchdir_np");
    if (!add) return ENOSYS;
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? add(actions, name) : errno;
}

#ifdef ALR_GNU
int creat(const char *path, mode_t mode) {
    return openat(AT_FDCWD, path, O_CREAT | O_WRONLY | O_TRUNC, mode);
}

extern __typeof(creat64) creat64 __attribute__((alias("creat")));

int mknodat(int dirfd, const char *path, mode_t mode, dev_t device) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_mknodat, dirfd, name, mode, device) : -1;
}

int mknod(const char *path, mode_t mode, dev_t device) {
    return mknodat(AT_FDCWD, path, mode, device);
}

int mkfifoat(int dirfd, const char *path, mode_t mode) {
    return mknodat(dirfd, path, (mode & ~S_IFMT) | S_IFIFO, 0);
}

int mkfifo(const char *path, mode_t mode) {
    return mkfifoat(AT_FDCWD, path, mode);
}

int inotify_add_watch(int fd, const char *path, uint32_t mask) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    int result = name ? syscall(SYS_inotify_add_watch, fd, name, mask) : -1;
    if (result >= 0) {
        int prior = errno;
        remember_endpoint(fd, result, mask, name);
        errno = prior;
    }
    return result;
}

static int time_values(int fd, const char *path, const struct timeval times[2], int flags) {
    struct timespec values[2];
    if (!times) return utimensat(fd, path, NULL, flags);
    for (int i = 0; i < 2; ++i) {
        if (times[i].tv_usec < 0 || times[i].tv_usec >= 1000000) {
            errno = EINVAL;
            return -1;
        }
        values[i].tv_sec = times[i].tv_sec;
        values[i].tv_nsec = times[i].tv_usec * 1000;
    }
    return utimensat(fd, path, values, flags);
}

int utimes(const char *path, const struct timeval times[2]) {
    return time_values(AT_FDCWD, path, times, 0);
}

int lutimes(const char *path, const struct timeval times[2]) {
    return time_values(AT_FDCWD, path, times, AT_SYMLINK_NOFOLLOW);
}

int futimesat(int fd, const char *path, const struct timeval times[2]) {
    if (!path) return futimes(fd, times);
    return time_values(fd, path, times, 0);
}

int utime(const char *path, const struct utimbuf *times) {
    if (!times) return utimensat(AT_FDCWD, path, NULL, 0);
    struct timespec values[2] = {{times->actime, 0}, {times->modtime, 0}};
    return utimensat(AT_FDCWD, path, values, 0);
}

char *mkdtemp(char *pattern) {
    char translated[PATH_MAX];
    char *name = (char *)translate(pattern, translated);
    if (!name) return NULL;
    __typeof__(&mkdtemp) create = dlsym(RTLD_NEXT, "mkdtemp");
    if (!create) {
        errno = ENOSYS;
        return NULL;
    }
    if (!create(name)) return NULL;
    if (name != pattern) memcpy(pattern + strlen(pattern) - 6, name + strlen(name) - 6, 6);
    return pattern;
}

int mkostemps(char *pattern, int suffix, int flags) {
    size_t size = strlen(pattern);
    if (suffix < 0 || (size_t)suffix + 6 > size) {
        errno = EINVAL;
        return -1;
    }
    char translated[PATH_MAX];
    char *name = (char *)translate(pattern, translated);
    if (!name) return -1;
    __typeof__(&mkostemps) create = dlsym(RTLD_NEXT, "mkostemps");
    if (!create) {
        errno = ENOSYS;
        return -1;
    }
    int fd = create(name, suffix, flags);
    if (fd >= 0 && name != pattern)
        memcpy(pattern + size - suffix - 6, name + strlen(name) - suffix - 6, 6);
    return fd;
}

int mkstemp(char *pattern) { return mkostemps(pattern, 0, 0); }
int mkostemp(char *pattern, int flags) { return mkostemps(pattern, 0, flags); }
int mkstemps(char *pattern, int suffix) { return mkostemps(pattern, suffix, 0); }
extern __typeof(mkstemp64) mkstemp64 __attribute__((alias("mkstemp")));
extern __typeof(mkostemp64) mkostemp64 __attribute__((alias("mkostemp")));
extern __typeof(mkstemps64) mkstemps64 __attribute__((alias("mkstemps")));
extern __typeof(mkostemps64) mkostemps64 __attribute__((alias("mkostemps")));

ssize_t getxattr(const char *path, const char *key, void *value, size_t size) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_getxattr, name, key, value, size) : -1;
}

ssize_t lgetxattr(const char *path, const char *key, void *value, size_t size) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_lgetxattr, name, key, value, size) : -1;
}

ssize_t listxattr(const char *path, char *list, size_t size) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_listxattr, name, list, size) : -1;
}

ssize_t llistxattr(const char *path, char *list, size_t size) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_llistxattr, name, list, size) : -1;
}

int setxattr(const char *path, const char *key, const void *value, size_t size, int flags) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_setxattr, name, key, value, size, flags) : -1;
}

int lsetxattr(const char *path, const char *key, const void *value, size_t size, int flags) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_lsetxattr, name, key, value, size, flags) : -1;
}

int removexattr(const char *path, const char *key) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_removexattr, name, key) : -1;
}

int lremovexattr(const char *path, const char *key) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_lremovexattr, name, key) : -1;
}

int statx(int dirfd, const char *path, int flags, unsigned int mask, struct statx *info) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    if (!name) return -1;
    static __typeof__(&statx) original;
    __typeof__(&statx) query = __atomic_load_n(&original, __ATOMIC_ACQUIRE);
    if (!query) {
        query = dlsym(RTLD_NEXT, "statx");
        if (query) __atomic_store_n(&original, query, __ATOMIC_RELEASE);
    }
    if (!query) {
        errno = ENOSYS;
        return -1;
    }
    return query(dirfd, name, flags, mask, info);
}

int statfs(const char *path, struct statfs *info) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    return name ? syscall(SYS_statfs, name, info) : -1;
}

int statvfs(const char *path, struct statvfs *info) {
    char translated[PATH_MAX];
    const char *name = translate(path, translated);
    if (!name) return -1;
    __typeof__(&statvfs) query = dlsym(RTLD_NEXT, "statvfs");
    if (!query) {
        errno = ENOSYS;
        return -1;
    }
    return query(name, info);
}

int renameat2(int oldfd, const char *src, int newfd, const char *dest, unsigned flags) {
    if (!flags) return renameat(oldfd, src, newfd, dest);
    char first[PATH_MAX], second[PATH_MAX];
    const char *from = translate(src, first);
    const char *to = translate(dest, second);
    return from && to ? syscall(SYS_renameat2, oldfd, from, newfd, to, flags) : -1;
}

extern __typeof(statfs64) statfs64 __attribute__((alias("statfs")));
extern __typeof(statvfs64) statvfs64 __attribute__((alias("statvfs")));

static const char *visible_path(const char *path) {
    const char *root = getenv("ALR_ROOT");
    if (!root || !*root) return path;
    size_t prefix = strlen(root);
    if (strncmp(path, root, prefix)) return path;
    if (!path[prefix]) return "/";
    return path[prefix] == '/' ? path + prefix : path;
}

char *getcwd(char *buffer, size_t size) {
    if (buffer && size == 0) {
        errno = EINVAL;
        return NULL;
    }
    char physical[PATH_MAX];
    if (syscall(SYS_getcwd, physical, sizeof physical) < 0) return NULL;
    const char *path = visible_path(physical);
    size_t need = strlen(path) + 1;
    if (size && size < need) {
        errno = ERANGE;
        return NULL;
    }
    if (!buffer) buffer = malloc(size ? size : need);
    return buffer ? memcpy(buffer, path, need) : NULL;
}

char *realpath(const char *path, char *result) {
    static __typeof__(&realpath) original;
    __typeof__(&realpath) resolve = __atomic_load_n(&original, __ATOMIC_ACQUIRE);
    if (!resolve) {
        resolve = dlsym(RTLD_NEXT, "realpath");
        if (resolve) __atomic_store_n(&original, resolve, __ATOMIC_RELEASE);
    }
    if (!resolve) {
        errno = ENOSYS;
        return NULL;
    }
    char translated[PATH_MAX], physical[PATH_MAX];
    const char *name = translate(path, translated);
    if (!name || !resolve(name, physical)) return NULL;
    const char *visible = name == translated || *path != '/' ? visible_path(physical) : physical;
    return result ? strcpy(result, visible) : strdup(visible);
}

char *canonicalize_file_name(const char *path) {
    return realpath(path, NULL);
}

long pathconf(const char *path, int name) {
    char translated[PATH_MAX];
    const char *file = translate(path, translated);
    if (!file) return -1;
    __typeof__(&pathconf) query = dlsym(RTLD_NEXT, "pathconf");
    if (!query) {
        errno = ENOSYS;
        return -1;
    }
    return query(file, name);
}

int fchownat(int fd, const char *path, uid_t user, gid_t group, int flags) {
    char translated[PATH_MAX];
    const char *file = translate(path, translated);
    return file ? syscall(SYS_fchownat, fd, file, user, group, flags) : -1;
}

int chown(const char *path, uid_t user, gid_t group) {
    return fchownat(AT_FDCWD, path, user, group, 0);
}

int lchown(const char *path, uid_t user, gid_t group) {
    return fchownat(AT_FDCWD, path, user, group, AT_SYMLINK_NOFOLLOW);
}

int remove(const char *path) {
    if (!unlink(path)) return 0;
    return errno == EISDIR ? rmdir(path) : -1;
}

int __openat_2(int fd, const char *path, int flags) {
    if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) {
        errno = EINVAL;
        return -1;
    }
    return openat(fd, path, flags);
}

int __open_2(const char *path, int flags) {
    return __openat_2(AT_FDCWD, path, flags);
}

extern __typeof(__open_2) __open64_2 __attribute__((alias("__open_2")));
extern __typeof(__openat_2) __openat64_2 __attribute__((alias("__openat_2")));
extern __typeof(open64) open64 __attribute__((alias("open")));
extern __typeof(openat64) openat64 __attribute__((alias("openat")));
extern __typeof(fopen64) fopen64 __attribute__((alias("fopen")));
extern __typeof(stat64) stat64 __attribute__((alias("stat")));
extern __typeof(lstat64) lstat64 __attribute__((alias("lstat")));
extern __typeof(fstatat64) fstatat64 __attribute__((alias("fstatat")));
#endif
