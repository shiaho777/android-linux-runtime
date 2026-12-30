#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <jni.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int read_at(int fd, uint64_t size, uint64_t pos, void *buffer, size_t count) {
    if (pos > size || count > size - pos) return 0;
    return TEMP_FAILURE_RETRY(pread(fd, buffer, count, pos)) == (ssize_t)count;
}

static int valid_name(const char *name) {
    const char *first = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+";
    return name[0] && strchr(first, name[0]) &&
        name[strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+.-")] == 0;
}

static int read_name(int fd, uint64_t base, uint64_t length, uint64_t index, char *out, size_t capacity) {
    if (index >= length) return 0;
    size_t n = length - index < capacity ? length - index : capacity;
    return read_at(fd, base + length, base + index, out, n) && memchr(out, 0, n);
}

static int set_name(JNIEnv *env, jobjectArray out, int index, const char *name) {
    jstring s = (*env)->NewStringUTF(env, name);
    if (!s) return 0;
    (*env)->SetObjectArrayElement(env, out, index, s);
    (*env)->DeleteLocalRef(env, s);
    return !(*env)->ExceptionCheck(env);
}

static int parse(JNIEnv *env, int fd, const char *name, int executable, int allow_search, jobjectArray *result, char **edges) {
    struct stat st;
    Elf64_Ehdr header;
    Elf64_Phdr segments[96];
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 64 || st.st_size > (512LL << 20)) return 0;
    uint64_t size = st.st_size;
    if (!read_at(fd, size, 0, &header, sizeof header) ||
        memcmp(header.e_ident, ELFMAG, SELFMAG) || header.e_ident[EI_CLASS] != ELFCLASS64 ||
        header.e_ident[EI_DATA] != ELFDATA2LSB || header.e_machine != EM_AARCH64 ||
        (header.e_type != ET_DYN && !(executable && header.e_type == ET_EXEC)) ||
        header.e_phentsize != sizeof(Elf64_Phdr) || !header.e_phnum || header.e_phnum > 96 ||
        header.e_phoff < 64 || !read_at(fd, size, header.e_phoff, segments, header.e_phnum * sizeof(*segments)))
        return 0;
    int interpreter = 0, code = 0;
    const Elf64_Phdr *dynamic = NULL;
    for (unsigned i = 0; i < header.e_phnum; i++) {
        const Elf64_Phdr *p = segments + i;
        if (p->p_offset > size || p->p_filesz > size - p->p_offset) return 0;
        if (p->p_type == PT_LOAD && (p->p_flags & PF_X)) {
            if (p->p_flags & PF_W) return 0;
            code = 1;
        }
        if (p->p_type == PT_INTERP) {
            const char expected[] = "/lib/ld-linux-aarch64.so.1";
            char path[sizeof expected];
            if (interpreter || p->p_filesz != sizeof expected ||
                !read_at(fd, size, p->p_offset, path, sizeof path) || memcmp(path, expected, sizeof path)) return 0;
            interpreter = 1;
        }
        if (p->p_type == PT_DYNAMIC) {
            if (dynamic || !p->p_filesz || p->p_filesz > 1048576 || p->p_filesz % sizeof(Elf64_Dyn)) return 0;
            dynamic = p;
        }
    }
    if (!code || !dynamic || (executable && !interpreter)) return 0;
    int library = interpreter && !executable;
    uint64_t strings = UINT64_MAX, length = 0, soname = UINT64_MAX, runpath = UINT64_MAX;
    uint64_t needed[256];
    unsigned count = 0;
    int ended = 0;
    for (size_t pos = 0; pos < dynamic->p_filesz && !ended;) {
        Elf64_Dyn entries[64];
        size_t n = dynamic->p_filesz - pos;
        if (n > sizeof entries) n = sizeof entries;
        if (!read_at(fd, size, dynamic->p_offset + pos, entries, n)) return 0;
        pos += n;
        for (size_t i = 0; i < n / sizeof(*entries) && !ended; i++) {
            uint64_t v = entries[i].d_un.d_val;
            switch (entries[i].d_tag) {
                case DT_NULL: ended = 1; break;
                case DT_NEEDED:
                    if (count == 256) return 0;
                    needed[count++] = v;
                    break;
                case DT_STRTAB: strings = v; break;
                case DT_STRSZ: length = v; break;
                case DT_SONAME: soname = v; break;
                case DT_RPATH: return 0;
                case DT_RUNPATH:
                    if (!allow_search || library || runpath != UINT64_MAX || v == UINT64_MAX) return 0;
                    runpath = v;
                    break;
                case DT_FLAGS_1:
                    if (library && (v & DF_1_PIE)) return 0;
                    break;
            }
        }
    }
    if (!ended || strings > INT64_MAX || !length || length > size) return 0;
    uint64_t base = UINT64_MAX;
    for (unsigned i = 0; i < header.e_phnum; i++) {
        const Elf64_Phdr *p = segments + i;
        if (p->p_type != PT_LOAD || strings < p->p_vaddr || length > p->p_filesz ||
            strings - p->p_vaddr > p->p_filesz - length) continue;
        base = p->p_offset + (strings - p->p_vaddr);
        break;
    }
    if (base == UINT64_MAX) return 0;
    char value[4096];
    if (library && (!read_name(fd, base, length, soname, value, 256) || strcmp(name, value))) return 0;
    if (edges) {
        char *data = malloc((size_t)count * 256 + 1);
        if (!data) return 0;
        char *next = data;
        for (unsigned i = 0; i < count; i++) {
            if (!read_name(fd, base, length, needed[i], value, 256) || !valid_name(value)) {
                free(data);
                return 0;
            }
            if (i) *next++ = ',';
            size_t len = strlen(value);
            memcpy(next, value, len);
            next += len;
        }
        *next = 0;
        *edges = data;
        return 1;
    }
    jclass type = (*env)->FindClass(env, "java/lang/String");
    if (!type) return 0;
    jobjectArray out = (*env)->NewObjectArray(env, count + 1, type, NULL);
    if (!out) return 0;
    if (runpath != UINT64_MAX) {
        if (!read_name(fd, base, length, runpath, value, sizeof value)) return 0;
        for (const unsigned char *p = (const unsigned char *)value; *p; ++p) if (*p >= 128) return 0;
        if (!set_name(env, out, 0, value)) return 0;
    }
    for (unsigned i = 0; i < count; i++) {
        if (!read_name(fd, base, length, needed[i], value, 256) || !valid_name(value) ||
            !set_name(env, out, i + 1, value)) return 0;
    }
    *result = out;
    return 1;
}

int elf_library_edges(int fd, const char *name, char **edges) {
    return parse(NULL, fd, name, 0, 0, NULL, edges);
}

JNIEXPORT jobjectArray JNICALL Java_org_andmx_runtime_FileIntegrity_dependencies(
        JNIEnv *env, jclass type, jint fd, jstring target, jboolean executable, jboolean search) {
    const char *name = (*env)->GetStringUTFChars(env, target, NULL);
    if (!name) return NULL;
    jobjectArray result = NULL;
    parse(env, fd, name, executable, search, &result, NULL);
    (*env)->ReleaseStringUTFChars(env, target, name);
    if (!result && !(*env)->ExceptionCheck(env)) {
        jclass error = (*env)->FindClass(env, "java/io/IOException");
        if (error) (*env)->ThrowNew(env, error, "Rejected AArch64 ELF dependency metadata");
    }
    return result;
}
