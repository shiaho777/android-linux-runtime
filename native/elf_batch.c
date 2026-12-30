#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <limits.h>
#include <mbedtls/sha256.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>

#define LIMIT 129
#define READ_BLOCK (512 * 1024)

static char *get(JNIEnv *env, jobjectArray rows, int i, size_t max) {
    jstring item = (*env)->GetObjectArrayElement(env, rows, i);
    if (!item) return NULL;
    char *value = NULL;
    if ((size_t)(*env)->GetStringUTFLength(env, item) <= max) {
        const char *s = (*env)->GetStringUTFChars(env, item, NULL);
        if (s) {
            value = strdup(s);
            (*env)->ReleaseStringUTFChars(env, item, s);
        }
    }
    (*env)->DeleteLocalRef(env, item);
    return value;
}

static int find(char **names, int count, const char *name) {
    for (int i = 0; i < count; i++) if (!strcmp(name, names[i])) return i;
    return -1;
}

JNIEXPORT jboolean JNICALL Java_org_andmx_runtime_FileIntegrity_validGraph(
        JNIEnv *env, jclass type, jobjectArray keys, jobjectArray rows) {
    int n = (*env)->GetArrayLength(env, keys);
    if (n < 2 || n > LIMIT || (*env)->GetArrayLength(env, rows) != n) return JNI_FALSE;
    char *names[LIMIT] = {0};
    int ok = 0, queue[LIMIT], seen[LIMIT] = {0};
    const char *first = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+";
    for (int i = 0; i < n; i++) {
        char *s = names[i] = get(env, keys, i, 255);
        if (!s || !*s || find(names, i, s) >= 0) goto done;
        if (!strcmp(s, "@")) continue;
        if (!strchr(first, *s)) goto done;
        for (char *p = s + 1; *p; p++) if (!strchr(first, *p) && *p != '-' && *p != '.') goto done;
    }
    int root = find(names, n, "@");
    if (root < 0 || find(names, n, "ld-linux-aarch64.so.1") < 0) goto done;
    seen[root] = 1;
    queue[0] = root;
    int end = 1;
    for (int i = 0; i < end; i++) {
        char *row = get(env, rows, queue[i], 131072);
        if (!row) goto done;
        int valid = strspn(row, "0123456789abcdef") == 64 && row[64] == ':';
        if (valid && row[65]) {
            char *rest = row + 65;
            while (rest) {
                int index = find(names, n, strsep(&rest, ","));
                if (index < 0 || index == root) {
                    valid = 0;
                    break;
                }
                if (!seen[index]) {
                    queue[end++] = index;
                    seen[index] = 1;
                }
            }
        }
        free(row);
        if (!valid) goto done;
    }
    ok = end == n;
done:
    for (int i = 0; i < n; i++) free(names[i]);
    return ok;
}

static int location(int fd, char *path) {
    char link[48];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, path, PATH_MAX);
    if (n <= 0 || n >= PATH_MAX) return 0;
    path[n] = 0;
    return 1;
}

JNIEXPORT jlong JNICALL Java_org_andmx_runtime_FileIntegrity_adviseData(
        JNIEnv *env, jclass type, jstring base, jobjectArray paths) {
    int count = (*env)->GetArrayLength(env, paths);
    if (count < 1 || count > 32) return -1;
    const char *root = (*env)->GetStringUTFChars(env, base, NULL);
    if (!root) return -1;
    jlong total = 0;
    for (int i = 0; i < count && total < (2 << 20); i++) {
        char *name = get(env, paths, i, PATH_MAX - 1);
        if (!name) {
            total = -1;
            break;
        }
        char path[PATH_MAX], actual[PATH_MAX];
        int length = snprintf(path, sizeof path, "%s/%s", root, name);
        free(name);
        if (length <= 0 || length >= (int)sizeof path) continue;
        int fd = open(path, O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) continue;
        struct stat st;
        if (location(fd, actual) && !strcmp(path, actual) && !fstat(fd, &st) &&
            S_ISREG(st.st_mode) && st.st_uid == getuid() && st.st_size > 0) {
            char link[48];
            snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
            int data = open(link, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (data >= 0) {
                off_t size = st.st_size < (1 << 20) ? st.st_size : (1 << 20);
                if (size > (2 << 20) - total) size = (2 << 20) - total;
                if (!posix_fadvise(data, 0, size, POSIX_FADV_WILLNEED)) total += size;
                close(data);
            }
        }
        close(fd);
    }
    (*env)->ReleaseStringUTFChars(env, base, root);
    return total;
}

JNIEXPORT jstring JNICALL Java_org_andmx_runtime_FileIntegrity_resolveSource(
        JNIEnv *env, jclass type, jstring input) {
    const char *path = (*env)->GetStringUTFChars(env, input, NULL);
    if (!path) return NULL;
    int fd = open(path, O_PATH | O_CLOEXEC);
    (*env)->ReleaseStringUTFChars(env, input, path);
    if (fd < 0) return NULL;
    char resolved[PATH_MAX];
    int ok = location(fd, resolved);
    close(fd);
    if (!ok) return NULL;
    for (const unsigned char *p = (unsigned char *)resolved; *p; p++)
        if (*p >= 128) return NULL;
    return (*env)->NewStringUTF(env, resolved);
}

JNIEXPORT jintArray JNICALL Java_org_andmx_runtime_FileIntegrity_renewLeases(
        JNIEnv *env, jclass type, jintArray previous, jobjectArray paths) {
    int count = (*env)->GetArrayLength(env, previous);
    if (count < 2 || count > LIMIT || count != (*env)->GetArrayLength(env, paths)) return NULL;
    jint old[LIMIT], current[LIMIT];
    int held = 0;
    (*env)->GetIntArrayRegion(env, previous, 0, count, old);
    if ((*env)->ExceptionCheck(env)) return NULL;
    for (int i = 0; i < count; i++) {
        char *path = get(env, paths, i, PATH_MAX-1);
        if (!path) goto fail;
        int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        free(path);
        if (fd < 0) goto fail;
        current[held++] = fd;
        struct stat a, b;
        if (fcntl(old[i], F_GETLEASE) != F_RDLCK ||
            fstat(old[i], &a) || fstat(fd, &b)) goto fail;
        if (b.st_uid != getuid() || !S_ISREG(b.st_mode) || a.st_dev != b.st_dev ||
            a.st_ino != b.st_ino || a.st_size != b.st_size) {
            jclass error = (*env)->FindClass(env, "java/io/IOException");
            if (error) (*env)->ThrowNew(env, error, "Replaced ELF source");
            goto fail;
        }
        if (fcntl(fd, F_SETLEASE, F_RDLCK) || fcntl(fd, F_SETOWN, 0)) goto fail;
    }
    for (int i = 0; i < count; i++)
        if (fcntl(old[i], F_GETLEASE) != F_RDLCK || fcntl(current[i], F_GETLEASE) != F_RDLCK) goto fail;
    jintArray result = (*env)->NewIntArray(env, count);
    if (!result) goto fail;
    (*env)->SetIntArrayRegion(env, result, 0, count, current);
    if (!(*env)->ExceptionCheck(env)) return result;
fail:
    while (held) close(current[--held]);
    return NULL;
}

struct batch {
    const char *prefix;
    int count;
    atomic_int next, failed, mismatch;
    pthread_mutex_t priority;
    int waiting, ready[LIMIT];
    struct {
        char *path, *hex;
        int fd;
        struct stat original;
        jlong length, read_ns, hash_ns, pin_ns, mapped;
    } files[LIMIT];
};

static jlong nanos(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (jlong)now.tv_sec * 1000000000 + now.tv_nsec;
}

struct read_queue {
    int fd, stop;
    off_t length;
    unsigned char *blocks[2];
    ssize_t available[2];
    pthread_mutex_t lock;
    pthread_cond_t changed;
    jlong elapsed;
};

static void *read_blocks(void *arg) {
    struct read_queue *q = arg;
    int slot = 0;
    for (off_t pos = 0; pos < q->length; slot ^= 1) {
        pthread_mutex_lock(&q->lock);
        while (q->available[slot] && !q->stop) pthread_cond_wait(&q->changed, &q->lock);
        int stop = q->stop;
        pthread_mutex_unlock(&q->lock);
        if (stop) break;
        size_t count = q->length - pos < READ_BLOCK ? q->length - pos : READ_BLOCK;
        jlong start = nanos();
        ssize_t n = TEMP_FAILURE_RETRY(pread(q->fd, q->blocks[slot], count, pos));
        q->elapsed += nanos() - start;
        pthread_mutex_lock(&q->lock);
        q->available[slot] = n > 0 ? n : -1;
        pthread_cond_signal(&q->changed);
        pthread_mutex_unlock(&q->lock);
        if (n <= 0) break;
        pos += n;
    }
    return NULL;
}

static int hash_blocks(struct batch *batch, int i, unsigned char *buffer, off_t length, mbedtls_sha256_context *ctx) {
    int fd = batch->files[i].fd, error = 0;
    struct read_queue q = {.fd = fd, .length = length, .blocks = {buffer, NULL},
        .lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER};
    pthread_t reader;
    if (length >= (16 << 20)) q.blocks[1] = malloc(READ_BLOCK);
    int parallel = q.blocks[1] && !pthread_create(&reader, NULL, read_blocks, &q);
    int slot = 0;
    for (off_t pos = 0; !error && pos < length;) {
        ssize_t n;
        if (parallel) {
            pthread_mutex_lock(&q.lock);
            while (!q.available[slot]) pthread_cond_wait(&q.changed, &q.lock);
            n = q.available[slot];
            pthread_mutex_unlock(&q.lock);
        } else {
            jlong from = nanos();
            n = TEMP_FAILURE_RETRY(pread(fd, buffer, length - pos < READ_BLOCK ? length - pos : READ_BLOCK, pos));
            q.elapsed += nanos() - from;
        }
        if (n <= 0) { error = 1; break; }
        jlong read = nanos();
        error = mbedtls_sha256_update(ctx, q.blocks[slot], n);
        batch->files[i].hash_ns += nanos() - read;
        pos += n;
        if (parallel) {
            pthread_mutex_lock(&q.lock);
            q.available[slot] = 0;
            pthread_cond_signal(&q.changed);
            pthread_mutex_unlock(&q.lock);
            slot ^= 1;
        }
    }
    if (parallel) {
        pthread_mutex_lock(&q.lock);
        q.stop = 1;
        pthread_cond_signal(&q.changed);
        pthread_mutex_unlock(&q.lock);
        pthread_join(reader, NULL);
    }
    batch->files[i].read_ns = q.elapsed;
    free(q.blocks[1]);
    pthread_cond_destroy(&q.changed);
    pthread_mutex_destroy(&q.lock);
    return error;
}

static int hash_leased(struct batch *batch, int i, unsigned char *buffer, size_t length,
                       mbedtls_sha256_context *ctx) {
    int fd = batch->files[i].fd;
    unsigned char *mapped = length >= 16384 ? mmap(NULL, length, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (mapped == MAP_FAILED) return hash_blocks(batch, i, buffer, length, ctx);
    jlong start = nanos();
    int error = 0;
    for (size_t pos = 0; !error && pos < length; pos += READ_BLOCK) {
        size_t remaining = length - pos;
        if (fcntl(fd, F_GETLEASE) != F_RDLCK) {
            error = -1;
            break;
        }
        error = mbedtls_sha256_update(ctx, mapped + pos, remaining < READ_BLOCK ? remaining : READ_BLOCK);
    }
    if (munmap(mapped, length)) error = -1;
    batch->files[i].mapped = length;
    batch->files[i].hash_ns = nanos() - start;
    return error;
}

static void enqueue(struct batch *batch, int index) {
    int pos = batch->waiting++;
    while (pos && batch->files[batch->ready[pos-1]].original.st_size > batch->files[index].original.st_size) {
        batch->ready[pos] = batch->ready[pos-1];
        --pos;
    }
    batch->ready[pos] = index;
}

static int pin(struct batch *batch, int i) {
    jlong start = nanos();
    const char *path = batch->files[i].path;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return 0;
    batch->files[i].fd = fd;
    struct stat st;
    char resolved[PATH_MAX];
    if (!location(fd, resolved) || strcmp(resolved, path) || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
        st.st_size < 1 || st.st_size > (512LL << 20) ||
        fcntl(fd, F_SETLEASE, F_RDLCK) || fcntl(fd, F_SETOWN, 0)) return 0;
    batch->files[i].pin_ns = nanos() - start;
    batch->files[i].original = st;
    return 1;
}

static int verify(struct batch *batch, int i, unsigned char *buffer) {
    int fd = batch->files[i].fd;
    const char *path = batch->files[i].path;
    struct stat st = batch->files[i].original, after;
    if (fcntl(fd, F_GETLEASE) != F_RDLCK) return 0;
    int sequential = st.st_size >= 2 * READ_BLOCK &&
        !posix_fadvise(fd, 0, st.st_size, POSIX_FADV_SEQUENTIAL);
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    unsigned char digest[32];
    int error = mbedtls_sha256_starts(&ctx, 0);
    if (!error) error = hash_leased(batch, i, buffer, st.st_size, &ctx);
    if (!error) error = mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);
    if (sequential) posix_fadvise(fd, 0, st.st_size, POSIX_FADV_NORMAL);
    if (error || lstat(path, &after) || after.st_dev != st.st_dev || after.st_ino != st.st_ino ||
        after.st_size != st.st_size || after.st_mode != st.st_mode || fcntl(fd, F_GETLEASE) != F_RDLCK) return 0;
    const char *hex = "0123456789abcdef", *expected = batch->files[i].hex;
    for (int k = 0; k < 32; k++) {
        if (expected[2*k] != hex[digest[k] >> 4] || expected[2*k+1] != hex[digest[k] & 15]) {
            atomic_store(&batch->mismatch, 1);
            return 0;
        }
    }
    batch->files[i].length = st.st_size;
    return 1;
}

static int resolve_path(struct batch *batch, int i) {
    char actual[PATH_MAX];
    int fd = open(batch->files[i].path, O_PATH | O_CLOEXEC);
    if (fd < 0) return 0;
    int found = location(fd, actual);
    close(fd);
    if (!found || strncmp(actual, batch->prefix, strlen(batch->prefix))) return 0;
    if (!strcmp(actual, batch->files[i].path)) return 1;
    char *resolved = strdup(actual);
    if (!resolved) return 0;
    free(batch->files[i].path);
    batch->files[i].path = resolved;
    return 1;
}

static void *worker(void *data) {
    struct batch *batch = data;
    unsigned char *buffer = malloc(READ_BLOCK);
    if (!buffer) atomic_store(&batch->failed, 1);
    while (!atomic_load(&batch->failed)) {
        int i = atomic_fetch_add(&batch->next, 1);
        if (i >= batch->count) break;
        if (!resolve_path(batch, i) || !pin(batch, i)) {
            atomic_store(&batch->failed, 1);
            break;
        }
        pthread_mutex_lock(&batch->priority);
        enqueue(batch, i);
        pthread_mutex_unlock(&batch->priority);
    }
    while (!atomic_load(&batch->failed)) {
        pthread_mutex_lock(&batch->priority);
        int i = batch->waiting ? batch->ready[--batch->waiting] : -1;
        pthread_mutex_unlock(&batch->priority);
        if (i < 0) break;
        if (!verify(batch, i, buffer)) atomic_store(&batch->failed, 1);
    }
    free(buffer);
    return NULL;
}

JNIEXPORT jintArray JNICALL Java_org_andmx_runtime_FileIntegrity_verifyBatchUnder(
        JNIEnv *env, jclass type, jstring prefix, jobjectArray paths, jobjectArray hashes, jlongArray lengths, jint parallel) {
    struct batch batch = {.priority = PTHREAD_MUTEX_INITIALIZER};
    int n = batch.count = (*env)->GetArrayLength(env, paths);
    jintArray result = NULL;
    if (n < 1 || n > LIMIT || (*env)->GetArrayLength(env, hashes) != n ||
        (*env)->GetArrayLength(env, lengths) != n) goto fail;
    batch.prefix = (*env)->GetStringUTFChars(env, prefix, NULL);
    if (!batch.prefix) return NULL;
    for (int i = 0; i < n; i++) batch.files[i].fd = -1;
    size_t prefix_len = strlen(batch.prefix);
    if (prefix_len < 2 || batch.prefix[0] != '/' || batch.prefix[prefix_len-1] != '/') goto cleanup;
    for (int i = 0; i < n; i++) {
        if (!(batch.files[i].path = get(env, paths, i, PATH_MAX-1))) goto cleanup;
        char *hex = batch.files[i].hex = get(env, hashes, i, 64);
        if (!hex || strlen(hex) != 64) goto cleanup;
    }
    pthread_t workers[3];
    int threads = 0;
    while (threads < 3 && threads + 1 < parallel && threads + 1 < n &&
           !pthread_create(&workers[threads], NULL, worker, &batch)) threads++;
    worker(&batch);
    for (int i = 0; i < threads; i++) pthread_join(workers[i], NULL);
    pthread_mutex_destroy(&batch.priority);
    if (atomic_load(&batch.failed)) goto cleanup;
    jint fds[LIMIT];
    jlong sizes[LIMIT];
    for (int i = 0; i < n; i++) {
        fds[i] = batch.files[i].fd;
        if (batch.files[i].length <= 0 || fcntl(fds[i], F_GETLEASE) != F_RDLCK) goto cleanup;
        sizes[i] = batch.files[i].length;
        const char *resolved = batch.files[i].path;
        int ascii = 1;
        for (const unsigned char *p = (const unsigned char *)resolved; *p; ++p)
            if (*p >= 128) ascii = 0;
        jstring canonical = ascii ? (*env)->NewStringUTF(env, resolved) : NULL;
        if ((*env)->ExceptionCheck(env)) goto cleanup;
        (*env)->SetObjectArrayElement(env, paths, i, canonical);
        if (canonical) (*env)->DeleteLocalRef(env, canonical);
        if ((*env)->ExceptionCheck(env)) goto cleanup;
    }
    result = (*env)->NewIntArray(env, n);
    if (result) {
        (*env)->SetLongArrayRegion(env, lengths, 0, n, sizes);
        if (!(*env)->ExceptionCheck(env)) (*env)->SetIntArrayRegion(env, result, 0, n, fds);
        if ((*env)->ExceptionCheck(env)) result = NULL;
    }
cleanup:
    (*env)->ReleaseStringUTFChars(env, prefix, batch.prefix);
    for (int i = 0; i < n; i++) {
        if (!result && batch.files[i].fd >= 0) close(batch.files[i].fd);
        free(batch.files[i].path);
        free(batch.files[i].hex);
    }
fail:
    if (!result && !(*env)->ExceptionCheck(env)) {
        jclass error = (*env)->FindClass(env, "java/io/IOException");
        if (error) (*env)->ThrowNew(env, error, atomic_load(&batch.mismatch) ? "Ubuntu ELF digest mismatch" : "Cannot pin Ubuntu ELF batch");
    }
    return result;
}

extern int elf_library_edges(int, const char *, char **);

struct record {
    char *path, *sum;
};

struct resolver {
    struct batch work;
    struct record *catalog, *plugin[LIMIT];
    int entries, running, cursor, xcb, hashing, opened_first, lanes;
    char *names[LIMIT], *edges[LIMIT];
    const char *base, *sources[LIMIT];
    pthread_mutex_t lock;
    pthread_cond_t ready;
};

static int compare_rows(const void *a, const void *b) {
    return strcmp(((const struct record *)a)->path, ((const struct record *)b)->path);
}

static struct record *lookup(struct resolver *r, const char *path) {
    struct record key = {.path = (char *)path};
    return bsearch(&key, r->catalog, r->entries, sizeof key, compare_rows);
}

static int schedule(struct resolver *r, const char *name) {
    if (!strcmp(name, "ld-linux-aarch64.so.1") || find(r->names, r->work.count, name) >= 0) return 1;
    if (r->work.count >= LIMIT - 2 || !name[0] || strchr(name, '/') || !strcmp(name, "..") || !strcmp(name, ".")) return 0;
    char *copy = strdup(name);
    if (!copy) return 0;
    r->names[r->work.count++] = copy;
    return 1;
}

static const char qt_dir[] = "usr/lib/aarch64-linux-gnu/qt6/plugins/platforms/";

static int prepare_source(struct resolver *r, int i) {
    const char *dirs[] = {"lib/aarch64-linux-gnu/", "usr/lib/aarch64-linux-gnu/", "lib/", "usr/lib/", qt_dir};
    char relative[PATH_MAX], full[PATH_MAX], canonical[PATH_MAX];
    size_t base = strlen(r->base);
    for (int k = 0; k < (r->plugin[i] ? 1 : 5); k++) {
        if (k == 4 && strcmp(r->names[i], "libqxcb.so")) break;
        int n = r->plugin[i] ? snprintf(relative, sizeof relative, "%s", r->plugin[i]->path)
                             : snprintf(relative, sizeof relative, "%s%s", dirs[k], r->names[i]);
        if (n < 0 || base + 1 + (size_t)n >= sizeof full) return 0;
        struct record *row = lookup(r, relative);
        if (!row && (k == 0 || k == 2)) continue;
        snprintf(full, sizeof full, "%s/%s", r->base, relative);
        int fd = open(full, O_CLOEXEC | O_PATH);
        if (fd < 0) {
            if (row) return 0;
            continue;
        }
        int valid = location(fd, canonical);
        close(fd);
        if (!valid || strncmp(canonical, r->base, base) || canonical[base] != '/') return 0;
        if (r->plugin[i] && strcmp(full, canonical)) return 0;
        if (!row) row = lookup(r, canonical + base + 1);
        if (!row) continue;
        r->sources[i] = row->path;
        r->work.files[i].path = strdup(canonical);
        r->work.files[i].hex = row->sum;
        return r->work.files[i].path && pin(&r->work, i);
    }
    return 0;
}

static void *resolve_worker(void *arg) {
    struct resolver *r = arg;
    unsigned char *buffer = malloc(READ_BLOCK);
    pthread_mutex_lock(&r->lock);
    if (!buffer) atomic_store(&r->work.failed, 1);
    while (!atomic_load(&r->work.failed)) {
        if (r->cursor == r->work.count && !r->work.waiting) {
            if (!r->running) break;
            pthread_cond_wait(&r->ready, &r->lock);
            continue;
        }
        int opening = r->cursor < r->work.count;
        if (opening && r->work.waiting && r->hashing < r->lanes - 1) {
            int largest = r->work.ready[r->work.waiting - 1];
            if (r->work.files[largest].original.st_size >= 1048576) opening = 0;
        }
        int i = opening ? r->cursor++ : r->work.ready[--r->work.waiting];
        if (!opening) {
            if (!r->opened_first) r->opened_first = r->cursor;
            r->hashing++;
        }
        r->running++;
        pthread_mutex_unlock(&r->lock);
        int ok = opening ? prepare_source(r, i) :
            verify(&r->work, i, buffer) && elf_library_edges(r->work.files[i].fd, r->names[i], &r->edges[i]);
        pthread_mutex_lock(&r->lock);
        r->running--;
        if (!opening) r->hashing--;
        if (opening && ok) {
            enqueue(&r->work, i);
            pthread_cond_signal(&r->ready);
            continue;
        }
        if (ok && r->xcb && !strcmp(r->names[i], "libQt6Gui.so.6")) ok = schedule(r, "libqxcb.so");
        if (ok && *r->edges[i]) {
            char *start = r->edges[i];
            for (;;) {
                char *end = strchr(start, ',');
                if (end) *end = 0;
                ok = schedule(r, start);
                if (!end) break;
                *end = ',';
                if (!ok) break;
                start = end + 1;
            }
        }
        if (!ok) atomic_store(&r->work.failed, 1);
        pthread_cond_broadcast(&r->ready);
    }
    pthread_cond_broadcast(&r->ready);
    pthread_mutex_unlock(&r->lock);
    free(buffer);
    return NULL;
}

JNIEXPORT jintArray JNICALL Java_org_andmx_runtime_FileIntegrity_resolveLibraries(
        JNIEnv *env, jclass type, jstring base, jobjectArray initial, jbyteArray table, jint entries,
        jobjectArray rows, jlongArray lengths, jint parallel, jlongArray cost) {
    struct resolver r = {.lock = PTHREAD_MUTEX_INITIALIZER, .ready = PTHREAD_COND_INITIALIZER};
    jintArray result = NULL;
    char *storage = NULL;
    r.entries = entries;
    r.lanes = parallel > 4 ? 4 : parallel < 1 ? 1 : parallel;
    int n = (*env)->GetArrayLength(env, initial);
    for (int i = 0; i < LIMIT; i++) r.work.files[i].fd = -1;
    jsize bytes = (*env)->GetArrayLength(env, table);
    if (r.entries < 1 || r.entries > 65536 || bytes < 66 || bytes > (32 << 20) ||
        n < 1 || n > LIMIT || (*env)->GetArrayLength(env, cost) != 6 || (*env)->GetArrayLength(env, rows) < 3 * (LIMIT - 2) ||
        (*env)->GetArrayLength(env, lengths) < LIMIT - 2) goto done;
    r.base = (*env)->GetStringUTFChars(env, base, NULL);
    if (!r.base || !(r.catalog = calloc(r.entries, sizeof *r.catalog))) goto done;
    storage = malloc((size_t)bytes + 1);
    if (!storage) goto done;
    (*env)->GetByteArrayRegion(env, table, 0, bytes, (jbyte *)storage);
    if ((*env)->ExceptionCheck(env) || memchr(storage, 0, bytes)) goto done;
    storage[bytes] = 0;
    char *next = storage;
    for (int i = 0; i < r.entries; i++) {
        if (!next) goto done;
        char *record = strsep(&next, "\n");
        size_t len = strlen(record);
        if (len < 66 || len >= PATH_MAX + 65 || record[64] != '\t' ||
            strspn(record, "0123456789abcdef") != 64) goto done;
        record[64] = 0;
        r.catalog[i].path = record + 65;
        r.catalog[i].sum = record;
    }
    if (next) goto done;
    qsort(r.catalog, r.entries, sizeof *r.catalog, compare_rows);
    r.xcb = lookup(&r, "lib/aarch64-linux-gnu/libqxcb.so") ||
        lookup(&r, "usr/lib/aarch64-linux-gnu/qt6/plugins/platforms/libqxcb.so");
    for (int i = 0; i < n; i++) {
        char *root = get(env, initial, i, PATH_MAX - 1);
        if (!root) goto done;
        char *slash = strrchr(root, '/');
        const char *name = slash ? slash + 1 : root;
        int ok = strlen(name) <= 255 && schedule(&r, name);
        if (ok && slash) {
            int index = find(r.names, r.work.count, name);
            struct record *plugin = lookup(&r, root);
            ok = index >= 0 && !r.plugin[index] && plugin && !strncmp(root, "usr/lib/", 8) &&
                !strstr(root, "/../") && !strstr(root, "/./") && !strstr(root, "//");
            if (ok) r.plugin[index] = plugin;
        }
        free(root);
        if (!ok) goto done;
    }
    pthread_t workers[3];
    int threads = 0;
    while (threads < 3 && threads + 1 < parallel &&
           !pthread_create(&workers[threads], NULL, resolve_worker, &r)) threads++;
    resolve_worker(&r);
    for (int i = 0; i < threads; i++) pthread_join(workers[i], NULL);
    if (atomic_load(&r.work.failed)) goto done;
    jint fds[LIMIT];
    jlong sizes[LIMIT];
    jlong elapsed[6] = {0};
    elapsed[5] = r.opened_first;
    for (int i = 0; i < r.work.count; i++) {
        const char *values[] = {r.names[i], r.sources[i], r.edges[i]};
        for (int k = 0; k < 3; k++) {
            jstring value = (*env)->NewStringUTF(env, values[k]);
            if (!value) goto done;
            (*env)->SetObjectArrayElement(env, rows, 3*i+k, value);
            (*env)->DeleteLocalRef(env, value);
            if ((*env)->ExceptionCheck(env)) goto done;
        }
        fds[i] = r.work.files[i].fd;
        sizes[i] = r.work.files[i].length;
        elapsed[0] += r.work.files[i].read_ns;
        elapsed[1] += r.work.files[i].hash_ns;
        elapsed[2] += r.work.files[i].pin_ns;
        elapsed[3] += sizes[i];
        elapsed[4] += r.work.files[i].mapped;
        if (sizes[i] <= 0 || fcntl(fds[i], F_GETLEASE) != F_RDLCK) goto done;
    }
    for (int i = 0; i < 3; i++) elapsed[i] /= 1000;
    (*env)->SetLongArrayRegion(env, cost, 0, 6, elapsed);
    if ((*env)->ExceptionCheck(env)) goto done;
    result = (*env)->NewIntArray(env, r.work.count);
    if (result) {
        (*env)->SetLongArrayRegion(env, lengths, 0, r.work.count, sizes);
        if (!(*env)->ExceptionCheck(env)) (*env)->SetIntArrayRegion(env, result, 0, r.work.count, fds);
        if ((*env)->ExceptionCheck(env)) result = NULL;
    }
done:
    for (int i = 0; i < r.work.count; i++) {
        if (!result && r.work.files[i].fd >= 0) close(r.work.files[i].fd);
        free(r.names[i]);
        free(r.work.files[i].path);
        free(r.edges[i]);
    }
    free(storage);
    free(r.catalog);
    if (r.base) (*env)->ReleaseStringUTFChars(env, base, r.base);
    pthread_mutex_destroy(&r.lock);
    pthread_cond_destroy(&r.ready);
    if (!result && !(*env)->ExceptionCheck(env)) {
        jclass error = (*env)->FindClass(env, "java/io/IOException");
        if (error) (*env)->ThrowNew(env, error, atomic_load(&r.work.mismatch) ?
            "Ubuntu ELF digest mismatch" : "Cannot resolve verified ELF dependencies");
    }
    return result;
}
