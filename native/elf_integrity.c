#define _GNU_SOURCE
#include <errno.h>
#include <elf.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <jni.h>
#include "elf_verity.h"
#include <mbedtls/sha256.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <unistd.h>

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *unused) {
    static const unsigned char expected[32] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad
    };
    unsigned char digest[32];
    if (mbedtls_sha256((const unsigned char *)"abc", 3, digest, 0) ||
        memcmp(expected, digest, 32)) return JNI_ERR;
    return JNI_VERSION_1_6;
}

static jbyteArray failure(JNIEnv *env, const char *message) {
    jclass type = (*env)->FindClass(env, "java/io/IOException");
    if (type) (*env)->ThrowNew(env, type, message);
    return NULL;
}

static jbyteArray bytes(JNIEnv *env, const unsigned char *hash) {
    jbyteArray out = (*env)->NewByteArray(env, 32);
    if (out) (*env)->SetByteArrayRegion(env, out, 0, 32, (const jbyte *)hash);
    return out;
}

JNIEXPORT jbyteArray JNICALL Java_org_andmx_runtime_FileIntegrity_sha256(
        JNIEnv *env, jclass type, jint fd, jlong length, jbyteArray pages) {
    struct stat info;
    if (length < 0 || fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size != length)
        return failure(env, "Invalid file for SHA-256");
    if (pages && (length > (512LL << 20) ||
        (*env)->GetArrayLength(env, pages) != (length + 16383) / 16384 * 32))
        return failure(env, "Invalid ELF page table");
    size_t capacity = !pages && length >= (1 << 20) ? 524288 : 131072;
    unsigned char *block = malloc(capacity);
    if (!block) return failure(env, "Cannot allocate SHA-256 buffer");
    unsigned char digest[32];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    int error = mbedtls_sha256_starts(&ctx, 0);
    for (off_t pos = 0; !error && pos < length;) {
        size_t step = length - pos < (jlong)capacity ? (size_t)(length - pos) : capacity;
        ssize_t n = TEMP_FAILURE_RETRY(pread(fd, block, step, pos));
        if (n <= 0 || (pages && n != length - pos && n % 16384)) {
            error = 1;
            break;
        }
        error = mbedtls_sha256_update(&ctx, block, n);
        if (pages && !error) {
            unsigned char hashes[256];
            for (ssize_t i = 0; i < n; i += 16384) {
                if (mbedtls_sha256(block + i, n - i < 16384 ? n - i : 16384, hashes + i / 16384 * 32, 0)) {
                    error = 1;
                    break;
                }
            }
            if (!error) {
                (*env)->SetByteArrayRegion(env, pages, pos / 16384 * 32, (n + 16383) / 16384 * 32, (const jbyte *)hashes);
                if ((*env)->ExceptionCheck(env)) {
                    mbedtls_sha256_free(&ctx);
                    free(block);
                    return NULL;
                }
            }
        }
        pos += n;
    }
    if (!error) error = mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);
    free(block);
    if (error || fstat(fd, &info) || info.st_size != length)
        return failure(env, "File changed or SHA-256 failed");
    return bytes(env, digest);
}

JNIEXPORT jbyteArray JNICALL Java_org_andmx_runtime_FileIntegrity_pathDigest(
        JNIEnv *env, jclass type, jstring path) {
    const char *name = (*env)->GetStringUTFChars(env, path, NULL);
    if (!name) return NULL;
    int fd = open(name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    (*env)->ReleaseStringUTFChars(env, path, name);
    if (fd < 0) return failure(env, "Cannot open integrity input");
    struct stat st;
    jbyteArray digest = fstat(fd, &st) ? failure(env, "Cannot stat integrity input") :
        Java_org_andmx_runtime_FileIntegrity_sha256(env, type, fd, st.st_size, NULL);
    close(fd);
    return digest;
}

JNIEXPORT jint JNICALL Java_org_andmx_runtime_FileIntegrity_enable(
        JNIEnv *env, jclass type, jint fd) {
    return elf_verity_enable(fd);
}

JNIEXPORT jbyteArray JNICALL Java_org_andmx_runtime_FileIntegrity_measure(
        JNIEnv *env, jclass type, jint fd) {
    unsigned char digest[32];
    int error = elf_verity_measure(fd, digest);
    if (error == ENODATA || error == EOPNOTSUPP || error == ENOTTY || error == EACCES ||
        error == EPERM || error == ENOSYS) return NULL;
    if (error) return failure(env, "Cannot measure fs-verity");
    return bytes(env, digest);
}

#define INSTALLED_LIMIT 129
#define LAYOUT_WIDTH 3
#define MAX_OBJECT (512LL << 20)
#define WARM_LIMIT (32 << 20)

static int layout_for(int fd, jint *row) {
    struct stat st;
    Elf64_Ehdr header;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < (off_t)sizeof header ||
        st.st_size > MAX_OBJECT || fcntl(fd, F_GETLEASE) != F_RDLCK ||
        TEMP_FAILURE_RETRY(pread(fd, &header, sizeof header, 0)) != sizeof header ||
        memcmp(header.e_ident, ELFMAG, SELFMAG) || header.e_ident[EI_CLASS] != ELFCLASS64 ||
        header.e_ident[EI_DATA] != ELFDATA2LSB || header.e_machine != EM_AARCH64) return 0;
    uint64_t size = st.st_size, text = size, writable = size;
    if (header.e_shnum && header.e_shnum <= 256 && header.e_shentsize == sizeof(Elf64_Shdr) &&
        header.e_shoff <= size && header.e_shnum * sizeof(Elf64_Shdr) <= size - header.e_shoff) {
        Elf64_Shdr sections[256];
        size_t bytes = header.e_shnum * sizeof(Elf64_Shdr);
        if (TEMP_FAILURE_RETRY(pread(fd, sections, bytes, header.e_shoff)) != (ssize_t)bytes) return 0;
        for (int i = 0; i < header.e_shnum; ++i) {
            const Elf64_Shdr *section = sections + i;
            if (!(section->sh_flags & SHF_ALLOC) || section->sh_type == SHT_NOBITS ||
                !section->sh_size || section->sh_offset >= size || section->sh_size > size - section->sh_offset) continue;
            if ((section->sh_flags & SHF_EXECINSTR) && section->sh_offset < text) text = section->sh_offset;
            if ((section->sh_flags & SHF_WRITE) && section->sh_offset < writable) writable = section->sh_offset;
        }
    }
    uint64_t head = text < size ? text + 131072 : 262144;
    uint64_t tail = size - writable + 65536;
    if (head > (4 << 20)) head = 4 << 20;
    if (tail > (1 << 20)) tail = 1 << 20;
    if (head + tail >= size) {
        head = size;
        tail = 0;
    }
    row[0] = size;
    row[1] = head;
    row[2] = tail;
    return fcntl(fd, F_GETLEASE) == F_RDLCK;
}

static off_t range_bytes(const jint *row, off_t page) {
    off_t head = (row[1] + page - 1) / page * page;
    off_t tail = row[2] ? (row[0] - row[2]) / page * page : row[0];
    off_t end = (row[0] + page - 1) / page * page;
    return tail <= head ? end : head + (row[2] ? end - tail : 0);
}

static void expand_layout(jint *plan, int count) {
    off_t page = sysconf(_SC_PAGESIZE), left = WARM_LIMIT;
    if (page <= 0) return;
    for (int i = 0; i < count; ++i) left -= range_bytes(plan + i * LAYOUT_WIDTH, page);
    for (int i = count - 1; i >= 2 && left >= page; --i) {
        jint *row = plan + i * LAYOUT_WIDTH;
        off_t current = range_bytes(row, page);
        off_t gap = row[0] - current;
        if (gap <= 0) continue;
        if (gap <= 524288 && (gap + page - 1) / page * page <= left) {
            row[1] = row[0];
            row[2] = 0;
        } else if (gap > 524288 && left >= 393216 && row[0] <= (16 << 20)) {
            row[1] += 262144;
            row[2] += 131072;
        }
        left -= range_bytes(row, page) - current;
    }
}

JNIEXPORT jintArray JNICALL Java_org_andmx_runtime_FileIntegrity_packageLayout(
        JNIEnv *env, jclass type, jintArray descriptors) {
    jsize count = (*env)->GetArrayLength(env, descriptors);
    jint fds[INSTALLED_LIMIT], plan[INSTALLED_LIMIT * LAYOUT_WIDTH];
    if (count < 2 || count > INSTALLED_LIMIT) goto error;
    (*env)->GetIntArrayRegion(env, descriptors, 0, count, fds);
    if ((*env)->ExceptionCheck(env)) return NULL;
    for (int i = 0; i < count; i++) {
        jint *row = plan + i * LAYOUT_WIDTH;
        if (!layout_for(fds[i], row)) goto error;
        if (i < 2 && row[0] <= (4 << 20)) {
            row[1] = row[0];
            row[2] = 0;
        }
    }
    expand_layout(plan, count);
    jintArray result = (*env)->NewIntArray(env, count * LAYOUT_WIDTH);
    if (result) (*env)->SetIntArrayRegion(env, result, 0, count * LAYOUT_WIDTH, plan);
    return result;
error:
    failure(env, "Cannot index verified ELF layout");
    return NULL;
}

static int valid_layout(const jint *row, off_t length) {
    return row[0] == length && row[1] > 0 && row[1] <= length && row[2] >= 0 && row[2] <= length - row[1];
}

static int installed_file(int fd, struct stat *st) {
    return !fstat(fd, st) && S_ISREG(st->st_mode) && (!st->st_uid || st->st_uid == 1000) &&
        !(st->st_mode & 0022) && st->st_size > 0 && st->st_size <= MAX_OBJECT;
}

struct read_range {
    int fd;
    off_t offset, length;
    int result;
};

struct read_plan {
    struct read_range items[INSTALLED_LIMIT * 3];
    int count;
    atomic_int cursor;
};

static void *issue_ranges(void *arg) {
    struct read_plan *plan = arg;
    for (;;) {
        int index = atomic_fetch_add_explicit(&plan->cursor, 1, memory_order_relaxed);
        if (index >= plan->count) return NULL;
        struct read_range *item = plan->items + index;
        item->result = posix_fadvise(item->fd, item->offset, item->length, POSIX_FADV_WILLNEED);
    }
}

static void advise_batch(const jint *fds, const jint *layout, int count, int start, off_t page, jlong *totals) {
    struct read_plan queue = {0};
    struct read_range later[INSTALLED_LIMIT];
    int deferred = 0;
    off_t budget = WARM_LIMIT - totals[0], extra = 6 << 20;
    for (int i = 0; i < count; i++) {
        struct stat st;
        const jint *row = layout ? layout + i * LAYOUT_WIDTH : NULL;
        if (!installed_file(fds[i], &st) || (layout && !valid_layout(row, st.st_size))) {
            ++totals[1];
            continue;
        }
        off_t first = layout ? row[1] : (st.st_size < 131072 ? st.st_size : 65536);
        off_t tail = layout ? row[2] : (first < st.st_size ? 65536 : 0);
        if (!layout && st.st_size >= 1048576 && extra >= 262144) {
            first = 262144;
            tail = 131072;
            extra -= 262144;
        }
        if (budget < page) break;
        if (first > budget) first = budget;
        off_t prefix = (65536 + page - 1) / page * page;
        if (first < prefix || i + start < 2) prefix = first;
        queue.items[queue.count++] = (struct read_range){fds[i], 0, prefix, 0};
        if (prefix < first)
            later[deferred++] = (struct read_range){fds[i], prefix, first - prefix, 0};
        budget -= (first + page - 1) / page * page;
        if (tail && budget >= page) {
            off_t offset = (st.st_size - tail) / page * page;
            off_t end = (first + page - 1) / page * page;
            if (offset < end) offset = end;
            if (offset < st.st_size && st.st_size - offset <= budget) {
                queue.items[queue.count++] = (struct read_range){fds[i], offset, st.st_size - offset, 0};
                budget -= (st.st_size - offset + page - 1) / page * page;
            }
        }
    }
    totals[3] += queue.count;
    for (int i = 0; i < deferred; ++i) queue.items[queue.count++] = later[i];
    pthread_t second;
    int parallel = queue.count >= 32 && !pthread_create(&second, NULL, issue_ranges, &queue);
    issue_ranges(&queue);
    if (parallel) pthread_join(second, NULL);
    for (int i = 0; i < queue.count; i++) {
        if (queue.items[i].result) totals[1]++;
        else {
            totals[0] += queue.items[i].length;
            totals[2]++;
        }
    }
}

static int receive_objects(int socket, int count, jint *fds);

JNIEXPORT jlongArray JNICALL Java_org_andmx_runtime_FileIntegrity_adviseObjects(
        JNIEnv *env, jclass type, jintArray descriptors, jintArray layout, jint width) {
    if (!descriptors || width < 0 || width > 16) return NULL;
    int count = (*env)->GetArrayLength(env, descriptors);
    jint fds[INSTALLED_LIMIT], plan[INSTALLED_LIMIT * LAYOUT_WIDTH];
    jlong totals[4] = {0};
    off_t page = sysconf(_SC_PAGESIZE);
    if (count < 1 || count > INSTALLED_LIMIT || page <= 0) return NULL;
    int size = layout ? (*env)->GetArrayLength(env, layout) : 0;
    if (width) {
        if (width < 2 || count != 4 || size < 3 * LAYOUT_WIDTH ||
            size > INSTALLED_LIMIT * LAYOUT_WIDTH || size % LAYOUT_WIDTH) return NULL;
    } else if (layout && size != count * LAYOUT_WIDTH) return NULL;
    (*env)->GetIntArrayRegion(env, descriptors, 0, count, fds);
    if ((*env)->ExceptionCheck(env)) return NULL;
    if (layout) (*env)->GetIntArrayRegion(env, layout, 0, size, plan);
    if ((*env)->ExceptionCheck(env)) return NULL;
    advise_batch(fds, layout ? plan : NULL, width ? 2 : count, 0, page, totals);
    if (width) {
        int limit = size / LAYOUT_WIDTH;
        for (int start = 2; start < limit; start += width) {
            int n = limit - start < width ? limit - start : width;
            jint group[16];
            if (!receive_objects(fds[3], n, group)) {
                totals[1]++;
                break;
            }
            advise_batch(group, plan + start * LAYOUT_WIDTH, n, start, page, totals);
            for (int i = 0; i < n; ++i) close(group[i]);
        }
    }
    jlongArray output = (*env)->NewLongArray(env, 4);
    if (output) (*env)->SetLongArrayRegion(env, output, 0, 4, totals);
    return output;
}

struct object_identity {
    uint64_t inode, length;
    int64_t changed;
    uint32_t nanos, verity;
    unsigned char measurement[32];
};

_Static_assert(sizeof(struct object_identity) == 64, "invalid identity size");

static int identity(int fd, const struct stat *st, int probe, struct object_identity *out) {
    *out = (struct object_identity){st->st_ino, st->st_size, st->st_ctim.tv_sec, st->st_ctim.tv_nsec, 0, {0}};
    if (probe) {
        int error = elf_verity_measure(fd, out->measurement);
        if (!error) out->verity = 1;
        else if (error != ENODATA && error != ENOTTY && error != EOPNOTSUPP && error != EACCES && error != EPERM && error != ENOSYS) return 0;
    }
    return 1;
}

JNIEXPORT jbyteArray JNICALL Java_org_andmx_runtime_FileIntegrity_installedIdentity(
        JNIEnv *env, jclass type, jint fd) {
    struct stat st;
    struct object_identity id;
    if (!installed_file(fd, &st) || !identity(fd, &st, 1, &id))
        return failure(env, "Untrusted installed ELF");
    jbyteArray result = (*env)->NewByteArray(env, sizeof(id));
    if (result) (*env)->SetByteArrayRegion(env, result, 0, sizeof(id), (const jbyte *)&id);
    return result;
}

struct installed_batch {
    struct object_identity ids[INSTALLED_LIMIT];
    int enrolled;
    int base, count;
    atomic_int cursor, failed;
    char names[INSTALLED_LIMIT * 64];
    jint files[INSTALLED_LIMIT];
    jint layout[INSTALLED_LIMIT * LAYOUT_WIDTH];
    off_t sizes[INSTALLED_LIMIT];
    int planned;
};

static void *open_objects(void *arg) {
    struct installed_batch *batch = arg;
    while (!atomic_load(&batch->failed)) {
        int i = atomic_fetch_add(&batch->cursor, 1);
        if (i >= batch->count) break;
        char name[sizeof("libalr_obj_") + 64 + 3] = "libalr_obj_";
        char *hash = name + sizeof("libalr_obj_") - 1;
        memcpy(hash, batch->names + i * 64, 64);
        memcpy(hash + 64, ".so", 4);
        int fd = openat(batch->base, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        batch->files[i] = fd;
        struct stat info;
        if (fd < 0 || !installed_file(fd, &info) ||
            (batch->planned && !valid_layout(batch->layout + i * LAYOUT_WIDTH, info.st_size))) {
            atomic_store(&batch->failed, 1);
            break;
        }
        if (batch->enrolled) {
            struct object_identity current;
            if (!identity(fd, &info, batch->ids[i].verity, &current) ||
                memcmp(&current, batch->ids + i, sizeof(current))) {
                atomic_store(&batch->failed, 1);
                break;
            }
        }
        batch->sizes[i] = info.st_size;
    }
    return NULL;
}

static int hold_objects(int sender, int *fds, int count) {
    union { struct cmsghdr align; char buf[CMSG_SPACE(16 * sizeof(int))]; } control = {0};
    unsigned char size = count;
    struct iovec io = {&size, 1};
    struct msghdr msg = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = control.buf,
                         .msg_controllen = CMSG_SPACE(count * sizeof(int))};
    struct cmsghdr *header = CMSG_FIRSTHDR(&msg);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(count * sizeof(int));
    memcpy(CMSG_DATA(header), fds, count * sizeof(int));
    return sendmsg(sender, &msg, MSG_NOSIGNAL) == 1;
}

static int receive_objects(int socket, int count, jint *fds) {
    if (count < 1 || count > 16) return 0;
    union { struct cmsghdr align; char buf[CMSG_SPACE(16 * sizeof(int))]; } control = {0};
    unsigned char size = 0;
    struct iovec io = {&size, 1};
    struct msghdr msg = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = control.buf,
                         .msg_controllen = sizeof control.buf};
    ssize_t n;
    do n = recvmsg(socket, &msg, MSG_CMSG_CLOEXEC | MSG_DONTWAIT); while (n < 0 && errno == EINTR);
    if (n < 0) return 0;
    struct cmsghdr *h = CMSG_FIRSTHDR(&msg);
    if (n == 1 && size == count && !(msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) && h &&
        h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS && h->cmsg_len == CMSG_LEN(count * sizeof(int)) &&
        !CMSG_NXTHDR(&msg, h)) {
        memcpy(fds, CMSG_DATA(h), count * sizeof(int));
        return 1;
    }
    for (; h; h = CMSG_NXTHDR(&msg, h)) {
        if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) continue;
        for (size_t k = 0; CMSG_LEN((k + 1) * sizeof(int)) <= h->cmsg_len; k++) close(((int *)CMSG_DATA(h))[k]);
    }
    return 0;
}

JNIEXPORT jintArray JNICALL Java_org_andmx_runtime_FileIntegrity_takeObjects(
        JNIEnv *env, jclass type, jint socket, jint count) {
    jint fds[16];
    if (receive_objects(socket, count, fds)) {
        jintArray output = (*env)->NewIntArray(env, count);
        if (output) (*env)->SetIntArrayRegion(env, output, 0, count, fds);
        if (output && !(*env)->ExceptionCheck(env)) return output;
        for (int i = 0; i < count; ++i) close(fds[i]);
    }
    if (!(*env)->ExceptionCheck(env)) failure(env, "Incomplete installed descriptor group");
    return NULL;
}

JNIEXPORT jintArray JNICALL Java_org_andmx_runtime_FileIntegrity_openObjects(
        JNIEnv *env, jclass type, jstring directory, jbyteArray digests, jintArray layout,
        jbyteArray objects, jboolean prefetch, jlongArray counters, jint width) {
    jsize n = (*env)->GetArrayLength(env, digests);
    struct installed_batch batch = {.base = -1};
    if (width && (width < 2 || width > 16 || n < 3 * 64 || !objects || !layout || prefetch)) goto error;
    if (n <= 0 || n > INSTALLED_LIMIT * 64 || n % 64 ||
        (*env)->GetArrayLength(env, counters) < 2 ||
        (layout && (*env)->GetArrayLength(env, layout) != n / 64 * LAYOUT_WIDTH)) goto error;
    (*env)->GetByteArrayRegion(env, digests, 0, n, (jbyte *)batch.names);
    if ((*env)->ExceptionCheck(env)) return NULL;
    for (int k = 0; k < n; ++k) {
        char c = batch.names[k];
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) goto error;
    }
    if (layout) {
        (*env)->GetIntArrayRegion(env, layout, 0, n / 64 * LAYOUT_WIDTH, batch.layout);
        if ((*env)->ExceptionCheck(env)) return NULL;
        batch.planned = 1;
    }
    if (objects) {
        if ((*env)->GetArrayLength(env, objects) != n) goto error;
        (*env)->GetByteArrayRegion(env, objects, 0, n, (jbyte *)batch.ids);
        if ((*env)->ExceptionCheck(env)) return NULL;
        batch.enrolled = 1;
    }
    const char *path = (*env)->GetStringUTFChars(env, directory, NULL);
    if (!path) return NULL;
    batch.base = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
    (*env)->ReleaseStringUTFChars(env, directory, path);
    struct stat info;
    if (batch.base < 0 || fstat(batch.base, &info) || (info.st_uid != 1000 && info.st_uid) ||
        (info.st_mode & 0022)) goto error;
    batch.count = n / 64;
    for (int i = 0; i < batch.count; ++i) batch.files[i] = -1;
    if (width) {
        int launch[2] = {-1, -1}, warm[2] = {-1, -1};
        int mode = SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC;
        int limit = batch.count;
        if (socketpair(AF_UNIX, mode, 0, launch)) goto error;
        if (socketpair(AF_UNIX, mode, 0, warm)) {
            close(launch[0]);
            close(launch[1]);
            goto error;
        }
        int ok = 1;
        for (int start = 2; start < limit && ok; start += width) {
            int end = start + width < limit ? start + width : limit;
            batch.count = end;
            open_objects(&batch);
            ok = !atomic_load(&batch.failed) &&
                hold_objects(launch[0], batch.files + start, end - start) &&
                hold_objects(warm[0], batch.files + start, end - start);
            for (int k = start; k < end; k++) {
                if (batch.files[k] >= 0) close(batch.files[k]);
                batch.files[k] = -1;
            }
            atomic_store(&batch.cursor, end);
        }
        close(launch[0]);
        close(warm[0]);
        if (!ok) {
            close(launch[1]);
            close(warm[1]);
            goto error;
        }
        batch.files[2] = launch[1];
        batch.files[3] = warm[1];
        batch.count = 4;
    } else {
        pthread_t workers[2];
        int threads = 0;
        while (threads < 2 && batch.count >= 24 * (threads + 1) &&
               !pthread_create(workers + threads, NULL, open_objects, &batch)) ++threads;
        open_objects(&batch);
        for (int i = 0; i < threads; ++i) pthread_join(workers[i], NULL);
        if (atomic_load(&batch.failed)) goto error;
    }
    jlong advised[2] = {0};
    if (prefetch) {
        for (int i = 0; i < batch.count; ++i) {
            off_t length = batch.sizes[i];
            off_t first = length < 1048576 ? length : 524288;
            if (!posix_fadvise(batch.files[i], 0, first, POSIX_FADV_WILLNEED)) advised[0] += first;
            else advised[1]++;
            if (length > first) {
                if (!posix_fadvise(batch.files[i], length - 262144, 262144, POSIX_FADV_WILLNEED)) advised[0] += 262144;
                else advised[1]++;
            }
        }
    }
    (*env)->SetLongArrayRegion(env, counters, 0, 2, advised);
    if ((*env)->ExceptionCheck(env)) goto error;
    jintArray result = (*env)->NewIntArray(env, batch.count);
    if (!result) goto error;
    (*env)->SetIntArrayRegion(env, result, 0, batch.count, batch.files);
    if ((*env)->ExceptionCheck(env)) goto error;
    close(batch.base);
    return result;
error:
    if (batch.base >= 0) close(batch.base);
    for (int i = 0; i < batch.count; ++i) if (batch.files[i] >= 0) close(batch.files[i]);
    if (!(*env)->ExceptionCheck(env)) failure(env, "Invalid installed ELF source");
    return NULL;
}

JNIEXPORT jboolean JNICALL Java_org_andmx_runtime_FileIntegrity_descriptorAlias(
        JNIEnv *env, jclass type, jstring source, jstring path) {
    const char *file = (*env)->GetStringUTFChars(env, path, NULL);
    if (!file) return JNI_FALSE;
    const char *target = (*env)->GetStringUTFChars(env, source, NULL);
    int ok = 0;
    if (target) {
        char buffer[64];
        ssize_t n = readlink(file, buffer, sizeof buffer);
        if (n < 0 && errno == ENOENT) ok = !symlink(target, file);
        else if (n > 0 && (size_t)n == strlen(target)) ok = !memcmp(target, buffer, n);
        (*env)->ReleaseStringUTFChars(env, source, target);
    }
    (*env)->ReleaseStringUTFChars(env, path, file);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_org_andmx_runtime_FileIntegrity_descriptorAliases(
        JNIEnv *env, jclass type, jstring directory, jobjectArray names, jint base, jboolean create) {
    int count = (*env)->GetArrayLength(env, names);
    if (base != 514 || count < 1 || count > INSTALLED_LIMIT - 2)
        return failure(env, "Invalid descriptor link count"), JNI_FALSE;
    const char *path = (*env)->GetStringUTFChars(env, directory, NULL);
    if (!path) return JNI_FALSE;
    int dir = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    (*env)->ReleaseStringUTFChars(env, directory, path);
    struct stat info;
    if (dir < 0 || fstat(dir, &info) || info.st_uid != getuid() || (info.st_mode & 0022)) {
        if (dir >= 0) close(dir);
        return failure(env, "Untrusted descriptor directory"), JNI_FALSE;
    }
    jboolean linked = JNI_TRUE;
    for (int i = 0; i < count; i++) {
        jstring entry = (*env)->GetObjectArrayElement(env, names, i);
        if (!entry) {
            linked = JNI_FALSE;
            break;
        }
        const char *name = (*env)->GetStringUTFChars(env, entry, NULL);
        if (!name) {
            (*env)->DeleteLocalRef(env, entry);
            linked = JNI_FALSE;
            break;
        }
        if (!*name || *name == '.' || strchr(name, '/') || strlen(name) > 255) {
            failure(env, "Untrusted descriptor name");
            linked = JNI_FALSE;
        } else {
            int parent = dir;
            if (!strcmp(name, "libqxcb.so")) {
                parent = openat(dir, "platforms", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                if (parent < 0 || fstat(parent, &info) || info.st_uid != getuid() || (info.st_mode & 0022)) {
                    if (parent >= 0) close(parent);
                    failure(env, "Untrusted platform directory");
                    parent = -1;
                }
            }
            char target[64], current[64];
            int length = snprintf(target, sizeof target, "/proc/self/fd/%d", base + i);
            ssize_t n = readlinkat(parent, name, current, sizeof current);
            if (n < 0 && errno == ENOENT) linked = create && !symlinkat(target, parent, name);
            else linked = n == length && !memcmp(current, target, length);
            if (parent >= 0 && parent != dir) close(parent);
        }
        (*env)->ReleaseStringUTFChars(env, entry, name);
        (*env)->DeleteLocalRef(env, entry);
        if (!linked) break;
    }
    close(dir);
    return linked;
}
