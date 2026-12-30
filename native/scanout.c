#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <errno.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>

struct resource_args {
    uint32_t handle, target, format, bind, width, height, depth, layers, level, samples, flags;
};

static int (*create_resource)(struct resource_args *, struct iovec *, uint32_t);
static int (*import_image)(struct resource_args *, void *);
static void (*unref_resource)(uint32_t);
static int (*get_info)(int, void *);
static int (*submit_command)(void *, int, int);
static void (*watch_fd)(int, void (*)(void *), void (*)(void *), void *);
static int server = -1;
static uint32_t handle;
static uint32_t active;
static EGLDisplay display;
static EGLImageKHR image;
static AHardwareBuffer *frame;
static PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC client_buffer;
static PFNEGLCREATEIMAGEKHRPROC create_image;
static PFNEGLDESTROYIMAGEKHRPROC destroy_image;
static PFNEGLCREATESYNCKHRPROC create_sync;
static PFNEGLDESTROYSYNCKHRPROC destroy_sync;
static PFNEGLCLIENTWAITSYNCKHRPROC wait_sync;
static struct {
    EGLContext context;
    EGLSyncKHR fence;
} writers[32];
static pthread_t owner;
static int unsafe;

static void retire(void) {
    for (unsigned i = 0; i < 32; ++i) {
        if (writers[i].fence) destroy_sync(display, writers[i].fence);
        writers[i].fence = NULL;
        writers[i].context = NULL;
    }
    if (image) destroy_image(display, image);
    if (frame) AHardwareBuffer_release(frame);
    image = NULL;
    frame = NULL;
    handle = active = 0;
}

static void serve(void *unused) {
    int fd = accept4(server, NULL, NULL, SOCK_CLOEXEC);
    if (fd < 0) return;
    struct ucred peer;
    socklen_t length = sizeof peer;
    struct timeval limit = { .tv_sec = 2 };
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) || peer.uid != getuid() ||
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit) ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit)) goto done;
    if (!frame || active != handle || unsafe || !pthread_equal(owner, pthread_self())) goto done;
    for (unsigned i = 0; i < 32; i++) {
        if (writers[i].fence) {
            if (wait_sync(display, writers[i].fence, 0, 250000000) != EGL_CONDITION_SATISFIED_KHR) goto done;
            destroy_sync(display, writers[i].fence);
            writers[i].fence = NULL;
            writers[i].context = NULL;
        }
    }
    if (AHardwareBuffer_sendHandleToUnixSocket(frame, fd)) goto done;
    char reply;
    if (recv(fd, &reply, 1, 0) != 1 || reply != 'R') {
        fputs("Scanout consumer did not release frame\n", stderr);
        _exit(78);
    }
done:
    close(fd);
}

int virgl_renderer_submit_cmd(void *commands, int context, int size) {
    int result = submit_command(commands, context, size);
    if (!frame || unsafe || result) return result;
    EGLContext current = eglGetCurrentContext();
    if (!current || !pthread_equal(owner, pthread_self())) {
        unsafe = 1;
        fputs("Invalid scanout rendering context\n", stderr);
        return result;
    }
    for (unsigned i = 0; i < 32; ++i) {
        if (writers[i].context && writers[i].context != current) continue;
        if (writers[i].fence) destroy_sync(display, writers[i].fence);
        writers[i].context = current;
        writers[i].fence = create_sync(display, EGL_SYNC_FENCE_KHR, NULL);
        if (!writers[i].fence) unsafe = 1;
        glFlush();
        return result;
    }
    unsafe = 1;
    return result;
}

int virgl_renderer_resource_get_info_ext(int id, void *info) {
    int result = get_info(id, info);
    if (server >= 0 && !result) {
        active = id;
        fprintf(stderr, "GPU scanout id=%d imported=%u\n", id, handle);
    }
    return result;
}

void virgl_renderer_resource_unref(uint32_t id) {
    unref_resource(id);
    if (frame && handle == id) retire();
}

int virgl_renderer_resource_create(struct resource_args *a, struct iovec *iov, uint32_t n) {
    if (server < 0 || n || frame || a->width != 640 || a->height != 480 || a->format != 1 ||
        !(a->bind & (1u << 18)) || a->target != 2 || a->samples > 1 || a->level)
        return create_resource(a, iov, n);
    AHardwareBuffer_Desc desc = {
        .width = a->width, .height = a->height, .layers = 1, .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
        .usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE
    };
    if (getenv("ALR_FRONT_GPU")) {
        desc.usage |= AHARDWAREBUFFER_USAGE_FRONT_BUFFER | AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
    }
    display = eglGetCurrentDisplay();
    if (display == EGL_NO_DISPLAY) display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    int result = AHardwareBuffer_allocate(&desc, &frame);
    if (!result) {
        image = create_image(display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, client_buffer(frame), NULL);
        result = image ? import_image(a, image) : -1;
    }
    fprintf(stderr, "GPU import handle=%u result=%d image=%d\n", a->handle, result, !!image);
    if (result) {
        retire();
        return create_resource(a, iov, n);
    }
    owner = pthread_self();
    handle = a->handle;
    return 0;
}

int scanout_init(void *library) {
    create_resource = dlsym(library, "virgl_renderer_resource_create");
    unref_resource = dlsym(library, "virgl_renderer_resource_unref");
    get_info = dlsym(library, "virgl_renderer_resource_get_info_ext");
    submit_command = dlsym(library, "virgl_renderer_submit_cmd");
    if (!create_resource || !unref_resource || !get_info || !submit_command ||
        create_resource == virgl_renderer_resource_create || submit_command == virgl_renderer_submit_cmd ||
        get_info == virgl_renderer_resource_get_info_ext || unref_resource == virgl_renderer_resource_unref) return -1;
    if (!getenv("ALR_SHARED_GPU")) return 0;
    import_image = dlsym(library, "virgl_renderer_resource_import_eglimage");
    watch_fd = dlsym(library, "qemu_set_fd_handler");
    client_buffer = (void *)eglGetProcAddress("eglGetNativeClientBufferANDROID");
    create_image = (void *)eglGetProcAddress("eglCreateImageKHR");
    destroy_image = (void *)eglGetProcAddress("eglDestroyImageKHR");
    create_sync = (void *)eglGetProcAddress("eglCreateSyncKHR");
    destroy_sync = (void *)eglGetProcAddress("eglDestroySyncKHR");
    wait_sync = (void *)eglGetProcAddress("eglClientWaitSyncKHR");
    if (!watch_fd || !import_image || !client_buffer || !create_image || !destroy_image ||
        !create_sync || !destroy_sync || !wait_sync) return -1;
    return 0;
}

int scanout_listen(void) {
    if (!watch_fd) return 0;
    struct sockaddr_un address = { .sun_family = AF_UNIX, .sun_path = "alr.gpu" };
    server = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (server < 0 || bind(server, (struct sockaddr *)&address, sizeof address) || listen(server, 1)) return -1;
    watch_fd(server, serve, NULL, NULL);
    return 0;
}
