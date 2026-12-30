#define _GNU_SOURCE
#include <errno.h>
#include "elf_trace.h"
#include <link.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

extern char _rtld_global[];
extern void *__libc_malloc(size_t);
static uintptr_t libc;
static pthread_mutex_t *locks[3];

static int identified(struct dl_phdr_info *info, const unsigned char *expected) {
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) *ph = info->dlpi_phdr + i;
        if (ph->p_type != PT_NOTE) continue;
        const unsigned char *p = (const unsigned char *)(info->dlpi_addr + ph->p_vaddr);
        size_t left = ph->p_filesz;
        while (left >= sizeof(ElfW(Nhdr))) {
            ElfW(Nhdr) note;
            memcpy(&note, p, sizeof note);
            p += sizeof note;
            left -= sizeof note;
            size_t size = ((note.n_namesz + 3UL) & ~3UL) + ((note.n_descsz + 3UL) & ~3UL);
            if (size > left) break;
            if (note.n_type == NT_GNU_BUILD_ID && note.n_namesz == 4 && note.n_descsz == 20 &&
                !memcmp(p, "GNU", 4) && !memcmp(p + 4, expected, 20)) return 1;
            p += size;
            left -= size;
        }
    }
    return 0;
}

struct glibc_layout {
    unsigned char runtime[20], loader[20];
    uintptr_t allocate, release, prepare, parent, child, global, load, write, tls;
    uint32_t size, tid, keys;
};

static const struct glibc_layout layouts[] = {
#include "ubuntu_layouts.h"
};

static const struct glibc_layout *layout;

static int locate(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    const struct glibc_layout *candidate = data;
    if (info->dlpi_addr + candidate->allocate == (uintptr_t)__libc_malloc && identified(info, candidate->runtime))
        libc = info->dlpi_addr;
    if (info->dlpi_addr + candidate->global == (uintptr_t)_rtld_global && identified(info, candidate->loader)) {
        _Static_assert(sizeof(pthread_mutex_t) == 48, "AArch64 glibc mutex layout");
        locks[0] = (pthread_mutex_t *)(_rtld_global + candidate->load);
        locks[1] = (pthread_mutex_t *)(_rtld_global + candidate->write);
        locks[2] = (pthread_mutex_t *)(_rtld_global + candidate->tls);
    }
    return 0;
}

__attribute__((constructor)) static void glibc_layout(void) {
    elf_trace('C');
    for (size_t i = 0; i < sizeof layouts / sizeof layouts[0]; ++i) {
        libc = 0;
        memset(locks, 0, sizeof locks);
        dl_iterate_phdr(locate, (void *)&layouts[i]);
        if (libc && locks[0]) {
            layout = &layouts[i];
            break;
        }
    }
}

__attribute__((visibility("hidden"))) int alr_glibc_supported(void) {
    return layout != NULL;
}

__attribute__((visibility("hidden"))) int alr_thread_layout(uint32_t size, uint32_t tid, uint32_t keys) {
    return layout && layout->size == size && layout->tid == tid && layout->keys == keys;
}

__attribute__((visibility("hidden"))) void alr_free_thread(void) {
    if (layout) ((void (*)(void))(libc + layout->release))();
}

__attribute__((visibility("hidden"))) int alr_fork_prepare(void) {
    if (!layout) return ENOTSUP;
    for (unsigned i = 0; i < 1000; ++i) {
        int n = 0, rc = 0;
        while (n < 3 && !(rc = pthread_mutex_trylock(locks[n]))) ++n;
        if (n == 3) {
            ((void (*)(void))(libc + layout->prepare))();
            return 0;
        }
        while (n) pthread_mutex_unlock(locks[--n]);
        if (rc != EBUSY) return rc;
        struct timespec delay = {0, 1000000};
        syscall(SYS_nanosleep, &delay, NULL);
    }
    return EAGAIN;
}

__attribute__((visibility("hidden"))) void alr_fork_finish(int child) {
    if (child) {
        ((void (*)(void))(libc + layout->child))();
        for (int i = 0; i < 3; ++i) {
            unsigned depth = locks[i]->__data.__count;
            *locks[i] = (pthread_mutex_t)PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
            while (depth > 1) {
                if (pthread_mutex_lock(locks[i])) _exit(126);
                --depth;
            }
        }
    } else {
        ((void (*)(void))(libc + layout->parent))();
        for (int i = 2; i >= 0; --i)
            if (pthread_mutex_unlock(locks[i])) _exit(126);
    }
}
