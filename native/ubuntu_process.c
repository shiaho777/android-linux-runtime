#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <ctype.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <stddef.h>
#include <sys/time.h>
#include <dlfcn.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef ALR_GNU
int sigsetmask(int bits) {
    sigset_t set, previous;
    sigemptyset(&set);
    for (unsigned i = 0; i < 32; ++i)
        if ((unsigned)bits & (1U << i)) sigaddset(&set, i + 1);
    if (sigprocmask(SIG_SETMASK, &set, &previous)) return -1;
    unsigned old = 0;
    for (unsigned i = 0; i < 32; ++i)
        if (sigismember(&previous, i + 1) > 0) old |= 1U << i;
    return (int)old;
}

const char *sigdescr_np(int signo) {
    return signo > 0 && signo < NSIG ? strsignal(signo) : NULL;
}

#endif

static int rejected(int error) {
    errno = error;
    return -1;
}

static const char *match(const char *tools, const char *name) {
    size_t n = strlen(name);
    for (const char *row = tools; row && *row;) {
        const char *end = strchr(row, ':');
        if (!end) end = row + strlen(row);
        if ((size_t)(end - row) == n + 65 && row[n] == '=' && !memcmp(row, name, n))
            return row + n + 1;
        row = *end ? end + 1 : NULL;
    }
    return NULL;
}

static int registered_script(const char *path) {
    const char *list = getenv("ALR_SCRIPTS");
    if (!list || !path || *path != '/') return 0;
    size_t len = strlen(path);
    while (*list) {
        size_t size = strcspn(list, "|");
        if (size == len && !memcmp(path, list, len)) return 1;
        list += size;
        if (*list) list++;
    }
    return 0;
}

static const char *variable(char *const env[], const char *key) {
    size_t n = strlen(key);
    for (size_t i = 0; env && env[i]; i++)
        if (!strncmp(env[i], key, n) && env[i][n] == '=') return env[i] + n + 1;
    return NULL;
}

static int hook_path(const char *path, char *const argv[], char *const env[], char *out, char *shell, int *strict) {
    const char *directory = getenv("ALR_HOOK_DIR");
    const char *pkg = variable(env, "DPKG_MAINTSCRIPT_PACKAGE");
    const char *phase = variable(env, "DPKG_MAINTSCRIPT_NAME");
    if (!directory || !pkg || !phase || !*pkg || !*phase || !isalnum((unsigned char)*pkg) ||
        strspn(pkg, "abcdefghijklmnopqrstuvwxyz0123456789+.-") != strlen(pkg) ||
        (strcmp(phase, "postinst") && strcmp(phase, "preinst") && strcmp(phase, "prerm") && strcmp(phase, "postrm"))) return 0;
    char expected[PATH_MAX];
    int n = snprintf(expected, sizeof expected, "/var/lib/dpkg/info/%s.%s", pkg, phase);
    if (n < 0 || n >= (int)sizeof expected) return 0;
    if (strcmp(path, expected)) {
        snprintf(expected, sizeof expected, "/var/lib/dpkg/tmp.ci/%s", phase);
        if (strcmp(path, expected)) {
            n = snprintf(expected, sizeof expected, "/var/lib/dpkg/info/%s:arm64.%s", pkg, phase);
            if (n < 0 || n >= (int)sizeof expected || strcmp(path, expected)) return 0;
        }
    }
    int old = !strncmp(path, "/var/lib/dpkg/info/", 19) &&
        (!strcmp(phase, "prerm") || !strcmp(phase, "postrm") ||
         (argv[1] && !strncmp(argv[1], "abort-", 6)));
    n = snprintf(out, PATH_MAX, "%s/%s%s.%s", directory, old ? ".old-" : "", pkg, phase);
    if (n < 0 || n >= PATH_MAX) return 0;
    int fd = syscall(SYS_openat, AT_FDCWD, out, O_RDONLY | O_NOFOLLOW | O_CLOEXEC, 0);
    if (fd < 0) return 0;
    char header[64] = {0};
    struct stat st;
    int ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == getuid() &&
        !(st.st_mode & 0222) && read(fd, header, sizeof header - 1) > 0;
    close(fd);
    if (!ok || !strchr(header, '\n') || strncmp(header, "#!", 2)) return 0;
    header[strcspn(header, "\n")] = 0;
    char *program = header + 2;
    program += strspn(program, " \t");
    char *option = program + strcspn(program, " \t");
    if (*option) {
        *option++ = 0;
        option += strspn(option, " \t");
        *strict = !strncmp(option, "-e", 2);
        if (*strict) option += 2;
        if (option[strspn(option, " \t")]) return 0;
    }
    if (!strcmp(program, "/bin/sh") || !strcmp(program, "/usr/bin/sh")) strcpy(shell, "dash");
    else if (!strcmp(program, "/bin/dash") || !strcmp(program, "/usr/bin/dash")) strcpy(shell, "dash");
    else if (!*strict && !strcmp(program, "/usr/bin/perl")) strcpy(shell, "perl");
    else if (!strcmp(program, "/bin/bash") || !strcmp(program, "/usr/bin/bash")) strcpy(shell, "bash");
    else if (!*strict && !strcmp(program, "/usr/bin/python3")) strcpy(shell, "python3.13");
    else return 0;
    return 1;
}

#ifndef ALR_GNU
static int start_registered(const char *file, char *const args[], char *const env[]) {
    return syscall(SYS_execve, file, args, env);
}

#endif

static int transfer(int fd, char *buffer, size_t length, int sending) {
    while (length) {
        ssize_t done = sending ? send(fd, buffer, length, MSG_NOSIGNAL) : recv(fd, buffer, length, 0);
        if (done < 0 && errno == EINTR) continue;
        if (done <= 0) return -1;
        buffer += done;
        length -= done;
    }
    return 0;
}

__attribute__((visibility("hidden"))) int resolve_child(const char *endpoint, const char *path, char *reply) {
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    size_t size = strlen(endpoint);
    size_t length = strlen(path);
    if (!size || size >= sizeof addr.sun_path || !length || length >= PATH_MAX) return rejected(EINVAL);
    memcpy(addr.sun_path + 1, endpoint, size);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct timeval timeout = {.tv_sec = 20};
    int error = EIO;
    unsigned char bytes[2] = {length >> 8, length & 255};
    if (!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) &&
        !setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout) &&
        !connect(fd, (struct sockaddr *)&addr, offsetof(struct sockaddr_un, sun_path) + 1 + size) &&
        !transfer(fd, (char *)bytes, 2, 1) && !transfer(fd, (char *)path, length, 1) &&
        !transfer(fd, (char *)bytes, 2, 0)) {
        length = bytes[0] * 256U + bytes[1];
        if (!length) error = ENOENT;
        else if (length < PATH_MAX && !transfer(fd, reply, length, 0)) {
            reply[length] = 0;
            error = 0;
        }
    }
    close(fd);
    return error ? rejected(error) : 0;
}

static int dispatch(const char *path, char *const argv[], char *const env[], int search,
                    pid_t *child, const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attr) {
    const char *tools = getenv("ALR_TOOLS");
    const char *resolver = getenv("ALR_RESOLVER");
    if (!tools && !resolver) return rejected(ENOSYS);
    if (!argv || !argv[0] || !*path) return rejected(ENOENT);
    const char *root = getenv("ALR_ROOT");
    if (root && *root && !strncmp(path, root, strlen(root)) && path[strlen(root)] == '/') path += strlen(root);
    const char *name = path;
    const char *script = NULL;
    char copy[PATH_MAX], shell[16], rootarg[PATH_MAX + 16];
    int strict = 0;
    int cache = (!strcmp(path, "/sbin/ldconfig.real") || !strcmp(path, "/usr/sbin/ldconfig.real")) &&
        registered_script("/usr/sbin/ldconfig") && root;
    if (cache) name = "dash";
    else if (hook_path(path, argv, env, copy, shell, &strict)) {
        name = shell;
        script = copy;
    } else if (registered_script(path)) {
        name = "dash";
        script = path;
    } else if (resolver) {
        if (!search && !strchr(path, '/')) return rejected(ENOENT);
    } else if (!strncmp(path, "/usr/bin/", 9)) name += 9;
    else if (!strncmp(path, "/bin/", 5)) name += 5;
    else if (!strcmp(path, "/usr/lib/apt/methods/file") || !strcmp(path, "/usr/lib/apt/methods/store"))
        name = strrchr(path, '/') + 1;
    else if (!search || strchr(path, '/')) return rejected(ENOENT);
    char reply[PATH_MAX];
    const char *id;
    if (resolver && !cache) {
        if (resolve_child(resolver, name, reply)) return -1;
        if (strspn(reply, "0123456789abcdef") != 64 || reply[64] != '/') return rejected(ENOEXEC);
        id = reply;
        name = reply + 65;
        char *extra = strchr(name, '|');
        if (extra) {
            *extra++ = 0;
            if (script || (*extra != '0' && *extra != '1') || extra[1] != '/') return rejected(ENOEXEC);
            strict = *extra == '1';
            script = extra + 1;
        }
        if (!*name || strchr(name, '/')) return rejected(ENOEXEC);
    } else {
        if (!strcmp(name, "sh")) name = "dash";
        if (!strcmp(name, "python3")) name = "python3.13";
        if (!strcmp(name, "gtk-update-icon-cache")) name = "gtk4-update-icon-cache";
        id = match(tools, name);
        if (!id && !cache) return rejected(ENOENT);
    }
    char executable[PATH_MAX], loader[PATH_MAX], file[216];
    ssize_t length = syscall(SYS_readlinkat, AT_FDCWD, "/proc/self/exe", executable, sizeof executable - 1);
    if (length <= 0 || (size_t)length >= sizeof executable - 1) return rejected(ENOENT);
    executable[length] = 0;
    char *leaf = strrchr(executable, '/');
    if (!leaf || strcmp(leaf, "/libalr_entry.so")) return rejected(ENOEXEC);
    if (cache) {
        if (child || (size_t)(leaf - executable) + sizeof "/libalr_ldconfig.so" > sizeof executable) return rejected(ENOTSUP);
        strcpy(leaf, "/libalr_ldconfig.so");
        char *only[] = {rootarg, NULL};
        if (snprintf(rootarg, sizeof rootarg, "ALR_ROOT=%s", root) >= (int)sizeof rootarg) return rejected(E2BIG);
        return syscall(SYS_execve, executable, argv, only);
    }
#ifdef ALR_GNU
    strcpy(loader, "glibc");
#else
    memcpy(loader, executable, leaf - executable);
    strcpy(loader + (leaf - executable), "/libalr_musl.so");
#endif
    if (strlen(name) > 127) return rejected(ENAMETOOLONG);
    memcpy(file, "installed/", 10);
    memcpy(file + 10, id, 64);
    file[74] = '/';
    strcpy(file + 75, name);
    char *args[260] = {executable, file, loader, (char *)name};
    size_t n = 4;
    if (strict) args[n++] = "-e";
    if (script && !strcmp(name, "python3.13")) args[n++] = "-B";
    if (script) args[n++] = (char *)script;
    if (root && !strcmp(name, "systemd-hwdb") && variable(env, "DPKG_ROOT")) {
        if (snprintf(rootarg, sizeof rootarg, "--root=%s", root) >= (int)sizeof rootarg) return rejected(E2BIG);
        args[n++] = rootarg;
    }
    for (size_t i = 1; argv[i]; i++) {
        if (n >= 259) return rejected(E2BIG);
        args[n++] = argv[i];
    }
    args[n] = NULL;
    char *clean[128];
    n = 0;
    for (size_t i = 0; env && env[i]; i++) {
        if (!strncmp(env[i], "LD_", 3) || !strncmp(env[i], "ALR_", 4)) continue;
        if (n >= 120) return rejected(E2BIG);
        clean[n++] = env[i];
    }
    for (char **p = environ; *p; p++) {
        if (strncmp(*p, "ALR_", 4)) continue;
        if (n >= 127) return rejected(E2BIG);
        clean[n++] = *p;
    }
    clean[n] = NULL;
    if (!child) return syscall(SYS_execve, executable, args, clean);
    __typeof__(&posix_spawn) spawn = dlsym(RTLD_NEXT, "posix_spawn");
    if (!spawn || spawn == posix_spawn) return rejected(ENOSYS);
#ifdef ALR_GNU
    int result = spawn(child, executable, actions, attr, args, clean);
#else
    posix_spawnattr_t native = {0};
    if (attr) native = *attr;
    native.__fn = (void *)start_registered;
    int result = spawn(child, executable, actions, &native, args, clean);
#endif
    return result ? rejected(result) : 0;
}

static int launch(const char *path, char *const argv[], char *const env[], int search) {
    return dispatch(path, argv, env, search, NULL, NULL, NULL);
}

static int spawn_tool(pid_t *pid, const char *path, const posix_spawn_file_actions_t *actions,
                      const posix_spawnattr_t *attr, char *const argv[], char *const env[], int search) {
    pid_t child;
    int saved = errno;
    int result = dispatch(path, argv, env, search, &child, actions, attr) ? errno : 0;
    if (!result && pid) *pid = child;
    errno = saved;
    return result;
}

int posix_spawn(pid_t *pid, const char *path, const posix_spawn_file_actions_t *actions,
                const posix_spawnattr_t *attr, char *const argv[], char *const env[]) {
    return spawn_tool(pid, path, actions, attr, argv, env, 0);
}

int posix_spawnp(pid_t *pid, const char *path, const posix_spawn_file_actions_t *actions,
                 const posix_spawnattr_t *attr, char *const argv[], char *const env[]) {
    return spawn_tool(pid, path, actions, attr, argv, env, 1);
}

static pthread_mutex_t system_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned system_users;
static struct sigaction interrupt, quit;

struct system_call {
    sigset_t mask;
    pid_t child;
};

static void finish_system(void *data) {
    struct system_call *call = data;
    if (call->child > 0) {
        pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
        kill(call->child, SIGKILL);
        while (waitpid(call->child, NULL, 0) < 0 && errno == EINTR) {}
    }
    pthread_mutex_lock(&system_lock);
    if (!--system_users) {
        sigaction(SIGINT, &interrupt, NULL);
        sigaction(SIGQUIT, &quit, NULL);
    }
    pthread_mutex_unlock(&system_lock);
    pthread_sigmask(SIG_SETMASK, &call->mask, NULL);
}

int system(const char *command) {
    if (!command) return getenv("ALR_RESOLVER") || match(getenv("ALR_TOOLS"), "dash") != NULL;
    struct system_call call = {0};
    struct sigaction ignore = {.sa_handler = SIG_IGN};
    sigset_t mask, defaults;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigemptyset(&defaults);
    int cancel;
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cancel);
    pthread_sigmask(SIG_BLOCK, &mask, &call.mask);
    pthread_mutex_lock(&system_lock);
    if (!system_users++) {
        sigaction(SIGINT, &ignore, &interrupt);
        sigaction(SIGQUIT, &ignore, &quit);
    }
    if (interrupt.sa_handler != SIG_IGN) sigaddset(&defaults, SIGINT);
    if (quit.sa_handler != SIG_IGN) sigaddset(&defaults, SIGQUIT);
    pthread_mutex_unlock(&system_lock);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setsigmask(&attr, &call.mask);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    char *args[] = {"sh", "-c", (char *)command, NULL};
    int status = -1;
    if (!dispatch("/bin/sh", args, environ, 0, &call.child, NULL, &attr)) {
        pthread_cleanup_push(finish_system, &call);
        pthread_setcancelstate(cancel, NULL);
        while (waitpid(call.child, &status, 0) < 0) {
            if (errno != EINTR) {
                status = -1;
                break;
            }
        }
        pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
        pthread_cleanup_pop(0);
    } else if (errno == ENOENT || errno == ENOEXEC) status = 127 << 8;
    int error = errno;
    posix_spawnattr_destroy(&attr);
    call.child = 0;
    finish_system(&call);
    pthread_setcancelstate(cancel, NULL);
    errno = error;
    return status;
}

int execve(const char *path, char *const argv[], char *const env[]) {
    return launch(path, argv, env, 0);
}

int execv(const char *path, char *const argv[]) {
    return launch(path, argv, environ, 0);
}

int execvp(const char *path, char *const argv[]) {
    return launch(path, argv, environ, 1);
}

int execvpe(const char *path, char *const argv[], char *const env[]) {
    return launch(path, argv, env, 1);
}

#include <stdarg.h>

static int launch_list(const char *path, const char *first, va_list ap, int search, int custom) {
    char *args[257] = {(char *)first};
    size_t used = 1;
    while (args[used - 1]) {
        if (used == 257) return rejected(E2BIG);
        args[used++] = va_arg(ap, char *);
    }
    return launch(path, args, custom ? va_arg(ap, char **) : environ, search);
}

#define LIST_EXEC(fn,search,custom) \
int fn(const char *path, const char *first, ...) { \
    va_list ap; \
    va_start(ap, first); \
    int result = launch_list(path, first, ap, search, custom); \
    va_end(ap); \
    return result; \
}

LIST_EXEC(execl, 0, 0)
LIST_EXEC(execlp, 1, 0)
LIST_EXEC(execle, 0, 1)

#ifndef ALR_GNU
int posix_spawn_file_actions_addclosefrom_np(posix_spawn_file_actions_t *actions, int first) {
    (void)actions;
    return first < 0 ? EBADF : ENOTSUP;
}
#endif
