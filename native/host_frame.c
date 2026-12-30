#include <arm_neon.h>
#include <jni.h>
#include <android/native_window_jni.h>
#include "frame.h"

JNIEXPORT void JNICALL Java_org_andmx_runtime_SharedDisplay_gray(JNIEnv *env, jclass type, jobject frame) {
    uint8_t *data = (*env)->GetDirectBufferAddress(env, frame);
    if (!data || (*env)->GetDirectBufferCapacity(env, frame) < FRAME_BYTES) {
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalArgumentException"), "Invalid graphics plane");
        return;
    }
    for (int i = 0; i < FRAME_BYTES; i += 32) {
        uint8x8x4_t p = vld4_u8(data + i);
        uint16x8_t value = vmull_u8(p.val[0], vdup_n_u8(29));
        value = vmlal_u8(value, p.val[1], vdup_n_u8(150));
        value = vmlal_u8(value, p.val[2], vdup_n_u8(77));
        p.val[0] = p.val[1] = p.val[2] = vshrn_n_u16(value, 8);
        vst4_u8(data + i, p);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}


JNIEXPORT jboolean JNICALL Java_org_andmx_runtime_SharedDisplay_submit(JNIEnv *env, jclass type, jobject frame, jobject surface) {
    uint8_t *data = (*env)->GetDirectBufferAddress(env, frame);
    if (!data || (*env)->GetDirectBufferCapacity(env, frame) < FRAME_BYTES || !surface) return JNI_FALSE;
    ANativeWindow *window = ANativeWindow_fromSurface(env, surface);
    if (!window) return JNI_FALSE;
    ANativeWindow_Buffer buffer;
    int ok = !ANativeWindow_setBuffersGeometry(window, WIDTH, HEIGHT, WINDOW_FORMAT_RGBA_8888) &&
             !ANativeWindow_lock(window, &buffer, NULL);
    if (ok) {
        ok = buffer.width == WIDTH && buffer.height == HEIGHT && buffer.stride >= WIDTH &&
             buffer.format == WINDOW_FORMAT_RGBA_8888;
        if (ok) {
            for (int y = 0; y < HEIGHT; ++y) {
                uint8_t *dst = (uint8_t *)buffer.bits + y * buffer.stride * 4;
                for (int x = 0; x < WIDTH; x += 16) {
                    uint8x16x4_t p = vld4q_u8(data + 4 * (y * WIDTH + x));
                    uint8x16x4_t rgba = {{p.val[2], p.val[1], p.val[0], vdupq_n_u8(255)}};
                    vst4q_u8(dst + x * 4, rgba);
                }
            }
        }
        if (ANativeWindow_unlockAndPost(window)) ok = 0;
    }
    ANativeWindow_release(window);
    return ok ? JNI_TRUE : JNI_FALSE;
}
