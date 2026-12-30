#define _GNU_SOURCE
#include "child_registers.h"
#include <jni.h>
#include <errno.h>
#include <linux/elf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <sys/ptrace.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/syscall.h>
#include <poll.h>
#include <unistd.h>

static int own_child(int pid, int tid) {
    char path[96], line[256], state = 0;
    int group = -1, parent = -1, traced = -1;
    unsigned uid = -1, euid = -1, saved = -1, fs = -1;
    snprintf(path, sizeof(path), "/proc/%d/task/%d/status", pid, tid);
    FILE *status = fopen(path, "re");
    if (!status) return 0;
    while (fgets(line, sizeof(line), status)) {
        sscanf(line, "Tgid: %d", &group);
        sscanf(line, "PPid: %d", &parent);
        sscanf(line, "TracerPid: %d", &traced);
        sscanf(line, "State: %c", &state);
        sscanf(line, "Uid: %u%u%u%u", &uid, &euid, &saved, &fs);
    }
    fclose(status);
    return group == pid && parent == getpid() && !traced && state == 'T' &&
        uid == getuid() && uid == euid && uid == saved && uid == fs;
}

static int registers(int tid, int note, void *data, size_t size) {
    struct iovec io = {data, size};
    if (ptrace(PTRACE_GETREGSET, tid, (void *)(uintptr_t)note, &io)) return errno;
    return io.iov_len == size ? 0 : EINVAL;
}

static int snapshot(int tid, struct child_registers *out, const char **step) {
    *step = "seize";
    if (ptrace(PTRACE_SEIZE, tid, NULL, NULL)) return errno;
    int status = 0, rc = 0;
    *step = "stop";
    if (ptrace(PTRACE_INTERRUPT, tid, NULL, NULL) && errno != EIO) rc = errno;
    if (!rc) {
        int result = 0;
        for (int poll = 0; poll < 1000; poll++) {
            result = waitpid(tid, &status, __WALL | __WNOTHREAD | WNOHANG);
            if (result > 0 || (result < 0 && errno != EINTR)) break;
            usleep(1000);
        }
        if (result != tid || !WIFSTOPPED(status) || (status >> 16) != PTRACE_EVENT_STOP)
            rc = result == -1 ? errno : EBUSY;
    }
    if (!rc) {
        out->tid = tid;
        *step = "general";
        rc = registers(tid, NT_PRSTATUS, out->x, 34 * 8);
    }
    if (!rc) {
        *step = "floating";
        rc = registers(tid, NT_PRFPREG, out->vectors, 528);
    }
    out->reserved = 0;
    if (!rc) {
        *step = "TLS";
        rc = registers(tid, NT_ARM_TLS, &out->tls, 8);
    }
    if (!rc) {
        *step = "signal mask";
        if (ptrace(PTRACE_GETSIGMASK, tid, (void *)sizeof(out->blocked), &out->blocked)) rc = errno;
    }
    if (ptrace(PTRACE_DETACH, tid, NULL, NULL)) {
        *step = "release";
        return errno;
    }
    return rc;
}

JNIEXPORT jbyteArray JNICALL Java_org_andmx_runtime_ChildRegisters_readStoppedChild(
        JNIEnv *env, jclass type, jint pid, jintArray tids) {
    (void)type;
    int n = tids ? (*env)->GetArrayLength(env, tids) : 0;
    int rc = EINVAL;
    const char *step = "input";
    if (pid <= 1 || n < 1 || n > 128) goto failed;
    jint ids[128];
    (*env)->GetIntArrayRegion(env, tids, 0, n, ids);
    if ((*env)->ExceptionCheck(env)) return NULL;
    if (ids[0] != pid) goto failed;
    for (int i = 1; i < n; i++) if (ids[i] <= 1 || ids[i] == pid || (i > 1 && ids[i] <= ids[i-1])) goto failed;
    for (int i = 0; i < n; i++) if (!own_child(pid, ids[i])) goto failed;
    struct collection {
        int error;
        const char *stage;
        struct child_registers rows[];
    };
    size_t length = n * sizeof(struct child_registers);
    size_t size = sizeof(struct collection) + length;
    struct collection *shared = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_SHARED, -1, 0);
    if (shared == MAP_FAILED) {
        rc = errno;
        goto failed;
    }
    step = "collector";
    pid_t reader = fork();
    if (reader == 0) {
        for (int i = 0; i < n; i++) {
            shared->error = snapshot(ids[i], shared->rows + i, &shared->stage);
            if (shared->error) break;
        }
        _exit(0);
    }
    if (reader < 0) rc = errno;
    else {
        int status;
        pid_t result;
        do {
            result = waitpid(reader, &status, 0);
        } while (result < 0 && errno == EINTR);
        if (result != reader || !WIFEXITED(status) || WEXITSTATUS(status)) rc = EIO;
        else {
            rc = shared->error;
            step = shared->stage;
        }
    }
    jbyteArray result = NULL;
    if (!rc) {
        result = (*env)->NewByteArray(env, length);
        if (result) (*env)->SetByteArrayRegion(env, result, 0, length, (const jbyte *)shared->rows);
    }
    for (size_t i = 0; i < size; i++) ((volatile unsigned char *)shared)[i] = 0;
    munmap(shared, size);
    if (!rc) return result;
failed:
    {
        char message[120];
        snprintf(message, sizeof(message), "ARM64 checkpoint %s failed, errno=%d", step, rc);
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/io/IOException"), message);
        return NULL;
    }
}

JNIEXPORT jbyteArray JNICALL Java_org_andmx_runtime_ChildRegisters_readSocketQueue(
        JNIEnv *env, jclass type, jint fd, jint guest, jint flags) {
    (void)type;
    int size, after, attributes = fcntl(fd, F_GETFL);
    int kind;
    socklen_t length = sizeof kind;
    if (guest < 3 || guest > 4095 || (flags & ~FD_CLOEXEC) || attributes < 0 ||
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &kind, &length) || kind != SOCK_STREAM ||
        ioctl(fd, FIONREAD, &size) || size < 1 || size > 65536) goto failed;
    int header[4] = {guest, flags, attributes & O_NONBLOCK, size};
    unsigned char *payload = malloc(size + sizeof header);
    if (!payload) goto failed;
    memcpy(payload, header, sizeof header);
    struct iovec buffer = {payload + sizeof header, size};
    struct msghdr message = {.msg_iov = &buffer, .msg_iovlen = 1};
    ssize_t n;
    do n = recvmsg(fd, &message, MSG_DONTWAIT | MSG_PEEK); while (n < 0 && errno == EINTR);
    int valid = n == size && !(message.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) &&
        !ioctl(fd, FIONREAD, &after) && after == size;
    jbyteArray result = NULL;
    if (valid) {
        result = (*env)->NewByteArray(env, size + sizeof header);
        if (result) (*env)->SetByteArrayRegion(env, result, 0, size + sizeof header, (const jbyte *)payload);
    }
    for (size_t i = 0; i < size + sizeof header; ++i) ((volatile unsigned char *)payload)[i] = 0;
    free(payload);
    if (valid) return result;
failed:
    (*env)->ThrowNew(env, (*env)->FindClass(env, "java/io/IOException"), "Incomplete or unsupported X11 receive queue");
    return NULL;
}

JNIEXPORT jint JNICALL Java_org_andmx_runtime_ChildRegisters_idleEndpoint(
        JNIEnv *env, jclass type, jint pid, jint guest, jlong inode, jint kind) {
    (void)env;
    (void)type;
    if (pid <= 1 || guest < 3 || guest > 4095 || !own_child(pid, pid) ||
        (kind != 0 && kind != SOCK_STREAM && kind != SOCK_DGRAM)) return -EINVAL;
    int handle = syscall(SYS_pidfd_open, pid, 0);
    if (handle < 0) return -errno;
    int fd = syscall(SYS_pidfd_getfd, handle, guest, 0);
    int status = -errno;
    close(handle);
    if (fd < 0) return status;
    struct stat st;
    int pending = -1;
    int flags = fcntl(fd, F_GETFL);
    struct pollfd wait = {fd, POLLIN, 0};
    status = -EBUSY;
    if (flags < 0 || fstat(fd, &st) || st.st_ino != (uint64_t)inode ||
        ioctl(fd, FIONREAD, &pending) || pending || poll(&wait, 1, 0) != 0) goto done;
    if (kind) {
        struct ucred owner;
        struct sockaddr_un self, peer;
        int mode;
        socklen_t length = sizeof owner;
        if (!S_ISSOCK(st.st_mode) || getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &owner, &length) ||
            length != sizeof owner || owner.uid != getuid() || owner.pid != pid) goto done;
        length = sizeof mode;
        if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &mode, &length) || mode != kind) goto done;
        length = sizeof self;
        if (getsockname(fd, (struct sockaddr *)&self, &length) ||
            length != offsetof(struct sockaddr_un, sun_path) || self.sun_family != AF_UNIX) goto done;
        length = sizeof peer;
        if (getpeername(fd, (struct sockaddr *)&peer, &length) ||
            length != offsetof(struct sockaddr_un, sun_path) || peer.sun_family != AF_UNIX) goto done;
    } else {
        char path[64], dest[32];
        snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
        ssize_t n = readlink(path, dest, sizeof dest);
        if (n != sizeof("anon_inode:inotify") - 1 || memcmp(dest, "anon_inode:inotify", n)) goto done;
    }
    status = flags & O_NONBLOCK;
done:
    close(fd);
    return status;
}
