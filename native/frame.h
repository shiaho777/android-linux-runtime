#include <stdint.h>

enum { WIDTH = 640, HEIGHT = 480, PIXELS = WIDTH * HEIGHT, FRAME_BYTES = PIXELS * 4 };

static inline void grayscale(uint8_t *data) {
    for (int i = 0; i < FRAME_BYTES; i += 4) {
        unsigned value = (29 * data[i] + 150 * data[i+1] + 77 * data[i+2]) >> 8;
        data[i] = data[i+1] = data[i+2] = value;
    }
}
