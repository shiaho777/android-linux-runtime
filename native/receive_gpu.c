#include <android/hardware_buffer_jni.h>
#include <android/hardware_buffer.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <jni.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int release_frame(int fd) {
    glFinish();
    int ok = send(fd, "R", 1, MSG_NOSIGNAL) == 1;
    close(fd);
    return ok;
}

static int receive(JNIEnv *env, jstring path, jobjectArray direct) {
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    const char *bytes = (*env)->GetStringUTFChars(env, path, NULL);
    if (!bytes) return -1;
    size_t length = strlcpy(address.sun_path, bytes, sizeof address.sun_path);
    (*env)->ReleaseStringUTFChars(env, path, bytes);
    if (length >= sizeof address.sun_path) return -2;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -3;
    struct timeval limit = { .tv_sec = 2 };
    struct ucred peer;
    socklen_t size = sizeof peer;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit) ||
        connect(fd, (struct sockaddr *)&address, sizeof address) ||
        getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) || peer.uid != getuid()) {
        close(fd);
        return -4;
    }
    AHardwareBuffer *buffer = NULL;
    if (AHardwareBuffer_recvHandleFromUnixSocket(fd, &buffer) || !buffer) {
        close(fd);
        return -5;
    }
    AHardwareBuffer_Desc desc;
    AHardwareBuffer_describe(buffer, &desc);
    if (direct) {
        uint64_t usage = AHARDWAREBUFFER_USAGE_FRONT_BUFFER | AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
        int valid = desc.width == 640 && desc.height == 480 && desc.layers == 1 &&
                    desc.format == AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM && (desc.usage & usage) == usage;
        jobject object = valid ? AHardwareBuffer_toHardwareBuffer(env, buffer) : NULL;
        AHardwareBuffer_release(buffer);
        if (object) {
            (*env)->SetObjectArrayElement(env, direct, 0, object);
            if (!(*env)->ExceptionCheck(env)) return fd;
        }
        send(fd, "R", 1, MSG_NOSIGNAL);
        close(fd);
        return -7;
    }
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC client = (void *)eglGetProcAddress("eglGetNativeClientBufferANDROID");
    PFNEGLCREATEIMAGEKHRPROC create = (void *)eglGetProcAddress("eglCreateImageKHR");
    PFNEGLDESTROYIMAGEKHRPROC destroy = (void *)eglGetProcAddress("eglDestroyImageKHR");
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC bind_image = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    EGLDisplay display = eglGetCurrentDisplay();
    int ok = 0;
    if (desc.width == 640 && desc.height == 480 && desc.layers == 1 &&
        desc.format == AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM && client && create && destroy && bind_image) {
        EGLImageKHR image = create(display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, client(buffer), NULL);
        if (image) {
            bind_image(GL_TEXTURE_2D, image);
            ok = glGetError() == GL_NO_ERROR;
            destroy(display, image);
        }
    }
    AHardwareBuffer_release(buffer);
    if (ok) return fd;
    release_frame(fd);
    return -6;
}

JNIEXPORT jint JNICALL Java_org_andmx_runtime_GpuScanout_acquire(JNIEnv *env, jclass type, jstring path) {
    return receive(env, path, NULL);
}

JNIEXPORT jint JNICALL Java_org_andmx_runtime_DirectScanout_front(JNIEnv *env, jclass type, jstring path, jobjectArray target) {
    return receive(env, path, target);
}

JNIEXPORT jboolean JNICALL Java_org_andmx_runtime_DirectScanout_ack(JNIEnv *env, jclass type, jint fd) {
    int ok = send(fd, "R", 1, MSG_NOSIGNAL) == 1;
    close(fd);
    return ok;
}

JNIEXPORT jboolean JNICALL Java_org_andmx_runtime_GpuScanout_release(JNIEnv *env, jclass type, jint fd) {
    return release_frame(fd);
}


JNIEXPORT jint JNICALL Java_org_andmx_runtime_GpuScanout_output(JNIEnv *env, jclass type, jobject target) {
    AHardwareBuffer *buffer = AHardwareBuffer_fromHardwareBuffer(env, target);
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC client = (void *)eglGetProcAddress("eglGetNativeClientBufferANDROID");
    PFNEGLCREATEIMAGEKHRPROC create = (void *)eglGetProcAddress("eglCreateImageKHR");
    PFNEGLDESTROYIMAGEKHRPROC destroy = (void *)eglGetProcAddress("eglDestroyImageKHR");
    PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC bind = (void *)eglGetProcAddress("glEGLImageTargetRenderbufferStorageOES");
    EGLDisplay display = eglGetCurrentDisplay();
    if (!buffer || !client || !create || !destroy || !bind || display == EGL_NO_DISPLAY) return 0;
    EGLImageKHR image = create(display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, client(buffer), NULL);
    if (!image) return 0;
    GLuint output = 0, color = 0;
    glGenRenderbuffers(1, &color);
    glBindRenderbuffer(GL_RENDERBUFFER, color);
    bind(GL_RENDERBUFFER, image);
    destroy(display, image);
    glGenFramebuffers(1, &output);
    glBindFramebuffer(GL_FRAMEBUFFER, output);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    int valid = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && glGetError() == GL_NO_ERROR;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    glDeleteRenderbuffers(1, &color);
    if (!valid) {
        glDeleteFramebuffers(1, &output);
        return 0;
    }
    return (jint)output;
}
