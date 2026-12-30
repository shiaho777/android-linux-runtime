#include <fcntl.h>
#include <glob.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "frame.h"

static uint32_t pixels[PIXELS];

static int open_frame(void) {
    glob_t matches;
    if (glob("/sys/bus/pci/devices/*/resource2", 0, NULL, &matches)) return -1;
    int fd = -1;
    for (size_t i = 0; i < matches.gl_pathc; i++) {
        char *path = matches.gl_pathv[i];
        char *leaf = strrchr(path, '/') + 1;
        strcpy(leaf, "device");
        FILE *file = fopen(path, "r");
        if (!file) continue;
        char device[16];
        char *parsed = fgets(device, sizeof device, file);
        fclose(file);
        if (!parsed || strcmp(device, "0x1110\n")) continue;
        strcpy(leaf, "resource2");
        fd = open(path, O_RDWR | O_SYNC);
        break;
    }
    globfree(&matches);
    return fd;
}

int frame_server(void) {
    int fd = open_frame();
    if (fd < 0) return 30;
    volatile uint32_t *plane = mmap(NULL, FRAME_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (plane == MAP_FAILED) return 31;
    int fb = open("/dev/fb0", O_RDWR);
    if (fb < 0) return 32;
    char line[32];
    while (fgets(line, sizeof line, stdin)) {
        if (!strcmp(line, "pattern\n")) {
            for (int i = 0; i < PIXELS; i++)
                plane[i] = 0xff000000u | ((uint32_t)i * 7919u & 0xffffffu);
        } else if (!strcmp(line, "gray\n") || !strcmp(line, "present\n")) {
            for (int i = 0; i < PIXELS; i++) pixels[i] = plane[i];
            if (line[0] == 'g') {
                grayscale((uint8_t *)pixels);
                for (int i = 0; i < PIXELS; i++) plane[i] = pixels[i];
            } else if (pwrite(fb, pixels, FRAME_BYTES, 0) != FRAME_BYTES) return 33;
        } else if (!strcmp(line, "capture\n")) {
            if (pread(fb, pixels, FRAME_BYTES, 0) != FRAME_BYTES) return 34;
            for (int i = 0; i < PIXELS; i++) plane[i] = pixels[i];
        } else if (!strcmp(line, "host-gray\n")) {
            puts("BGRX_GRAY_640x480");
            fflush(stdout);
            continue;
        } else return 35;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        puts("OK");
        fflush(stdout);
    }
    close(fb);
    munmap((void *)plane, FRAME_BYTES);
    return 0;
}
