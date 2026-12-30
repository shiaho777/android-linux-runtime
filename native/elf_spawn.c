#define __ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__ 1
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <spawn.h>
#include <string.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

JNIEXPORT jint JNICALL Java_org_andmx_runtime_ElfProcess_create(
        JNIEnv *env, jclass type, jbyteArray packet, jint argc, jint envc, jint out) {
    if (__builtin_available(android 34, *)) {
        if (!posix_spawn_file_actions_addchdir_np) return -ENOSYS;
    } else return -ENOSYS;
    if (!packet || argc < 4 || argc > 1028 || envc <= 0 || envc > 256 || out < 3) return -EINVAL;
    int length = (*env)->GetArrayLength(env, packet);
    if (length < 1 || length > 1048576) return -E2BIG;
    char *storage = malloc(length);
    if (!storage) return -ENOMEM;
    (*env)->GetByteArrayRegion(env, packet, 0, length, (jbyte *)storage);
    int error = EINVAL;
    char *args[1029], *vars[257], *cursor = storage, *end = storage + length, *cwd = storage;
    if ((*env)->ExceptionCheck(env)) goto done;
    for (int i = -1; i < argc + envc; ++i) {
        char *next = memchr(cursor, 0, end - cursor);
        if (!next) goto done;
        if (i >= argc) vars[i - argc] = cursor;
        else if (i >= 0) args[i] = cursor;
        cursor = next + 1;
    }
    if (cursor != end || *cwd != '/' || *args[0] != '/') goto done;
    args[argc] = NULL;
    vars[envc] = NULL;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    pid_t pid = -1;
    if ((error = posix_spawn_file_actions_init(&actions))) goto done;
    if (!(error = posix_spawnattr_init(&attr))) {
        sigset_t empty;
        sigemptyset(&empty);
        if (!(error = posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK)) &&
            !(error = posix_spawnattr_setsigmask(&attr, &empty)) &&
            !(error = posix_spawn_file_actions_addchdir_np(&actions, cwd)) &&
            !(error = posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0)) &&
            !(error = posix_spawn_file_actions_adddup2(&actions, out, 1)) &&
            !(error = posix_spawn_file_actions_adddup2(&actions, out, 2)))
            error = posix_spawn(&pid, args[0], &actions, &attr, args, vars);
        posix_spawnattr_destroy(&attr);
    }
    posix_spawn_file_actions_destroy(&actions);
done:
    free(storage);
    return error ? -error : pid;
}

JNIEXPORT jint JNICALL Java_org_andmx_runtime_ElfProcess_awaitExit(JNIEnv *env, jclass type, jint pid) {
    siginfo_t info;
    if (pid < 2) return EINVAL;
    while (waitid(P_PID, pid, &info, WEXITED | WNOWAIT)) if (errno != EINTR) return errno;
    return 0;
}

JNIEXPORT jint JNICALL Java_org_andmx_runtime_ElfProcess_collect(JNIEnv *env, jclass type, jint pid) {
    int code;
    if (pid < 2) return -EINVAL;
    while (waitpid(pid, &code, 0) < 0) if (errno != EINTR) return -errno;
    if (WIFEXITED(code)) return WEXITSTATUS(code);
    return WIFSIGNALED(code) ? 128 + WTERMSIG(code) : -ECHILD;
}
