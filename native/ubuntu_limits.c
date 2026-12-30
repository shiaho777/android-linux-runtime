#include <errno.h>
#include <stddef.h>

static int unavailable(void) {
    errno = ENOSYS;
    return -1;
}

#ifndef ALR_GNU
int mount_setattr(void) { return unavailable(); }
int move_mount(void) { return unavailable(); }
int open_tree(void) { return unavailable(); }
int pidfd_open(void) { return unavailable(); }
int pidfd_send_signal(void) { return unavailable(); }
int fts64_set(void) { return unavailable(); }
int fts64_close(void) { return unavailable(); }
void *fts64_open(void) { errno = ENOSYS; return NULL; }
void *fts64_read(void) { errno = ENOSYS; return NULL; }

struct allocation_info { size_t fields[10]; };

struct allocation_info mallinfo2(void) {
    errno = ENOSYS;
    return (struct allocation_info){0};
}

size_t parse_printf_format(const char *format, size_t n, int *types) {
    (void)format;
    (void)n;
    (void)types;
    errno = ENOSYS;
    return 0;
}

#endif

#include <sys/shm.h>

int shmget(key_t key, size_t size, int flags) {
    (void)key;
    (void)size;
    (void)flags;
    return unavailable();
}

void *shmat(int id, const void *address, int flags) {
    (void)id;
    (void)address;
    (void)flags;
    errno = ENOSYS;
    return (void *)-1;
}

int shmdt(const void *address) {
    (void)address;
    return unavailable();
}

int shmctl(int id, int cmd, struct shmid_ds *data) {
    (void)id;
    (void)cmd;
    (void)data;
    return unavailable();
}

#ifndef ALR_GNU
int fsopen(void) { return unavailable(); }
int fsconfig(void) { return unavailable(); }
int fsmount(void) { return unavailable(); }
int malloc_info(void) { return unavailable(); }
int pidfd_spawn(void) { return ENOSYS; }
int posix_spawnattr_setcgroup_np(void) { return ENOTSUP; }
int putsgent(void) { return unavailable(); }
void *fgetsgent(void) { errno = ENOSYS; return NULL; }

int getsgnam_r(const char *name, void *entry, char *buf, size_t length, void **result) {
    (void)name;
    (void)entry;
    (void)buf;
    (void)length;
    if (result) *result = NULL;
    return ENOSYS;
}
#endif
