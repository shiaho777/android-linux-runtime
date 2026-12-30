#include <asm/unistd.h>
#include <stdint.h>

extern void alr_checkpoint(void);
extern void alr_write(const void *, unsigned long);
extern int alr_pid(void);

static const int channel = 64;
static uint32_t setup[65536];

static long call(long op, long a, long b, long c) {
    register long x8 asm("x8") = op;
    register long x0 asm("x0") = a;
    register long x1 asm("x1") = b;
    register long x2 asm("x2") = c;
    asm volatile("svc 0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory", "cc");
    return x0;
}

int alr_transport(const char *path) {
    struct address { uint16_t family; char path[108]; } address;
    if (!path || path[0] != '/') return 0;
    address.family = 1;
    unsigned n = 0;
    while (n < sizeof(address.path) - 1 && path[n]) {
        address.path[n] = path[n];
        ++n;
    }
    if (path[n]) return 0;
    address.path[n] = 0;
    long fd = call(__NR_socket, 1, 1, 0);
    if (fd < 0 || call(__NR_connect, fd, (long)&address, n + 3) != 0) return 0;
    if (fd == channel) return 1;
    if (call(__NR_dup3, fd, channel, 0) != channel) return 0;
    return !call(__NR_close, fd, 0, 0);
}

static int transfer(int send, void *buffer, unsigned size) {
    while (size) {
        long n = call(send ? __NR_write : __NR_read, channel, (long)buffer, size);
        if (n == -4) continue;
        if (n <= 0) return 0;
        buffer = (uint8_t *)buffer + n;
        size -= n;
    }
    return 1;
}

static int event(const uint32_t *data, unsigned seq, uint32_t window) {
    return (data[0] & 255) == 28 && data[0] >> 16 == seq && data[1] == window && data[2] == 39;
}

static int property(const uint32_t *data, unsigned seq, uint32_t value, uint32_t pid) {
    return data[0] == (seq << 16 | 0x801) && data[1] == 2 && data[2] == 31 && !data[3] &&
        data[4] == 8 && data[8] == value && data[9] == pid;
}

static __attribute__((noinline)) int consume(uint32_t parent, uint32_t window, uint32_t value, uint32_t origin) {
    uint32_t first[10], second[10], notify[8];
    if (!transfer(0, notify, 32) || !event(notify, 2, window) || !transfer(0, first, 13)) return 41;
    volatile uint64_t frame = (uint64_t)value << 32 | origin;
    alr_checkpoint();
    if (frame != ((uint64_t)value << 32 | origin) || !transfer(0, (uint8_t *)first + 13, 27) ||
        !property(first, 3, value, origin)) return 42;
    if (!transfer(0, notify, 32) || !event(notify, 4, window) || !transfer(0, second, 40) ||
        !property(second, 5, value + 1, origin)) return 43;
    uint32_t query[6] = {6 << 16 | 20, window, 39, 31, 0, 2};
    if (!transfer(1, query, 24) || !transfer(0, second, 40) || !property(second, 6, value + 1, origin)) return 44;
    uint32_t tree[2] = {2 << 16 | 15, window};
    if (!transfer(1, tree, 8) || !transfer(0, second, 32) || second[0] >> 16 != 7 ||
        (second[0] & 255) != 1 || second[1] || second[3] != parent) return 45;
    uint32_t pid = alr_pid();
    uint32_t edit[8] = {8 << 16 | 18, window, 39, 31, 8, 8, value + 2, pid};
    if (!transfer(1, edit, 32) || !transfer(1, query, 24) || !transfer(0, notify, 32) ||
        !event(notify, 8, window) || !transfer(0, second, 40) || !property(second, 9, value + 2, pid)) return 46;
    uint32_t result[6] = {origin, pid, parent, window, value, second[8]};
    alr_write(result, sizeof(result));
    return 0;
}

int alr_main(uint64_t seed, int pause) {
    uint32_t parent = (uint32_t)seed;
    uint32_t value = seed >> 32;
    uint32_t origin = alr_pid();
    uint32_t hello[3] = {11 << 16 | 108, 0, 0};
    uint32_t header[2];
    if (!pause || !transfer(1, hello, 12) || !transfer(0, header, 8) || (header[0] & 255) != 1) return 35;
    unsigned words = header[1] >> 16;
    if (words < 8 || !transfer(0, setup, words * 4) || !(setup[2] & 1)) return 36;
    uint32_t window = setup[1] | 1;
    uint32_t create[9] = {9 << 16 | 1, window, parent, 0, 8 << 16 | 8, 1 << 16, 0, 1 << 11, 1 << 22};
    uint32_t edit[8] = {8 << 16 | 18, window, 39, 31, 8, 8, value, origin};
    uint32_t query[6] = {6 << 16 | 20, window, 39, 31, 0, 2};
    if (!transfer(1, create, 36) || !transfer(1, edit, 32) || !transfer(1, query, 24)) return 37;
    edit[6]++;
    if (!transfer(1, edit, 32) || !transfer(1, query, 24)) return 38;
    int status = consume(parent, window, value, origin);
    return status ? status : setup[1] == (window & ~1u) ? 0 : 47;
}
