#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>

#include <limits.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/single_threaded.h>
#include <sys/syscall.h>
#include <unistd.h>

extern void *_dl_allocate_tls(void *);
extern void _dl_deallocate_tls(void *, _Bool);
extern void __ctype_init(void);
extern void __call_tls_dtors(void);
__attribute__((visibility("hidden"))) void alr_free_thread(void);
extern void __pthread_register_cancel(__pthread_unwind_buf_t *);
extern void __pthread_unregister_cancel(__pthread_unwind_buf_t *);
extern _Noreturn void __pthread_unwind_next(__pthread_unwind_buf_t *);
extern unsigned __nptl_nthreads;
extern const uint32_t _thread_db_sizeof_pthread;
__attribute__((visibility("hidden"))) int alr_thread_layout(uint32_t, uint32_t, uint32_t);
extern const uint32_t _thread_db_pthread_tid[3];
extern const uint32_t _thread_db_pthread_specific[3];
extern const uint32_t _thread_db_pthread_dtvp[3];
extern const uint32_t _thread_db_sizeof_pthread_key_data_level2;
extern const uint32_t _thread_db___pthread_keys[3];

struct key_slot {
    uintptr_t generation;
    void *value;
};

struct key_def {
    uintptr_t generation;
    void (*destroy)(void *);
};

extern struct key_def __pthread_keys[];

struct worker {
    struct worker *next;
    void *tls;
    pthread_t id;
    int *tid;
    void *mapping;
    size_t size;
    size_t guard;
    void *(*run)(void *);
    void *argument;
    void *result;
    sigset_t signals;
    int detached;
    int joining;
    int supplied;
};

static const unsigned long cancel_signal = 1UL << 31;

__attribute__((constructor)) static void enable_cancellation_signal(void) {
    if (syscall(SYS_rt_sigprocmask, SIG_UNBLOCK, &cancel_signal, NULL, _NSIG / 8)) _exit(126);
}

static pthread_mutex_t workers_lock = PTHREAD_MUTEX_INITIALIZER;
static struct worker *workers;
static _Thread_local struct worker *current;

struct initialization {
    pthread_once_t *control;
    struct initialization *outer;
};

static _Thread_local struct initialization *initializing;
static unsigned once_epoch;

static void reset_initializers(void) {
    once_epoch += 4;
    for (struct initialization *p = initializing; p; p = p->outer)
        __atomic_store_n(p->control, (int)(once_epoch | 1), __ATOMIC_RELEASE);
}

static void publish_once(pthread_once_t *control, int value) {
    __atomic_store_n(control, value, __ATOMIC_RELEASE);
    syscall(SYS_futex, control, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
}

static void leave_once(void *data) {
    struct initialization *frame = data;
    initializing = frame->outer;
    publish_once(frame->control, PTHREAD_ONCE_INIT);
}

static void run_initializer(pthread_once_t *control, void (*initialize)(void)) {
    struct initialization frame = {control, initializing};
    initializing = &frame;
    pthread_cleanup_push(leave_once, &frame);
    initialize();
    pthread_cleanup_pop(0);
    initializing = frame.outer;
    publish_once(control, 2);
}

int pthread_once(pthread_once_t *control, void (*initialize)(void)) {
    int observed = __atomic_load_n(control, __ATOMIC_ACQUIRE);
    if (observed == 2) return 0;
    int saved = errno;
    for (;;) {
        int busy = (int)(once_epoch | 1);
        if (observed == 2) break;
        if (observed == busy) {
            syscall(SYS_futex, control, FUTEX_WAIT_PRIVATE, busy, NULL, NULL, 0);
            observed = __atomic_load_n(control, __ATOMIC_ACQUIRE);
            continue;
        }
        if (!__atomic_compare_exchange_n(control, &observed, busy, 0, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE))
            continue;
        errno = saved;
        run_initializer(control, initialize);
        saved = errno;
        break;
    }
    errno = saved;
    return 0;
}

__attribute__((visibility("hidden"))) void alr_after_fork(void) {
    reset_initializers();
    workers_lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
    workers = current;
    if (current) {
        current->next = NULL;
        current->joining = 0;
    }
    __atomic_store_n(&__nptl_nthreads, 1, __ATOMIC_RELEASE);
}

static int compatible(void) {
    return alr_thread_layout(_thread_db_sizeof_pthread, _thread_db_pthread_tid[2], _thread_db_pthread_specific[2]) &&
        _thread_db_pthread_dtvp[2] == _thread_db_sizeof_pthread &&
        _thread_db_pthread_tid[0] == 32 && _thread_db_pthread_tid[1] == 1 &&
        _thread_db_sizeof_pthread_key_data_level2 == 32 * sizeof(struct key_slot) &&
        _thread_db___pthread_keys[1] == 1024 &&
        (uintptr_t)__builtin_thread_pointer() - (uintptr_t)pthread_self() == _thread_db_sizeof_pthread;
}

static struct key_slot **key_blocks(pthread_t id) {
    return (struct key_slot **)(id + _thread_db_pthread_specific[2]);
}

static void clear_keys(pthread_t id) {
    struct key_slot **blocks = key_blocks(id);
    for (unsigned round = 0; round < PTHREAD_DESTRUCTOR_ITERATIONS; ++round) {
        int again = 0;
        for (unsigned i = 0; i < 32; ++i) {
            if (!blocks[i]) continue;
            for (unsigned j = 0; j < 32; ++j) {
                struct key_slot *slot = blocks[i] + j;
                void *value = slot->value;
                if (!value) continue;
                slot->value = NULL;
                struct key_def *key = __pthread_keys + 32 * i + j;
                if (slot->generation != __atomic_load_n(&key->generation, __ATOMIC_ACQUIRE)) continue;
                void (*destroy)(void *) = key->destroy;
                if (destroy) {
                    destroy(value);
                    again = 1;
                }
            }
        }
        if (!again) break;
    }
    for (unsigned i = 1; i < 32; ++i) {
        free(blocks[i]);
        blocks[i] = NULL;
    }
}

static void dispose(struct worker *w) {
    if (w->tls) _dl_deallocate_tls(w->tls, 1);
    if (w->mapping && !w->supplied) munmap(w->mapping, w->size + w->guard);
    free(w);
}

static struct worker **find_worker(pthread_t id) {
    struct worker **p = &workers;
    while (*p && (*p)->id != id) p = &(*p)->next;
    return p;
}

static void collect_detached(void) {
    struct worker *pending = NULL;
    pthread_mutex_lock(&workers_lock);
    struct worker **p = &workers;
    while (*p) {
        struct worker *w = *p;
        if (w->detached && !__atomic_load_n(w->tid, __ATOMIC_ACQUIRE)) {
            *p = w->next;
            w->next = pending;
            pending = w;
        } else p = &w->next;
    }
    pthread_mutex_unlock(&workers_lock);
    while (pending) {
        struct worker *next = pending->next;
        dispose(pending);
        pending = next;
    }
}

static void finish(void *value) {
    struct worker *w = current;
    __call_tls_dtors();
    clear_keys(w->id);
    alr_free_thread();
    w->result = value;
    if (__atomic_sub_fetch(&__nptl_nthreads, 1, __ATOMIC_ACQ_REL) == 0) exit(0);
}

static int begin(void *raw) {
    struct worker *w = raw;
    current = w;
    __ctype_init();
    __pthread_unwind_buf_t unwind = {0};
    w->result = PTHREAD_CANCELED;
    if (!__sigsetjmp_cancel(unwind.__cancel_jmp_buf, 0)) {
        __pthread_register_cancel(&unwind);
        if (syscall(SYS_rt_sigprocmask, SIG_SETMASK, &w->signals, NULL, _NSIG / 8)) _exit(126);
        w->result = w->run(w->argument);
    }
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
    __pthread_unregister_cancel(&unwind);
    finish(w->result);
    return 0;
}

void pthread_exit(void *value) {
    if (current) current->result = value;
    __typeof__(&pthread_exit) original = dlsym(RTLD_NEXT, "pthread_exit");
    if (!original) _exit(126);
    original(value);
    __builtin_unreachable();
}

int pthread_create(pthread_t *id, const pthread_attr_t *attr, void *(*run)(void *), void *arg) {
    if (!compatible()) return ENOTSUP;
    size_t page = (size_t)getpagesize();
    size_t size = 8UL << 20, guard = page;
    int detached = PTHREAD_CREATE_JOINABLE;
    sigset_t signals = {0};
    int custom_mask = PTHREAD_ATTR_NO_SIGMASK_NP;
    void *supplied = NULL;
    if (attr) {
        int inherit;
        void *custom;
        size_t requested;
        pthread_attr_getstack(attr, &custom, &requested);
        if (custom && (uintptr_t)custom + requested != 0) {
            if (requested > UINTPTR_MAX - (uintptr_t)custom || ((uintptr_t)custom + requested) % 16) return EINVAL;
            supplied = custom;
        }
        pthread_attr_getinheritsched(attr, &inherit);
        if (inherit != PTHREAD_INHERIT_SCHED) return ENOTSUP;
        pthread_attr_getstacksize(attr, &size);
        pthread_attr_getguardsize(attr, &guard);
        pthread_attr_getdetachstate(attr, &detached);
        custom_mask = pthread_attr_getsigmask_np(attr, &signals);
        if (custom_mask != 0 && custom_mask != PTHREAD_ATTR_NO_SIGMASK_NP) return custom_mask;
    }
    if (supplied) guard = 0;
    if (size < page || size > (1UL << 32) || guard > (1UL << 30)) return EINVAL;
    if (!supplied) size = (size + page - 1) & -page;
    guard = (guard + page - 1) & -page;
    collect_detached();
    struct worker *w = calloc(1, sizeof *w);
    if (!w) return EAGAIN;
    w->supplied = supplied != NULL;
    void *mapping = supplied ? supplied : mmap(NULL, size + guard, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (mapping == MAP_FAILED) {
        free(w);
        return EAGAIN;
    }
    w->mapping = mapping;
    w->size = size;
    w->guard = guard;
    if ((!supplied && mprotect((char *)mapping + guard, size, PROT_READ | PROT_WRITE)) || !(w->tls = _dl_allocate_tls(NULL))) {
        dispose(w);
        return EAGAIN;
    }
    w->run = run;
    w->argument = arg;
    w->detached = detached == PTHREAD_CREATE_DETACHED;
    w->id = (uintptr_t)w->tls - _thread_db_sizeof_pthread;
    w->tid = (int *)(w->id + _thread_db_pthread_tid[2]);
    struct key_slot **blocks = key_blocks(w->id);
    blocks[0] = (struct key_slot *)((char *)blocks - _thread_db_sizeof_pthread_key_data_level2);
    sigset_t mask, previous = {0};
    sigfillset(&mask);
    sigdelset(&mask, SIGSYS);
    mask.__val[0] |= cancel_signal;
    if (syscall(SYS_rt_sigprocmask, SIG_BLOCK, &mask, &previous, _NSIG / 8)) {
        int error = errno;
        dispose(w);
        return error;
    }
    w->signals = custom_mask == 0 ? signals : previous;
    w->signals.__val[0] &= ~cancel_signal;
    __atomic_store_n(&__libc_single_threaded, 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&workers_lock);
    __atomic_add_fetch(&__nptl_nthreads, 1, __ATOMIC_RELAXED);
    int flags = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
        CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID;
    *id = w->id;
    int rc = clone(begin, (char *)mapping + size + guard, flags, w, w->tid, w->tls, w->tid);
    int error = errno;
    if (rc >= 0) {
        w->next = workers;
        workers = w;
    } else __atomic_sub_fetch(&__nptl_nthreads, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&workers_lock);
    if (syscall(SYS_rt_sigprocmask, SIG_SETMASK, &previous, NULL, _NSIG / 8)) _exit(126);
    if (rc >= 0) return 0;
    dispose(w);
    return error;
}

int pthread_detach(pthread_t id) {
    pthread_mutex_lock(&workers_lock);
    struct worker *w = *find_worker(id);
    int error = !w ? ESRCH : (w->detached || w->joining) ? EINVAL : 0;
    if (!error) w->detached = 1;
    pthread_mutex_unlock(&workers_lock);
    if (!error) collect_detached();
    return error;
}

static void abandon_join(void *raw) {
    struct worker *w = raw;
    pthread_mutex_lock(&workers_lock);
    w->joining = 0;
    pthread_mutex_unlock(&workers_lock);
}

static int join_worker(pthread_t id, void **out, clockid_t clock, const struct timespec *deadline, int poll) {
    if (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC) return EINVAL;
    if (id == pthread_self()) return EDEADLK;
    pthread_mutex_lock(&workers_lock);
    struct worker *w = *find_worker(id);
    int error = !w ? ESRCH : (w->detached || w->joining) ? EINVAL : 0;
    if (!error) w->joining = 1;
    pthread_mutex_unlock(&workers_lock);
    if (error) return error;
    __pthread_unwind_buf_t unwind = {0};
    if (__sigsetjmp_cancel(unwind.__cancel_jmp_buf, 0)) {
        abandon_join(w);
        __pthread_unwind_next(&unwind);
    }
    __pthread_register_cancel(&unwind);
    if (!poll) pthread_testcancel();
    int tid;
    while ((tid = __atomic_load_n(w->tid, __ATOMIC_ACQUIRE)) != 0) {
        if (poll) {
            error = EBUSY;
            break;
        }
        int mode = FUTEX_WAIT_BITSET | (clock == CLOCK_REALTIME ? FUTEX_CLOCK_REALTIME : 0);
        int previous;
        pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, &previous);
        long result = syscall(SYS_futex, w->tid, mode, tid, deadline, NULL, FUTEX_BITSET_MATCH_ANY);
        int failure = errno;
        pthread_setcanceltype(previous, NULL);
        if (result < 0 && failure != EAGAIN && failure != EINTR) {
            error = failure;
            break;
        }
    }
    __pthread_unregister_cancel(&unwind);
    if (error) {
        abandon_join(w);
        return error;
    }
    if (out) *out = w->result;
    pthread_mutex_lock(&workers_lock);
    *find_worker(id) = w->next;
    pthread_mutex_unlock(&workers_lock);
    dispose(w);
    return 0;
}

int pthread_join(pthread_t id, void **out) {
    return join_worker(id, out, CLOCK_MONOTONIC, NULL, 0);
}

int pthread_tryjoin_np(pthread_t id, void **out) {
    return join_worker(id, out, CLOCK_MONOTONIC, NULL, 1);
}

int pthread_timedjoin_np(pthread_t id, void **out, const struct timespec *deadline) {
    return join_worker(id, out, CLOCK_REALTIME, deadline, 0);
}

int pthread_clockjoin_np(pthread_t id, void **out, clockid_t clock, const struct timespec *deadline) {
    return join_worker(id, out, clock, deadline, 0);
}

int pthread_getattr_np(pthread_t id, pthread_attr_t *attr) {
    pthread_mutex_lock(&workers_lock);
    struct worker *w = *find_worker(id);
    if (!w) {
        pthread_mutex_unlock(&workers_lock);
        __typeof__(&pthread_getattr_np) original = dlsym(RTLD_NEXT, "pthread_getattr_np");
        return original ? original(id, attr) : ENOTSUP;
    }
    int rc = pthread_attr_init(attr);
    if (!rc) rc = pthread_attr_setstack(attr, (char *)w->mapping + w->guard, w->size);
    if (!rc) rc = pthread_attr_setguardsize(attr, w->guard);
    if (!rc) rc = pthread_attr_setdetachstate(attr, w->detached ? PTHREAD_CREATE_DETACHED : PTHREAD_CREATE_JOINABLE);
    pthread_mutex_unlock(&workers_lock);
    return rc;
}
