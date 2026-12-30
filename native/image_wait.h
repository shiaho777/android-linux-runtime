#include <asm/hwcap.h>
#include <linux/auxvec.h>

struct kernel_wait {
    long call, args[6], result;
    uint64_t sp, tls;
    int tid, completed;
    uintptr_t top;
    uint32_t depth, returned;
    uint32_t stride[256];
    long timeout[2];
    struct pollfd fds[128];
    int deliver;
};

_Static_assert(offsetof(struct kernel_wait, tid) == 80 && offsetof(struct kernel_wait, completed) == 84, "wait ABI");

_Static_assert(offsetof(struct kernel_wait, top) == 88 && offsetof(struct kernel_wait, stride) == 104, "Frame replay ABI");

static struct kernel_wait jobs[128];
static int rearmed, pac_available;
static struct {
    uint32_t version, hw_pac, native, polls, readable, idle, futexes, parked;
    uint32_t changed, unsupported, eventfds, groups, bitsets, expired, masked, other;
    uint32_t scanned, chains, frames, truncated, built, returns, origins, restarted;
    uint32_t endpoints, pairs, watches, echoed;
} totals;
_Static_assert(sizeof totals == 112, "wait report");

extern long alr_wait_thread(long, long, int *, long, int *, const struct child_registers *, struct kernel_wait *);

static int event_files[4096];
static unsigned event_values[4096];

static int mapped[4096];

static int configure_endpoint(int fd, int flags) {
    long need = (flags & O_CLOEXEC) ? FD_CLOEXEC : 0;
    return !operation(__NR_fcntl, fd, F_SETFD, need, 0, 0, 0) &&
        !operation(__NR_fcntl, fd, F_SETFL, flags & O_NONBLOCK, 0, 0, 0) &&
        operation(__NR_fcntl, fd, F_GETFD, 0, 0, 0, 0) == need &&
        (operation(__NR_fcntl, fd, F_GETFL, 0, 0, 0, 0) & O_NONBLOCK) == (flags & O_NONBLOCK);
}

static int reopen_watch(const struct endpoint *e) {
    int fd = operation(__NR_openat, AT_FDCWD, (long)e->path, O_DIRECTORY | O_PATH | O_NOFOLLOW | O_CLOEXEC, 0, 0, 0);
    struct stat info;
    if (fd < 3 || fd > 9999 || operation(__NR_fstat, fd, (long)&info, 0, 0, 0, 0) ||
        info.st_dev != e->device || info.st_ino != e->inode || !S_ISDIR(info.st_mode)) return 0;
    char path[20] = "/proc/self/fd/";
    int pos = 14;
    for (int div = 1000; div; div /= 10) {
        if (fd >= div) path[pos++] = '0' + (fd / div) % 10;
    }
    int file = operation(__NR_inotify_init1, e->flags, 0, 0, 0, 0, 0);
    if (file < 3 || operation(__NR_inotify_add_watch, file, (long)path, e->mask, 0, 0, 0) != 1) return 0;
    if (operation(__NR_close, fd, 0, 0, 0, 0, 0) || !configure_endpoint(file, e->flags)) return 0;
    mapped[e->fd] = file;
    totals.watches++;
    return 1;
}

static int reopen_pair(const struct endpoint *e) {
    int pair[2];
    if (operation(__NR_socketpair, AF_UNIX, e->type | SOCK_CLOEXEC, 0, (long)pair, 0, 0) ||
        !configure_endpoint(pair[0], e->flags) || !configure_endpoint(pair[1], e->remote)) return 0;
    totals.pairs++;
    for (int i = 0; i < 2; ++i) {
        uint32_t marker = 0x414c5200U + i, got = 0;
        if (operation(__NR_sendto, pair[i], (long)&marker, 4, MSG_NOSIGNAL | MSG_DONTWAIT, 0, 0) != 4 ||
            operation(__NR_recvfrom, pair[1 - i], (long)&got, 4, MSG_DONTWAIT, 0, 0) != 4 || marker != got) return 0;
    }
    mapped[e->fd] = pair[0];
    mapped[e->peer] = pair[1];
    totals.echoed++;
    return 1;
}

static int prepare_poll(int count, struct kernel_wait *job, const struct child_registers *r) {
    if (r->x[3]) {
        ++totals.masked;
        return 0;
    }
    const struct poll_record *table = NULL;
    for (unsigned k = 0; k < record_count; k++) if (records[k].tid == r->tid) table = &records[k];
    if (!table || table->count != r->x[1] || (r->x[0] & 3) ||
        !covers(count, r->x[0], 3) || !data_range(count, r->x[0], table->count * sizeof(struct pollfd)) ||
        (r->x[2] && (!data_range(count, r->x[2], 16) || !covers(count, r->x[2], 3)))) return 0;
    const struct pollfd *old = (void *)r->x[0];
    for (unsigned j = 0; j < table->count; j++) {
        const struct pollfd *entry = table->fds + j;
        int fd = entry->fd;
        unsigned kind = (uint16_t)entry->revents;
        if (old[j].fd != fd || old[j].events != entry->events) return -1;
        if (kind == 65535 || fd > 4095) return 0;
        if ((kind == 0) != (fd < 0 || fd == channel.fd)) return -1;
        if (session_mode && fd >= 0 && ((kind == 65534) != (mapped[fd] != 0))) return -1;
        for (unsigned a = 0; a < j; a++) if (fd >= 0 && old[a].fd == fd) return 0;
    }
    for (unsigned j = 0; j < table->count; j++) {
        int fd = old[j].fd;
        unsigned kind = (uint16_t)table->fds[j].revents;
        job->fds[j] = old[j];
        if (!kind) continue;
        if (session_mode && kind == 65534) {
            job->fds[j].fd = mapped[fd];
            continue;
        }
        if (!event_files[fd]) {
            if (totals.eventfds >= 256) return -1;
            long current = operation(__NR_eventfd2, kind - 1, O_NONBLOCK | O_CLOEXEC, 0, 0, 0, 0);
            if (current < 3) return -1;
            event_files[fd] = current;
            event_values[fd] = kind;
            totals.eventfds++;
        }
        if (event_values[fd] != kind) return -1;
        job->fds[j].fd = event_files[fd];
    }
    job->call = __NR_ppoll;
    job->args[0] = (long)job->fds;
    job->args[1] = table->count;
    job->args[2] = (long)job->timeout;
    job->args[4] = 8;
    job->timeout[1] = 20000000;
    totals.polls++;
    return 1;
}

static int prepare_futex(int count, struct kernel_wait *job, const struct child_registers *r) {
    uint64_t word = r->x[0];
    unsigned flags = r->x[1];
    unsigned op = flags & FUTEX_CMD_MASK;
    if ((op != FUTEX_WAIT && op != FUTEX_WAIT_BITSET) ||
        (word & 3) || !covers(count, word, 3) || !data_range(count, word, 4)) return 0;
    if ((uint32_t)r->x[2] != *(const uint32_t *)word) {
        totals.changed++;
        return 0;
    }
    if (op == FUTEX_WAIT_BITSET) {
        if (!(uint32_t)r->x[5]) return 0;
        int clock = (flags & FUTEX_CLOCK_REALTIME) ? 0 : 1;
        if (operation(__NR_clock_gettime, clock, (long)job->timeout, 0, 0, 0, 0)) return -1;
        totals.bitsets++;
        job->args[5] = (uint32_t)r->x[5];
    } else if (flags & FUTEX_CLOCK_REALTIME) return 0;
    job->timeout[0] += 2;
    job->call = __NR_futex;
    job->args[0] = word;
    job->args[1] = flags;
    job->args[2] = (uint32_t)r->x[2];
    job->args[3] = (long)job->timeout;
    totals.futexes++;
    return 1;
}

static int release_parked(int n) {
    for (int i = 0; i < n; i++) {
        struct kernel_wait *job = jobs + i;
        if (job->call != __NR_futex) continue;
        int mode = job->args[1] & FUTEX_PRIVATE_FLAG;
        int first = i, members = 0;
        for (int j = 0; j < n; j++) {
            if (jobs[j].call != __NR_futex || jobs[j].args[0] != job->args[0] ||
                (jobs[j].args[1] & FUTEX_PRIVATE_FLAG) != mode) continue;
            if (j < first) first = j;
            members++;
        }
        if (i != first) continue;
        totals.groups++;
        for (int attempt = 0; members && attempt < 500; attempt++) {
            long released = operation(__NR_futex, job->args[0], FUTEX_WAKE | mode, members, 0, 0, 0);
            if (released < 0 || released > members) return 0;
            members -= released;
            totals.parked += released;
            if (!members) break;
            long sleep[2] = {0, 1000000};
            operation(__NR_nanosleep, (long)sleep, 0, 0, 0, 0, 0);
        }
    }
    return 1;
}

static int plan_frames(int count, const struct child_registers *r, struct kernel_wait *job) {
    uintptr_t fp = r->x[29], previous = r->sp, end = 0;
    for (int k = 0; k < count; ++k) {
        if (ranges[k].protection == 3 && r->sp - ranges[k].start < ranges[k].size)
            end = ranges[k].start + ranges[k].size;
    }
    totals.scanned++;
    while (fp) {
        if (!end || fp < previous || fp > end - 16 || fp - r->sp > (1 << 20) ||
            (fp & 15) || (job->depth && fp == previous) || job->depth == 256) break;
        const uint64_t *frame = (void *)fp;
        if (!frame[1]) break;
        job->stride[job->depth++] = fp - previous;
        previous = fp;
        fp = frame[0];
    }
    totals.frames += job->depth;
    if (fp || !job->depth) {
        totals.truncated++;
        job->depth = 0;
        return 1;
    }
    totals.chains++;
    if (!job->call) return 1;
    uint64_t length = (previous - r->sp + 16 + 65535) & ~65535ULL;
    long area = operation(__NR_mmap, 0, length + 65536, PROT_NONE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    if (area < 0 || operation(__NR_mprotect, area + 65536, length, PROT_READ | PROT_WRITE, 0, 0, 0)) return 0;
    job->top = area + 65536 + length;
    totals.built += job->depth;
    return 1;
}

static int rearm_threads(int count, int n) {
    rearmed = 1;
    totals.version = session_mode ? 3 : extended ? 2 : 1;
    for (unsigned j = 0; j < endpoint_count; ++j) {
        const struct endpoint *e = endpoints + j;
        int used = 0;
        for (unsigned a = 0; a < record_count; ++a) for (unsigned b = 0; b < records[a].count; ++b) {
            const struct pollfd *item = records[a].fds + b;
            if ((uint16_t)item->revents == 65534 && (item->fd == e->fd || (e->peer && item->fd == e->peer))) used = 1;
        }
        if (!used || !(e->type ? reopen_pair(e) : reopen_watch(e))) return 79;
        totals.endpoints++;
    }
    unsigned char restart[128] = {0};
    for (unsigned j = 0; j < origin_count; ++j) {
        const struct origin *o = origins + j;
        int i = 0;
        while (i < n && saved[i].tid != o->tid) ++i;
        if (i == n || saved[i].x[8] != __NR_restart_syscall || o->sp != saved[i].sp ||
            o->pc != saved[i].pc + 4 || *(const uint32_t *)saved[i].pc != 0xd4000001) return 75;
        for (unsigned k = 0; k < 6; ++k) if (o->args[k] != saved[i].x[k]) return 75;
        restart[i] = 1;
        totals.origins++;
    }
    totals.hw_pac = pac_available;
    for (unsigned j = 0; j < record_count; ++j) {
        int i = 0;
        while (i < n && saved[i].tid != records[j].tid) ++i;
        if (i == n || saved[i].x[8] != __NR_ppoll) return 61;
    }
    for (int i = 0; i < n; i++) {
        const struct child_registers *r = &saved[i];
        int result = 0;
        if (*(const uint32_t *)r->pc == 0xd4000001) {
            if (r->x[8] == __NR_ppoll) result = prepare_poll(count, jobs + i, r);
            else if (r->x[8] == __NR_futex) result = prepare_futex(count, jobs + i, r);
            else if (restart[i]) {
                result = prepare_futex(count, jobs + i, r);
                if (result == 1) totals.restarted++;
            } else totals.other++;
        }
        if (result < 0) return 62;
        if (!result) totals.unsupported++;
        if (extended && !plan_frames(count, r, &jobs[i])) return 76;
    }
    long flags = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
                 CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID;
    for (int i = 0; i < n; ++i) {
        struct kernel_wait *job = jobs + i;
        if (!job->call) continue;
        if (alr_wait_thread(flags, saved[i].sp, &job->tid, saved[i].tls, &job->tid, &saved[i], job) < 0)
            return 63;
    }
    if (!release_parked(n)) return 64;
    unsigned woke = 0;
    for (int i = 0; i < n; i++) {
        struct kernel_wait *job = &jobs[i];
        if (!job->call) continue;
        int tid;
        while ((tid = __atomic_load_n(&job->tid, __ATOMIC_ACQUIRE))) {
            long rc = operation(__NR_futex, (long)&job->tid, FUTEX_WAIT, tid, 0, 0, 0);
            if (rc && rc != -4 && rc != -11) return 65;
        }
        if (!__atomic_load_n(&job->completed, __ATOMIC_ACQUIRE) ||
            job->sp != saved[i].sp || job->tls != saved[i].tls) return 66;
        if (job->returned != job->depth) return 77;
        totals.returns += job->returned;
        totals.native++;
        if (job->call == __NR_futex) {
            if (!job->result) {
                ++woke;
                job->deliver = wake_mode;
            }
            else if (job->result == -110) totals.expired++;
            else return 67;
        } else if (job->result > 0) {
            int ready = 0;
            for (int j = 0; j < job->args[1]; j++) {
                if (job->fds[j].revents & (POLLERR | POLLHUP | POLLNVAL)) return 68;
                if (job->fds[j].revents) ++ready;
            }
            if (job->result != ready) return 68;
            job->deliver = 1;
            totals.readable++;
        } else if (!job->result) totals.idle++;
        else return 69;
    }
    if (woke != totals.parked || totals.built != totals.returns || !transfer(1, &totals, session_mode ? sizeof totals : extended ? 96 : 64)) return 70;
    return 0;
}
