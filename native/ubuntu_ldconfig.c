#include <ctype.h>
#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct item {
    char *name;
    char *file;
    unsigned order;
};

struct record {
    uint32_t flags, key, path, reserved;
    uint64_t hwcap;
};

struct header {
    char magic[20];
    uint32_t count, length, endian, extension, reserved[3];
};

_Static_assert(sizeof(struct header) == 48 && sizeof(struct record) == 24, "cache layout");

static struct item *items;
static unsigned count;
static char root[PATH_MAX];

static void stop(const char *reason) {
    fprintf(stderr, "ldconfig: %s\n", reason);
    exit(1);
}

static int inside(const char *path) {
    size_t n = strlen(root);
    return !strncmp(path, root, n) && path[n] == '/';
}

static int matches(int fd, const char *name) {
    Elf64_Ehdr header;
    Elf64_Phdr ph[96];
    if (pread(fd, &header, sizeof header, 0) != sizeof header ||
        memcmp(header.e_ident, "\177ELF\2\1", 6) || header.e_type != ET_DYN ||
        header.e_machine != EM_AARCH64 || header.e_phentsize != sizeof *ph ||
        header.e_phnum > 96 || header.e_phoff > INT_MAX) return 0;
    ssize_t bytes = header.e_phnum * sizeof *ph;
    if (pread(fd, ph, bytes, header.e_phoff) != bytes) return 0;
    uint64_t strings = 0, length = 0, soname = UINT64_MAX;
    for (int i = 0; i < header.e_phnum; ++i) {
        if (ph[i].p_type != PT_DYNAMIC) continue;
        Elf64_Dyn dyn[256];
        size_t size = ph[i].p_filesz;
        if (size > sizeof dyn || ph[i].p_offset > INT_MAX ||
            pread(fd, dyn, size, ph[i].p_offset) != (ssize_t)size) return 0;
        for (size_t j = 0; j < size / sizeof *dyn && dyn[j].d_tag; ++j) {
            if (dyn[j].d_tag == DT_STRTAB) strings = dyn[j].d_un.d_ptr;
            if (dyn[j].d_tag == DT_STRSZ) length = dyn[j].d_un.d_val;
            if (dyn[j].d_tag == DT_SONAME) soname = dyn[j].d_un.d_val;
        }
    }
    size_t n = strlen(name) + 1;
    if (!strings || soname >= length || length - soname < n || n > NAME_MAX + 1) return 0;
    for (int i = 0; i < header.e_phnum; ++i) {
        if (ph[i].p_type != PT_LOAD || ph[i].p_vaddr > strings ||
            ph[i].p_offset > INT_MAX || ph[i].p_filesz > INT_MAX || length > ph[i].p_filesz) continue;
        uint64_t delta = strings - ph[i].p_vaddr;
        if (delta > ph[i].p_filesz - length) continue;
        char value[NAME_MAX + 1];
        return pread(fd, value, n, ph[i].p_offset + delta + soname) == (ssize_t)n && !memcmp(name, value, n);
    }
    return 0;
}

static void scan(const char *dir) {
    char folder[PATH_MAX], resolved[PATH_MAX];
    if (snprintf(folder, sizeof folder, "%s%s", root, dir) >= (int)sizeof folder) stop("directory too long");
    if (!realpath(folder, resolved)) {
        if (errno == ENOENT) return;
        stop("unreadable library directory");
    }
    if (!inside(resolved)) stop("redirected directory");
    DIR *list = opendir(resolved);
    if (!list) stop("cannot read library directory");
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(list);
        if (!entry) {
            if (errno) stop("incomplete directory");
            break;
        }
        const char *name = entry->d_name;
        if ((strncmp(name, "lib", 3) && strncmp(name, "ld-", 3)) || !strstr(name, ".so")) continue;
        char path[PATH_MAX];
        if (snprintf(path, sizeof path, "%s/%s", folder, name) >= (int)sizeof path) stop("library path too long");
        if (!realpath(path, resolved)) {
            if (errno == ENOENT) continue;
            stop("unreadable library path");
        }
        if (!inside(resolved)) stop("redirected library");
        int fd = open(resolved, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        struct stat st;
        if (fd < 0 || fstat(fd, &st)) stop("cannot inspect library");
        int ok = S_ISREG(st.st_mode) && matches(fd, name);
        close(fd);
        if (!ok) continue;
        if (count == 32768) stop("too many libraries");
        items[count] = (struct item){strdup(name), strdup(path + strlen(root)), count};
        if (!items[count].name || !items[count].file) stop("out of memory");
        count++;
    }
    closedir(list);
}

static int compare(const void *a, const void *b) {
    const struct item *x = a, *y = b;
    const unsigned char *p = (const unsigned char *)x->name, *q = (const unsigned char *)y->name;
    while (*p && *q) {
        if (isdigit(*p) && isdigit(*q)) {
            const unsigned char *s = p, *t = q;
            while (isdigit(*p)) p++;
            while (isdigit(*q)) q++;
            while (s < p && *s == '0') s++;
            while (t < q && *t == '0') t++;
            if (p-s != q-t) return (q-t) - (p-s);
            int diff = memcmp(t, s, p-s);
            if (diff) return diff;
        } else {
            if (!!isdigit(*p) != !!isdigit(*q)) return isdigit(*p) ? -1 : 1;
            if (*p != *q) return *q - *p;
            p++;
            q++;
        }
    }
    return *p || *q ? *q - *p : (int)x->order - (int)y->order;
}

int main(int argc, char **argv) {
    const char *base = getenv("ALR_ROOT");
    int index = argc == 4 && !strcmp(argv[1], "--verbose") ? 2 : 1;
    char actual[PATH_MAX], dir[PATH_MAX];
    if (!base || *base != '/' || argc != index + 2 || strcmp(argv[index], "-r") ||
        !realpath(base, root) || !realpath(argv[index+1], actual) || strcmp(actual, root) ||
        strlen(root) < 8 || snprintf(dir, sizeof dir, "%s/etc", root) >= (int)sizeof dir ||
        !realpath(dir, actual) || strcmp(dir, actual)) stop("invalid package root");
    items = calloc(32768, sizeof *items);
    if (!items) stop("out of memory");
    scan("/usr/local/lib");
    scan("/usr/local/lib/aarch64-linux-gnu");
    scan("/lib/aarch64-linux-gnu");
    scan("/lib");
    if (!count) stop("no libraries");
    qsort(items, count, sizeof *items, compare);
    struct header header = {"glibc-ld.so.cache1.1", count, 0, 2, 0, {0}};
    struct record *records = calloc(count, sizeof *records);
    if (!records) stop("out of memory");
    uint32_t start = sizeof header + sizeof *records * count;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t path = start + header.length;
        uint32_t key = path + strlen(items[i].file) - strlen(items[i].name);
        records[i] = (struct record){0xa03, key, path, 0, 0};
        header.length += strlen(items[i].file) + 1;
    }
    if (chdir(dir)) stop("missing etc");
    char tmp[] = ".ld.so.cache.XXXXXX";
    int fd = mkstemp(tmp);
    if (fd == -1) stop("temporary cache");
    FILE *out = fdopen(fd, "wb");
    int ok = out && fwrite(&header, sizeof header, 1, out) == 1 &&
        fwrite(records, sizeof *records, count, out) == count;
    for (unsigned i = 0; ok && i < count; ++i)
        ok = fwrite(items[i].file, strlen(items[i].file) + 1, 1, out) == 1;
    ok = ok && !fflush(out) && !fchmod(fd, 0644) && !fsync(fd);
    if (!out || fclose(out) || !ok || rename(tmp, "ld.so.cache")) {
        unlink(tmp);
        stop("cache not committed");
    }
    printf("ldconfig: %u AArch64 libraries\n", count);
    return 0;
}
