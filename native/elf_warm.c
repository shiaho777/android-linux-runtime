#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <jni.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct budget {
    jlong bytes, files, errors, adapter, regions, extra, directories;
    int remaining;
};

static int open_folder(const char *path) {
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    char link[48], actual[PATH_MAX];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, actual, sizeof actual);
    if (n <= 0 || (size_t)n != strlen(path) || memcmp(path, actual, n)) {
        close(fd);
        return -1;
    }
    return fd;
}

static int regular(int dir, const char *name, struct stat *st) {
    int path = openat(dir, name, O_PATH | O_NOFOLLOW | O_CLOEXEC);
    if (path < 0) return -1;
    int fd = -1;
    if (!fstat(path, st) && S_ISREG(st->st_mode) && st->st_size > 0) {
        char link[48];
        snprintf(link, sizeof link, "/proc/self/fd/%d", path);
        fd = open(link, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    }
    close(path);
    return fd;
}

static uint32_t read32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void advise_tables(int fd, off_t length, struct budget *b) {
    uint8_t header[12 + 4 * 32], record[12 + 16 * 128];
    if (length <= (192 << 10) || b->directories >= 256 || b->extra >= (12 << 20) ||
        pread(fd, header, sizeof header, 0) != sizeof header) return;
    int collection = !memcmp(header, "ttcf", 4);
    if (!collection && read32(header) != 65536 && memcmp(header, "OTTO", 4)) return;
    uint32_t count = collection ? read32(header + 8) : 1;
    if (!count || count > 32) return;
    uint64_t seen[384];
    unsigned used = 0;
    for (uint32_t i = 0; i < count && b->directories < 256; ++i) {
        off_t start = collection ? read32(header + 12 + 4*i) : 0;
        if (start > length - (off_t)sizeof record) continue;
        b->directories++;
        if (pread(fd, record, sizeof record, start) != sizeof record ||
            (read32(record) != 65536 && memcmp(record, "OTTO", 4))) continue;
        unsigned tables = record[4] * 256 + record[5];
        if (tables > 128) continue;
        for (unsigned j = 0; j < tables; ++j) {
            const uint8_t *entry = record + 12 + 16*j;
            if (memcmp(entry, "cmap", 4) && memcmp(entry, "name", 4) && memcmp(entry, "head", 4) &&
                memcmp(entry, "OS/2", 4) && memcmp(entry, "post", 4) && memcmp(entry, "maxp", 4) &&
                memcmp(entry, "hhea", 4) && memcmp(entry, "GSUB", 4) && memcmp(entry, "CFF ", 4)) continue;
            off_t offset = read32(entry + 8), size = read32(entry + 12);
            if (!size || offset > length - size || offset + size <= (192 << 10)) continue;
            if (offset < (192 << 10)) {
                size -= (192 << 10) - offset;
                offset = 192 << 10;
            }
            if (size > (256 << 10)) size = 256 << 10;
            uint64_t id = (uint64_t)offset << 32 | (uint32_t)size;
            unsigned k = 0;
            while (k < used && seen[k] != id) ++k;
            if (k < used) continue;
            if (used == sizeof seen / sizeof seen[0] || b->extra >= (12 << 20) || b->regions >= 768) return;
            seen[used++] = id;
            if (size > (12 << 20) - b->extra) size = (12 << 20) - b->extra;
            if (posix_fadvise(fd, offset, size, POSIX_FADV_WILLNEED)) b->errors++;
            else {
                b->extra += size;
                b->regions++;
            }
        }
    }
}

static void fonts(int dir, int depth, struct budget *b) {
    DIR *items = fdopendir(dir);
    if (!items) {
        b->errors++;
        close(dir);
        return;
    }
    struct dirent *item;
    while (b->remaining > 0 && b->bytes < (20 << 20) && (item = readdir(items))) {
        b->remaining--;
        const char *name = item->d_name;
        if (*name == '.') continue;
        if (depth && (item->d_type == DT_DIR || item->d_type == DT_UNKNOWN)) {
            int next = openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (next >= 0) {
                fonts(next, depth - 1, b);
                continue;
            }
        }
        const char *ext = strrchr(name, '.');
        if (!ext || (strcasecmp(ext, ".ttf") && strcasecmp(ext, ".ttc") &&
            strcasecmp(ext, ".otf") && strcasecmp(ext, ".t1") && strcasecmp(ext, ".pfb") &&
            strcasecmp(ext, ".afm"))) continue;
        struct stat st;
        int fd = regular(dir, name, &st);
        if (fd < 0) continue;
        if (st.st_uid == getuid()) {
            off_t size = st.st_size < (192 << 10) ? st.st_size : (192 << 10);
            if (size > (20 << 20) - b->bytes) size = (20 << 20) - b->bytes;
            if (posix_fadvise(fd, 0, size, POSIX_FADV_WILLNEED)) b->errors++;
            else {
                b->bytes += size;
                b->files++;
                if (!strcasecmp(ext, ".ttc") || !strcasecmp(ext, ".ttf") || !strcasecmp(ext, ".otf"))
                    advise_tables(fd, st.st_size, b);
            }
        }
        close(fd);
    }
    closedir(items);
}

JNIEXPORT jlongArray JNICALL Java_org_andmx_runtime_FileIntegrity_adviseLaunch(
        JNIEnv *env, jclass type, jstring libraries, jstring directory) {
    struct budget b = {.remaining = 512};
    const char *base = (*env)->GetStringUTFChars(env, libraries, NULL);
    if (!base) return NULL;
    int dir = open_folder(base);
    (*env)->ReleaseStringUTFChars(env, libraries, base);
    if (dir >= 0) {
        struct stat st;
        int fd = regular(dir, "libalr_gnu.so", &st);
        if (fd >= 0) {
            off_t size = st.st_size < (2 << 20) ? st.st_size : (2 << 20);
            if (!posix_fadvise(fd, 0, size, POSIX_FADV_WILLNEED)) b.adapter = size;
            close(fd);
        }
        close(dir);
    }
    if (!b.adapter) b.errors++;
    if (directory) {
        const char *path = (*env)->GetStringUTFChars(env, directory, NULL);
        if (!path) return NULL;
        int root = open_folder(path);
        (*env)->ReleaseStringUTFChars(env, directory, path);
        if (root >= 0) fonts(root, 5, &b);
        else b.errors++;
    }
    jlong stats[] = {b.bytes, b.files, b.errors, b.adapter, b.regions, b.extra};
    jlongArray result = (*env)->NewLongArray(env, 6);
    if (result) (*env)->SetLongArrayRegion(env, result, 0, 6, stats);
    return result;
}
