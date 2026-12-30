typedef struct {
    char *data;
    unsigned size;
} buffer;

__attribute__((import_module("wasi_snapshot_preview1"), import_name("fd_read")))
extern int fd_read(unsigned, buffer *, unsigned, unsigned *);
__attribute__((import_module("wasi_snapshot_preview1"), import_name("fd_write")))
extern int fd_write(unsigned, buffer *, unsigned, unsigned *);

int run(void) {
    char bytes[4096];
    buffer in = {bytes, sizeof bytes};
    unsigned lines = 0, n;
    for (;;) {
        if (fd_read(0, &in, 1, &n)) return 1;
        if (!n) break;
        for (unsigned i = 0; i < n; i++) lines += bytes[i] == '\n';
    }
    char digits[12];
    unsigned start = sizeof digits;
    digits[--start] = '\n';
    do {
        digits[--start] = '0' + lines % 10;
        lines /= 10;
    } while (lines);
    buffer out = {digits + start, sizeof digits - start};
    return fd_write(1, &out, 1, &n) || n != out.size;
}
