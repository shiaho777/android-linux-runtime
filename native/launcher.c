#include <dlfcn.h>
#include <stdio.h>
#include <stdint.h>
#include <sys/uio.h>
#include <stdlib.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>

static EGLContext create_context(EGLDisplay dpy, EGLConfig config, EGLContext share, const EGLint *attrs) {
    EGLContext context = eglCreateContext(dpy, config, share, attrs);
    if (context != EGL_NO_CONTEXT || !attrs) return context;
    EGLint error = eglGetError();
    if (eglQueryAPI() != EGL_OPENGL_ES_API) return context;
    EGLint request[33];
    int major = 0, minor = -1, i = 0;
    for (; i < 32 && attrs[i] != EGL_NONE; i += 2) {
        request[i] = attrs[i];
        request[i+1] = attrs[i+1];
        if (attrs[i] == EGL_CONTEXT_CLIENT_VERSION) major = attrs[i+1];
        if (attrs[i] == EGL_CONTEXT_MINOR_VERSION_KHR) minor = i+1;
    }
    if (i == 32 || major != 3 || minor < 0 || request[minor] != 2) return context;
    request[i] = EGL_NONE;
    if (error != EGL_BAD_CONFIG && error != EGL_BAD_MATCH && error != EGL_BAD_ATTRIBUTE) {
        fprintf(stderr, "EGL context error %x\n", error);
        return EGL_NO_CONTEXT;
    }
    for (int version = 1; version >= 0; --version) {
        request[minor] = version;
        context = eglCreateContext(dpy, config, share, request);
        if (context != EGL_NO_CONTEXT) {
            fprintf(stderr, "Negotiated GLES 3.%d\n", version);
            return context;
        }
    }
    return EGL_NO_CONTEXT;
}

struct virgl_renderer_callbacks;

static int (*initialize_renderer)(void *, int, struct virgl_renderer_callbacks *);

int virgl_renderer_init(void *cookie, int flags, struct virgl_renderer_callbacks *callbacks) {
    if (!initialize_renderer || !callbacks) return -1;
    int *version = (int *)callbacks;
    if (*version == 4) *version = 3;
    fprintf(stderr, "VirGL callbacks v%d flags %x\n", *version, flags);
    return initialize_renderer(cookie, flags, callbacks);
}

int scanout_init(void *library);
int scanout_listen(void);

int main(int argc, char **argv) {
    void *library = dlopen("libqemu-system-aarch64.so", RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        fprintf(stderr, "%s\n", dlerror());
        return EXIT_FAILURE;
    }
    void (*init)(int, char **) = (void (*)(int, char **))dlsym(library, "qemu_init");
    int (*run)(void) = (int (*)(void))dlsym(library, "qemu_main_loop");
    void (*cleanup)(int) = (void (*)(int))dlsym(library, "qemu_cleanup");
    if (!init || !run || !cleanup) {
        fputs("Unsupported QEMU entry points\n", stderr);
        return EXIT_FAILURE;
    }
    if (getenv("ALR_VIRGL")) {
        __typeof__(&create_context) *create = dlsym(library, "epoxy_eglCreateContext");
        if (!create) {
            fputs("Missing Epoxy EGL dispatch\n", stderr);
            return EXIT_FAILURE;
        }
        initialize_renderer = dlsym(library, "virgl_renderer_init");
        if (!initialize_renderer || initialize_renderer == virgl_renderer_init) return EXIT_FAILURE;
        if (scanout_init(library)) {
            fputs("Unavailable VirGL resource interface\n", stderr);
            return EXIT_FAILURE;
        }
        *create = create_context;
    }
    init(argc, argv);
    if (scanout_listen()) {
        perror("Shared scanout socket");
        return EXIT_FAILURE;
    }
    int result = run();
    cleanup(result);
    return result;
}
