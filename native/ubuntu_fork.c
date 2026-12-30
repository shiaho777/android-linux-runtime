#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>

#include <string.h>
#include <signal.h>
#include <stdint.h>
#include <sys/syscall.h>
#include <unistd.h>

__attribute__((visibility("hidden"))) int alr_glibc_supported(void);
extern const uint32_t _thread_db_pthread_tid[3];
__attribute__((visibility("hidden"))) void alr_after_fork(void);
extern int __cxa_atexit(void (*)(void *), void *, void *);

__attribute__((visibility("hidden"))) int alr_fork_prepare(void);
__attribute__((visibility("hidden"))) void alr_fork_finish(int child);
extern void _IO_list_lock(void);
extern void _IO_list_unlock(void);
extern void _IO_list_resetlock(void);
extern FILE *_IO_iter_begin(void);
extern FILE *_IO_iter_end(void);
extern FILE *_IO_iter_next(FILE *);
extern FILE *_IO_iter_file(FILE *);

static void reset_streams(void) {
    struct stream_lock { int lock, recursion; void *owner; };
    const struct stream_lock empty = {0};
    for (FILE *it = _IO_iter_begin(); it != _IO_iter_end(); it = _IO_iter_next(it)) {
        FILE *file = _IO_iter_file(it);
        if (!(file->_flags & _IO_USER_LOCK) && file->_lock)
            memcpy(file->_lock, &empty, sizeof empty);
    }
    _IO_list_resetlock();
}

typedef void (*handler)(void);
struct hook {
    uint64_t id;
    void *owner;
    handler prepare, parent, child;
};

static pthread_mutex_t hooks_lock = PTHREAD_MUTEX_INITIALIZER;
static struct hook hooks[256];
static unsigned count;
static uint64_t sequence;

static void unregister(void *owner) {
    pthread_mutex_lock(&hooks_lock);
    unsigned dst = 0;
    for (unsigned i = 0; i < count; ++i)
        if (hooks[i].owner != owner) hooks[dst++] = hooks[i];
    count = dst;
    pthread_mutex_unlock(&hooks_lock);
}

int __register_atfork(handler prepare, handler parent, handler child, void *owner) {
    pthread_mutex_lock(&hooks_lock);
    int error = ENOMEM;
    if (count < sizeof hooks / sizeof *hooks) {
        unsigned i = 0;
        while (i < count && hooks[i].owner != owner) ++i;
        if (!owner || i < count || !__cxa_atexit(unregister, owner, owner)) {
            hooks[count++] = (struct hook){ ++sequence, owner, prepare, parent, child };
            error = 0;
        }
    }
    pthread_mutex_unlock(&hooks_lock);
    return error;
}

static pid_t clone_process(int locked) {
    const uint32_t *tid = _thread_db_pthread_tid;
    if (tid[0] != 32 || tid[1] != 1 || tid[2] >= 2048 || tid[2] % 4) {
        errno = ENOTSUP;
        return -1;
    }
    pid_t *slot = (pid_t *)((uintptr_t)pthread_self() + tid[2]);
    if (*slot != gettid()) {
        errno = ENOTSUP;
        return -1;
    }
    sigset_t mask, previous;
    sigfillset(&mask);
    sigdelset(&mask, SIGSYS);
    if (sigprocmask(SIG_BLOCK, &mask, &previous)) return -1;
    if (locked) {
        _IO_list_lock();
        pthread_mutex_lock(&hooks_lock);
        int error = alr_fork_prepare();
        if (error) {
            pthread_mutex_unlock(&hooks_lock);
            _IO_list_unlock();
            if (syscall(SYS_rt_sigprocmask, SIG_SETMASK, &previous, NULL, _NSIG / 8)) _exit(126);
            errno = error;
            return -1;
        }
    }
    long result = syscall(SYS_clone, CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID | SIGCHLD, NULL, NULL, NULL, slot);
    int saved = errno;
    if (locked) alr_fork_finish(result == 0);
    if (!result) {
        hooks_lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
        alr_after_fork();
        if (locked) reset_streams();
    } else if (locked) {
        pthread_mutex_unlock(&hooks_lock);
        _IO_list_unlock();
    }
    if (syscall(SYS_rt_sigprocmask, SIG_SETMASK, &previous, NULL, _NSIG / 8)) _exit(126);
    errno = saved;
    return (pid_t)result;
}

pid_t _Fork(void) {
    return clone_process(0);
}

pid_t fork(void) {
    if (!alr_glibc_supported()) {
        errno = ENOTSUP;
        return -1;
    }
    pthread_mutex_lock(&hooks_lock);
    uint64_t last = sequence;
    uint64_t next = last;
    while (next) {
        unsigned i = count;
        while (i && hooks[i - 1].id > next) --i;
        if (!i) break;
        struct hook h = hooks[i - 1];
        next = h.id - 1;
        pthread_mutex_unlock(&hooks_lock);
        if (h.prepare) h.prepare();
        pthread_mutex_lock(&hooks_lock);
    }
    pthread_mutex_unlock(&hooks_lock);
    pid_t result = clone_process(1);
    int saved = errno;
    pthread_mutex_lock(&hooks_lock);
    next = 1;
    while (next <= last) {
        unsigned i = 0;
        while (i < count && hooks[i].id < next) ++i;
        if (i == count || hooks[i].id > last) break;
        struct hook h = hooks[i];
        next = h.id + 1;
        pthread_mutex_unlock(&hooks_lock);
        handler finish = result ? h.parent : h.child;
        if (finish) finish();
        pthread_mutex_lock(&hooks_lock);
    }
    pthread_mutex_unlock(&hooks_lock);
    errno = saved;
    return result;
}
