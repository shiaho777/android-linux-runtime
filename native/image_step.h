#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>

struct channel {
    int fd, cloexec, nonblock, length;
};

static unsigned char queued[65536], received[65536 + 32];
static int peer;
static struct channel channel;

static int restore_channel(void) {
    int fd[2];
    if (!transfer(0, &channel, sizeof channel) || channel.fd < 3 || channel.fd > 4095 ||
        (channel.cloexec & ~FD_CLOEXEC) || (channel.nonblock & ~O_NONBLOCK) ||
        channel.length < 1 || channel.length > (int)sizeof queued ||
        !transfer(0, queued, channel.length)) return 43;
    if (operation(__NR_socketpair, AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, (long)fd, 0, 0)) return 44;
    int writer = fd[1] == channel.fd ? fd[0] : fd[1];
    peer = writer;
    int reader = fd[1] == channel.fd ? fd[1] : fd[0];
    if (reader != channel.fd) {
        if (operation(__NR_fcntl, channel.fd, F_GETFD, 0, 0, 0, 0) != -9 ||
            operation(__NR_dup3, reader, channel.fd, O_CLOEXEC, 0, 0, 0) != channel.fd) return 45;
        operation(__NR_close, reader, 0, 0, 0, 0, 0);
    }
    if (operation(__NR_fcntl, channel.fd, F_SETFD, channel.cloexec, 0, 0, 0) ||
        operation(__NR_fcntl, channel.fd, F_SETFL, channel.nonblock, 0, 0, 0) ||
        operation(__NR_fcntl, channel.fd, F_GETFD, 0, 0, 0, 0) != channel.cloexec ||
        (operation(__NR_fcntl, channel.fd, F_GETFL, 0, 0, 0, 0) & O_NONBLOCK) != channel.nonblock)
        return 46;
    if (operation(__NR_sendto, writer, (long)queued, channel.length, MSG_DONTWAIT | MSG_NOSIGNAL, 0, 0)
        != channel.length) return 47;
    struct pollfd wait = {channel.fd, POLLIN, 0};
    long timeout[2] = {0, 0};
    if (operation(__NR_ppoll, (long)&wait, 1, (long)timeout, 0, 8, 0) != 1 || wait.revents != POLLIN)
        return 48;
    if (operation(__NR_recvfrom, channel.fd, (long)received, channel.length, MSG_DONTWAIT | MSG_PEEK, 0, 0)
        != channel.length) return 49;
    for (int i = 0; i < channel.length; i++) if (received[i] != queued[i]) return 50;
    return 0;
}

struct poll_record {
    uint32_t tid, count;
    struct pollfd fds[128];
};
static struct poll_record waiting, records[128];
static uint32_t record_count;
static int extended;
static int session_mode, wake_mode;
static struct endpoint {
    int32_t fd, peer, type, flags, remote, mask, length, reserved;
    uint64_t device, inode;
    char path[472];
} endpoints[128];
static uint32_t endpoint_count;
_Static_assert(offsetof(struct endpoint, path) == 48, "Endpoint record");
static struct origin {
    uint32_t tid, call;
    uint64_t args[6], sp, pc;
} origins[128];
static uint32_t origin_count;
_Static_assert(sizeof(struct origin) == 72, "Wait record");

static int read_record(struct poll_record *entry) {
    return transfer(0, entry, 8) && entry->count <= 128 &&
        transfer(0, entry->fds, sizeof(struct pollfd) * entry->count);
}

static int query_window(int poll_state) {
    uint32_t logical[3], request[2], forwarded[2], reply[8];
    if (!transfer(0, logical, sizeof logical) || !logical[0] || !logical[1] || !logical[2]) return 53;
    if (poll_state == 49 && !read_record(&waiting)) return 60;
    extended = poll_state >= 51;
    session_mode = poll_state >= 52;
    wake_mode = poll_state == 53;
    if (poll_state >= 50) {
        if (!transfer(0, &record_count, 4) || record_count > 128) return 60;
        for (unsigned i = 0; i < record_count; i++) {
            if (!read_record(&records[i]) || !records[i].tid || !records[i].count) return 60;
            for (unsigned j = 0; j < i; j++) if (records[j].tid == records[i].tid) return 60;
        }
    }
    if (extended) {
        if (!transfer(0, &origin_count, 4) || origin_count > 128 ||
            !transfer(0, origins, origin_count * sizeof(struct origin))) return 60;
        for (unsigned i = 0; i < origin_count; i++) {
            if (!origins[i].tid || origins[i].call != __NR_futex) return 60;
            for (unsigned j = 0; j < i; j++) if (origins[i].tid == origins[j].tid) return 60;
        }
    }
    if (session_mode) {
        if (!transfer(0, &endpoint_count, 4) || endpoint_count > 128) return 78;
        for (unsigned i = 0; i < endpoint_count; i++) {
            struct endpoint *e = endpoints + i;
            if (!transfer(0, e, 48) || e->fd < 3 || e->fd > 4095 || e->fd == channel.fd || e->reserved ||
                ((e->flags | e->remote) & ~(O_CLOEXEC | O_NONBLOCK))) return 78;
            if (e->type == 0) {
                if (e->length < 1 || e->length > 471 || e->peer || e->remote || !e->mask ||
                    (e->mask & ~0x04000fff) || !e->inode || !transfer(0, e->path, e->length)) return 78;
                if (e->path[0] != '/') return 78;
                for (int j = 0; j < e->length; j++) if (!e->path[j]) return 78;
            } else if ((e->type != SOCK_STREAM && e->type != SOCK_DGRAM) || e->length || e->mask || e->inode ||
                       e->device || e->peer < 3 || e->peer > 4095 || e->peer == channel.fd || e->peer == e->fd) return 78;
            for (unsigned j = 0; j < i; j++) {
                const struct endpoint *old = endpoints + j;
                if (e->fd == old->fd || e->fd == old->peer ||
                    (e->peer && (e->peer == old->fd || e->peer == old->peer))) return 78;
            }
        }
    }
    request[0] = 14 | (2 << 16);
    request[1] = logical[0];
    if (operation(__NR_sendto, channel.fd, (long)request, 8, MSG_DONTWAIT | MSG_NOSIGNAL, 0, 0) != 8 ||
        operation(__NR_recvfrom, peer, (long)forwarded, 8, MSG_DONTWAIT, 0, 0) != 8 ||
        forwarded[0] != request[0] || forwarded[1] != request[1] || !transfer(1, forwarded, 8)) return 54;
    if (!transfer(0, reply, 32) || (reply[0] & 255) != 1 || reply[1] || reply[2] != logical[1] ||
        (reply[0] >> 16) != (uint16_t)(logical[2] + 1) || !(reply[4] & 65535) || !(reply[4] >> 16)) return 55;
    int total = channel.length + 32;
    if (operation(__NR_sendto, peer, (long)reply, 32, MSG_DONTWAIT | MSG_NOSIGNAL, 0, 0) != 32 ||
        operation(__NR_recvfrom, channel.fd, (long)received, total, MSG_DONTWAIT | MSG_PEEK, 0, 0) != total) return 56;
    for (int i = 0; i < channel.length; i++) if (received[i] != queued[i]) return 57;
    for (int i = 0; i < 32; i++) if (received[channel.length + i] != ((unsigned char *)reply)[i]) return 58;
    if (!transfer(1, received + channel.length, 32)) return 59;
    if (extended) {
        unsigned char drained[4096];
        for (int pos = 0; pos < total;) {
            int length = total - pos < 4096 ? total - pos : 4096;
            long got = operation(__NR_recvfrom, channel.fd, (long)drained, length, MSG_DONTWAIT, 0, 0);
            if (got <= 0 || got > length) return 71;
            for (long j = 0; j < got; j++) if (drained[j] != received[pos + j]) return 71;
            pos += got;
        }
        if (operation(__NR_recvfrom, channel.fd, (long)drained, 1, MSG_DONTWAIT, 0, 0) != -11) return 71;
        if (operation(__NR_sendto, channel.fd, (long)request, 8, MSG_DONTWAIT | MSG_NOSIGNAL, 0, 0) != 8 ||
            operation(__NR_recvfrom, peer, (long)forwarded, 8, MSG_DONTWAIT, 0, 0) != 8 ||
            forwarded[0] != request[0] || forwarded[1] != request[1] || !transfer(1, forwarded, 8)) return 72;
        if (!transfer(0, reply, 32) || (reply[0] & 255) != 1 || reply[1] || reply[2] != logical[1] ||
            (reply[0] >> 16) != (uint16_t)(logical[2] + 2) || !(reply[4] & 65535) || !(reply[4] >> 16)) return 73;
        if (operation(__NR_sendto, peer, (long)reply, 32, MSG_DONTWAIT | MSG_NOSIGNAL, 0, 0) != 32 ||
            operation(__NR_recvfrom, channel.fd, (long)drained, 32, MSG_PEEK | MSG_DONTWAIT, 0, 0) != 32) return 74;
        for (int j = 0; j < 32; j++) if (drained[j] != ((unsigned char *)reply)[j]) return 74;
        if (!transfer(1, drained, 32)) return 74;
    }
    return 0;
}

enum step_stop { LIMIT, SYSTEM_CALL, UNSUPPORTED, UNMAPPED, RESTART, STORE, AUTHENTICATE };

struct progress {
    uint64_t tid, begin, end, x0, sp, nzcv;
    uint32_t steps, reason, call, waiting;
};

_Static_assert(sizeof(struct progress) == 64, "PC progress");

static int condition(unsigned code, uint64_t flags) {
    unsigned n = flags >> 31 & 1, z = flags >> 30 & 1;
    unsigned c = flags >> 29 & 1, v = flags >> 28 & 1;
    unsigned result;
    switch (code >> 1) {
        case 0: result = z; break;
        case 1: result = c; break;
        case 2: result = n; break;
        case 3: result = v; break;
        case 4: result = c && !z; break;
        case 5: result = n == v; break;
        case 6: result = !z && n == v; break;
        default: return 1;
    }
    return result ^ (code & 1);
}

static int data_range(int count, uint64_t address, uint64_t bytes) {
    for (int i = 0; i < count; i++) {
        const struct region *r = &ranges[i];
        if ((r->protection & 1) && bytes <= r->size && address - r->start <= r->size - bytes) return 1;
    }
    return 0;
}

static int poll_channel(int count, const struct child_registers *r) {
    if (!channel.length || r->x[8] != __NR_ppoll || !r->x[1] || r->x[1] > 1024 ||
        (r->x[0] & 3) || !data_range(count, r->x[0], sizeof(struct pollfd) * r->x[1])) return 0;
    const struct pollfd *fds = (void *)r->x[0];
    for (unsigned i = 0; i < r->x[1]; i++)
        if (fds[i].fd == channel.fd && (fds[i].events & POLLIN)) return 1;
    return 0;
}

static struct pollfd selected[128];
static uint64_t poll_base, poll_end;
static uint64_t timeout_base;

static int read_value(int count, uint64_t address, unsigned bytes, uint64_t *out) {
    if ((address & (bytes - 1)) || !data_range(count, address, bytes)) return 0;
    if (timeout_base && address < timeout_base + 16 && address + bytes > timeout_base) return 0;
    uint64_t value = bytes == 4 ? *(const uint32_t *)address : *(const uint64_t *)address;
    if (poll_base && address < poll_end && address + bytes > poll_base) {
        for (unsigned i = 0; i < bytes; ++i) {
            uint64_t position = address + i;
            if (position >= poll_base && position < poll_end && (position - poll_base) % 8 >= 6)
                ((unsigned char *)&value)[i] = ((unsigned char *)selected)[position - poll_base];
        }
    }
    *out = value;
    return 1;
}

static int resume_poll(int count, struct child_registers *r) {
    uint64_t address = r->x[0], length = r->x[1] * sizeof(struct pollfd);
    if (waiting.tid != r->tid || r->x[1] != waiting.count || r->x[3] ||
        !covers(count, address, 3) || !data_range(count, address, length) ||
        (r->x[2] && (!data_range(count, r->x[2], 16) || !covers(count, r->x[2], 3)))) return 0;
    const struct pollfd *old = (void *)address;
    int found = 0;
    for (unsigned i = 0; i < waiting.count; i++) {
        const struct pollfd *entry = waiting.fds + i;
        unsigned kind = (uint16_t)entry->revents;
        if (entry->fd != old[i].fd || entry->events != old[i].events || kind == 65535) return 0;
        if (entry->fd == channel.fd) found++;
        if ((kind == 0) != (entry->fd < 0 || entry->fd == channel.fd)) return 0;
        for (unsigned j = 0; j < i; ++j)
            if (entry->fd >= 0 && entry->fd == old[j].fd) return 0;
    }
    if (found != 1) return 0;
    int ready_at = -1;
    for (unsigned i = 0; i < waiting.count; i++) {
        unsigned kind = (uint16_t)waiting.fds[i].revents;
        selected[i] = old[i];
        if (old[i].fd == channel.fd) ready_at = i;
        if (kind) {
            long fd = operation(__NR_eventfd2, kind - 1, O_NONBLOCK | O_CLOEXEC, 0, 0, 0, 0);
            if (fd < 0) return 0;
            selected[i].fd = fd;
        }
    }
    long timeout[2] = {0, 0};
    long result = operation(__NR_ppoll, (long)selected, waiting.count, (long)timeout, 0, 8, 0);
    if (result <= 0 || !(selected[ready_at].revents & POLLIN)) return 0;
    poll_base = address;
    poll_end = address + length;
    timeout_base = r->x[2];
    r->x[0] = result;
    r->pc += 4;
    return 1;
}

#include "image_wait.h"

static int step(int count, struct child_registers *r, struct progress *p) {
    uint64_t pc = r->pc;
    if ((pc & 3) || !covers(count, pc, 5)) return UNMAPPED;
    uint32_t op = *(const uint32_t *)pc;
    uint64_t next = pc + 4;
    unsigned rd = op & 31, rn = op >> 5 & 31, wide = op >> 31;
    uint64_t mask = wide ? UINT64_MAX : UINT32_MAX;
    uint64_t sign = (mask >> 1) + 1;
    if (op == 0xd4000001) {
        p->call = (uint32_t)r->x[8];
        if (!p->steps && rearmed) {
            struct kernel_wait *w = &jobs[r - saved];
            if (poll_channel(count, r)) p->waiting = 1;
            if (wake_mode && w->call == __NR_futex) {
                if (w->result || !w->completed || !w->deliver ||
                    (r->x[8] != __NR_futex && r->x[8] != __NR_restart_syscall) ||
                    (uint64_t)w->args[0] != r->x[0] || (uint64_t)w->args[1] != r->x[1] || w->args[2] != (uint32_t)r->x[2])
                    return SYSTEM_CALL;
                p->waiting = r->x[8] == __NR_restart_syscall ? 5 : 4;
                r->x[0] = w->result;
                r->pc = next;
                return 0;
            }
            if (!w->deliver) return SYSTEM_CALL;
            poll_base = r->x[0];
            poll_end = poll_base + r->x[1] * sizeof(struct pollfd);
            timeout_base = r->x[2];
            for (unsigned i = 0; i < r->x[1]; i++) selected[i] = w->fds[i];
            p->waiting = p->waiting ? 2 : 3;
            r->x[0] = w->result;
            r->pc = next;
            return 0;
        }
        if (!p->steps && poll_channel(count, r)) {
            p->waiting = 1;
            if (resume_poll(count, r)) {
                p->waiting = 2;
                return 0;
            }
        }
        return SYSTEM_CALL;
    }
    if ((op & 0x1f800000) == 0x11000000) {
        int subtract = op >> 30 & 1, flags = op >> 29 & 1;
        uint64_t a = (rn == 31 ? r->sp : r->x[rn]) & mask;
        uint64_t b = ((op >> 10) & 4095ULL) << ((op >> 22 & 1) * 12);
        uint64_t value = (subtract ? a - b : a + b) & mask;
        if (flags) {
            unsigned carry = subtract ? a >= b : value < a;
            unsigned overflow = !!((a ^ value) & (a ^ (subtract ? b : ~b)) & sign);
            r->pstate = ((!!(value & sign) * 8u + (!value) * 4u + carry * 2u + overflow) << 28);
        }
        if (rd != 31) r->x[rd] = value;
        else if (!flags) r->sp = value;
    } else if ((op & 0x7fe0ffe0) == 0x2a0003e0) {
        unsigned rm = op >> 16 & 31;
        if (rd != 31) r->x[rd] = rm == 31 ? 0 : r->x[rm] & mask;
    } else if ((op & 0x7f800000) == 0x52800000) {
        unsigned shift = (op >> 21 & 3) * 16;
        if (!wide && shift > 16) return UNSUPPORTED;
        if (rd != 31) r->x[rd] = ((op >> 5) & 65535ULL) << shift;
    } else if ((op & 0xff000010) == 0x54000000) {
        if (condition(op & 15, r->pstate)) next = pc + ((int32_t)(op << 8) >> 11);
    } else if ((op & 0x7e000000) == 0x34000000) {
        int nz = rd != 31 && (r->x[rd] & mask);
        if (nz == (int)(op >> 24 & 1)) next = pc + ((int32_t)(op << 8) >> 11);
    } else if ((op & 0x7e000000) == 0x36000000) {
        unsigned bit = wide * 32 + (op >> 19 & 31);
        unsigned set = rd == 31 ? 0 : r->x[rd] >> bit & 1;
        if (set == (op >> 24 & 1)) next = pc + ((int32_t)(op << 13) >> 16);
    } else if ((op & 0x7c000000) == 0x14000000) {
        next = pc + ((int32_t)(op << 6) >> 4);
        if (wide && covers(count, next, 5)) r->x[30] = pc + 4;
    } else if ((op & 0xfffffc1f) == 0xd65f0000 || (op & 0xfffffc1f) == 0xd61f0000) {
        if (rn == 31) return UNSUPPORTED;
        next = r->x[rn];
    } else if ((op & 0xbfc00000) == 0xb9400000) {
        unsigned bytes = op >> 30 == 3 ? 8 : 4;
        uint64_t base = rn == 31 ? r->sp : r->x[rn];
        uint64_t at = base + (op >> 10 & 4095) * bytes;
        uint64_t value;
        if ((rn == 31 && (base & 15)) || at < base || !read_value(count, at, bytes, &value)) return UNMAPPED;
        if (rd != 31) r->x[rd] = value;
    } else if ((op & 0xffc003e0) == 0xa8c003e0 || (op & 0xffc003e0) == 0xa94003e0) {
        unsigned second = op >> 10 & 31;
        int post = !(op & (1u << 24));
        int64_t offset = ((int32_t)(op << 10) >> 25) * 8;
        uint64_t at = r->sp + (post ? 0 : offset);
        if (rd == second) return UNSUPPORTED;
        uint64_t first, last;
        if ((r->sp & 15) || !read_value(count, at, 8, &first) || !read_value(count, at + 8, 8, &last)) return UNMAPPED;
        if (rd != 31) r->x[rd] = first;
        if (second != 31) r->x[second] = last;
        if (post) r->sp += offset;
    } else if ((op & 0xffc00000) == 0xf9000000 || (op & 0xffc00000) == 0xa9000000) {
        return STORE;
    } else if (op == 0xd50323bf || op == 0xd50323ff || op == 0xd65f0bff || op == 0xd65f0fff) {
        return AUTHENTICATE;
    } else if (op != 0xd503201f && (op & 0xffffff3f) != 0xd503241f) {
        return UNSUPPORTED;
    }
    if (next != pc + 4 && ((next & 3) || !covers(count, next, 5))) return UNMAPPED;
    r->pc = next;
    return 0;
}

static int advance(int count, int n) {
    for (int i = 0; i < n; ++i) {
        struct child_registers *r = &saved[i];
        poll_base = poll_end = timeout_base = 0;
        struct progress p = {.tid = r->tid, .begin = r->pc};
        if (r->x[0] >= (uint64_t)-516 && r->x[0] <= (uint64_t)-512 &&
            covers(count, r->pc - 4, 5) && *(const uint32_t *)(r->pc - 4) == 0xd4000001) {
            p.reason = RESTART;
            p.call = (uint32_t)r->x[8];
        } else {
            for (; p.steps < 64; ++p.steps) {
                p.reason = step(count, r, &p);
                if (p.reason) break;
            }
        }
        p.end = r->pc;
        p.x0 = r->x[0];
        p.sp = r->sp;
        p.nzcv = r->pstate & 0xf0000000;
        if (!transfer(1, &p, sizeof p)) return 51;
    }
    return !channel.length || transfer(1, received, channel.length) ? 0 : 52;
}
