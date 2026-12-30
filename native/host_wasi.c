#include <jni.h>
#include <string.h>
#include "wasm3.h"
#include "lines.h"

typedef struct {
    const uint8_t *input;
    uint32_t length, offset;
    uint8_t output[32];
    uint32_t used;
} Streams;

static m3ApiRawFunction(stream_io) {
    m3ApiReturnType(uint32_t)
    m3ApiGetArg(uint32_t, fd)
    m3ApiGetArgMem(uint32_t *, vector)
    m3ApiGetArg(uint32_t, count)
    m3ApiGetArgMem(uint32_t *, done)
    if (fd != (uint32_t)(uintptr_t)_ctx->userdata) m3ApiReturn(8);
    if (count != 1) m3ApiReturn(28);
    m3ApiCheckMem(vector, 8);
    m3ApiCheckMem(done, 4);
    uint8_t *data = m3ApiOffsetToPtr(vector[0]);
    uint32_t size = vector[1];
    m3ApiCheckMem(data, size);
    Streams *s = m3_GetUserData(runtime);
    if (fd == 0) {
        if (size > s->length - s->offset) size = s->length - s->offset;
        memcpy(data, s->input + s->offset, size);
        s->offset += size;
    } else {
        if (size > sizeof s->output - s->used) m3ApiReturn(51);
        memcpy(s->output + s->used, data, size);
        s->used += size;
    }
    *done = size;
    m3ApiReturn(0);
}

JNIEXPORT jbyteArray JNICALL Java_org_andmx_runtime_PortableTools_countLines(JNIEnv *env, jclass type, jbyteArray input) {
    if (!input || (*env)->GetArrayLength(env, input) > 2 * 1024 * 1024) {
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalArgumentException"), "Input exceeds 2 MiB");
        return NULL;
    }
    jbyte *bytes = (*env)->GetByteArrayElements(env, input, NULL);
    if (!bytes) return NULL;
    Streams streams = {.input = (uint8_t *)bytes, .length = (*env)->GetArrayLength(env, input)};
    IM3Environment environment = m3_NewEnvironment();
    IM3Runtime runtime = environment ? m3_NewRuntime(environment, 16384, &streams) : NULL;
    IM3Module module = NULL;
    IM3Function run;
    uint32_t status = 1;
    M3Result error = runtime ? m3_ParseModule(environment, &module, program, sizeof program) : "Cannot allocate WASI runtime";
    if (!error) {
        error = m3_LoadModule(runtime, module);
        if (error) m3_FreeModule(module);
    }
    if (!error) error = m3_LinkRawFunctionEx(module, "wasi_snapshot_preview1", "fd_read", "i(iiii)", stream_io, NULL);
    if (!error) error = m3_LinkRawFunctionEx(module, "wasi_snapshot_preview1", "fd_write", "i(iiii)", stream_io, (void *)1);
    if (!error) error = m3_FindFunction(&run, runtime, "run");
    if (!error) error = m3_CallV(run);
    if (!error) error = m3_GetResultsV(run, &status);
    jbyteArray result = NULL;
    if (error || status) {
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/io/IOException"), error ? error : "WASI I/O failed");
    } else {
        result = (*env)->NewByteArray(env, streams.used);
        if (result) (*env)->SetByteArrayRegion(env, result, 0, streams.used, (const jbyte *)streams.output);
    }
    if (runtime) m3_FreeRuntime(runtime);
    if (environment) m3_FreeEnvironment(environment);
    (*env)->ReleaseByteArrayElements(env, input, bytes, JNI_ABORT);
    return result;
}
