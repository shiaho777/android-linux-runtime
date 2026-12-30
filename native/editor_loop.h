#include <poll.h>
#include <execinfo.h>

struct loop_record {
    uint32_t epoch, frames, roles, tid;
    struct {
        uint64_t offset;
        char module[112];
    } frame[32];
    uint32_t completed, ready, interrupted, active;
};

static struct loop_record *editor_loop;
static int (*next_poll)(struct pollfd *, nfds_t, int);

__attribute__((constructor)) static void observe_editor(void) {
    next_poll = dlsym(RTLD_NEXT, "poll");
    const char *mode = getenv("ALR_X11");
    if (!mode || strncmp(mode, "queue:/", 7)) return;
    void *area = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (area == MAP_FAILED) return;
    if (prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, area, 65536UL, "alr-editor-loop")) {
        munmap(area, 65536);
        return;
    }
    editor_loop = area;
}

static void record_dispatch(void) {
    void *trace[32];
    struct loop_record sample = {0};
    int count = backtrace(trace, 32);
    if (count < 2 || count == 32) return;
    for (int i = 0; i < count; ++i) {
        Dl_info info;
        if (!dladdr(trace[i], &info) || !info.dli_fname || !info.dli_fbase) return;
        const char *name = strrchr(info.dli_fname, '/');
        name = name ? name + 1 : info.dli_fname;
        if (!strcmp(name, "libalr_gnu.so")) continue;
        const char *symbol = info.dli_sname;
        if (symbol && !strcmp(symbol, "g_main_context_iteration")) {
            sample.frames = 0;
            sample.roles = 8;
            memset(sample.frame, 0, sizeof sample.frame);
        }
        if (!sample.roles) continue;
        if (symbol && !strcmp(symbol, "g_application_run")) sample.roles |= 1;
        if (symbol && strstr(symbol, "QCoreApplication4exec")) sample.roles |= 2;
        if (symbol && strstr(symbol, "QEventLoop4exec")) sample.roles |= 4;
        size_t length = strlen(name);
        if (!length || length >= sizeof sample.frame[0].module) return;
        memcpy(sample.frame[sample.frames].module, name, length);
        sample.frame[sample.frames++].offset = (uintptr_t)trace[i] - (uintptr_t)info.dli_fbase;
    }
    if (sample.frames < 2 || (sample.roles != 9 && sample.roles != 14)) return;
    sample.tid = getpid();
    sample.epoch = editor_loop->epoch + 1;
    sample.completed = editor_loop->completed;
    sample.ready = editor_loop->ready;
    sample.interrupted = editor_loop->interrupted;
    sample.active = 1;
    __atomic_store_n(&editor_loop->epoch, 0, __ATOMIC_RELEASE);
    memcpy((char *)editor_loop + 4, (char *)&sample + 4, sizeof sample - 4);
    __atomic_store_n(&editor_loop->epoch, sample.epoch, __ATOMIC_RELEASE);
}

int poll(struct pollfd *fds, nfds_t count, int timeout) {
    int saved = errno;
    __typeof__(next_poll) impl = next_poll ? next_poll : (__typeof__(next_poll))dlsym(RTLD_NEXT, "poll");
    if (!impl) { errno = ENOSYS; return -1; }
    int observe = editor_loop && timeout != 0 && syscall(SYS_gettid) == getpid() && !editor_loop->active;
    if (observe) record_dispatch();
    errno = saved;
    int result = impl(fds, count, timeout);
    if (observe && editor_loop->active) {
        if (result > 0) editor_loop->ready++;
        if (result == -1 && errno == EINTR) editor_loop->interrupted++;
        editor_loop->completed++;
        __atomic_store_n(&editor_loop->active, 0, __ATOMIC_RELEASE);
    }
    return result;
}
