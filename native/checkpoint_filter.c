#include <stdint.h>

extern void alr_checkpoint(void);
extern void alr_write(const void *, unsigned long);
extern int alr_pid(void);

static uint8_t frame[2][256][256];

static __attribute__((noinline)) int filter(int pause, int origin) {
    volatile int history[9];
    history[0] = origin;
    for (int pass = 0; pass < 8; pass++) {
        uint8_t (*src)[256] = frame[pass & 1];
        uint8_t (*dst)[256] = frame[1 - (pass & 1)];
        for (int y = 1; y < 255; y++) {
            for (int x = 1; x < 255; x++) {
                dst[y][x] = (4 * src[y][x] + src[y-1][x] + src[y+1][x] + src[y][x-1] + src[y][x+1]) / 8;
            }
        }
        history[pass + 1] = alr_pid();
        if (pause && pass == 2) alr_checkpoint();
    }
    for (int i = 0; i < 9; i++) {
        int pid = history[i];
        alr_write(&pid, sizeof pid);
    }
    alr_write(frame[0], sizeof frame[0]);
    return 0;
}

int alr_main(uint64_t seed, int pause) {
    for (unsigned y = 0; y < 256; y++)
        for (unsigned x = 0; x < 256; x++)
            frame[0][y][x] = (uint8_t)((x * y + x + y * 3) ^ (seed >> ((x & 7) * 8)));
    return filter(pause, alr_pid());
}
