package org.andmx.runtime;

import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.view.Surface;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import static android.opengl.EGL14.*;
import static android.opengl.GLES30.*;
import static org.andmx.runtime.SharedDisplay.HEIGHT;
import static org.andmx.runtime.SharedDisplay.WIDTH;

public final class GpuScanout implements AutoCloseable {
    static {
        System.loadLibrary("alr_frame");
    }

    private static native int output(android.hardware.HardwareBuffer buffer);
    private static native int acquire(String path);
    private static native boolean release(int socket);

    private final String path;
    private final ByteBuffer source;
    private final Thread thread = Thread.currentThread();
    private final boolean window;
    private final int outputMode;
    private EGLDisplay display = EGL_NO_DISPLAY;
    private EGLContext context = EGL_NO_CONTEXT;
    private EGLSurface surface = EGL_NO_SURFACE;

    GpuScanout(String path, Surface target) throws IOException {
        this(path, target, null);
    }

    GpuScanout(String path, Surface target, ByteBuffer source) throws IOException {
        if ((path == null) == (source == null)) throw new IllegalArgumentException("Invalid frame source");
        this.source = source;
        this.path = path;
        window = target != null;
        if (!EGL_NO_CONTEXT.equals(eglGetCurrentContext())) throw new IOException("Scanout requires a dedicated EGL thread");
        try {
            display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            if (!eglInitialize(display, null, 0, null, 0)) throw new IOException("EGL display unavailable");
            int[] attributes = {EGL_RENDERABLE_TYPE, 64, EGL_SURFACE_TYPE, window ? EGL_WINDOW_BIT : EGL_PBUFFER_BIT,
                EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
            EGLConfig[] configs = new EGLConfig[1];
            int[] count = new int[1];
            if (!eglChooseConfig(display, attributes, 0, configs, 0, 1, count, 0) || count[0] == 0)
                throw new IOException("Missing GLES3 configuration");
            context = eglCreateContext(display, configs[0], EGL_NO_CONTEXT, new int[]{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, 0);
            surface = window ? eglCreateWindowSurface(display, configs[0], target, new int[]{EGL_NONE}, 0) :
                eglCreatePbufferSurface(display, configs[0], new int[]{EGL_WIDTH, WIDTH, EGL_HEIGHT, HEIGHT, EGL_NONE}, 0);
            if (EGL_NO_CONTEXT.equals(context) || EGL_NO_SURFACE.equals(surface) || !eglMakeCurrent(display, surface, surface, context))
                throw new IOException("Cannot bind EGL scanout");
            int vertex = shader(GL_VERTEX_SHADER, "#version 300 es\nuniform bool directOutput;out vec2 uv;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);uv=vec2(p.x,directOutput?p.y:1.-p.y);gl_Position=vec4(2.*p-1.,0,1);}");
            int fragment = shader(GL_FRAGMENT_SHADER, "#version 300 es\nprecision highp float;in vec2 uv;uniform sampler2D frame;out vec4 color;void main(){color=vec4(texture(frame,uv)." + (source == null ? "rgb" : "bgr") + ",1.);}");
            int program = glCreateProgram();
            glAttachShader(program, vertex);
            glAttachShader(program, fragment);
            glLinkProgram(program);
            glGetProgramiv(program, GL_LINK_STATUS, count, 0);
            if (count[0] == 0) throw new IOException(glGetProgramInfoLog(program));
            glUseProgram(program);
            outputMode = glGetUniformLocation(program, "directOutput");
            glGenTextures(1, count, 0);
            glBindTexture(GL_TEXTURE_2D, count[0]);
            if (source != null) glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, WIDTH, HEIGHT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glViewport(0, 0, WIDTH, HEIGHT);
            if (glGetError() != GL_NO_ERROR) throw new IOException("GL scanout initialization failed");
        } catch (IOException | RuntimeException e) {
            close();
            throw e;
        }
    }

    private static int shader(int type, String code) throws IOException {
        int shader = glCreateShader(type);
        glShaderSource(shader, code);
        glCompileShader(shader);
        int[] result = new int[1];
        glGetShaderiv(shader, GL_COMPILE_STATUS, result, 0);
        if (result[0] == 0) throw new IOException(glGetShaderInfoLog(shader));
        return shader;
    }

    int attach(android.hardware.HardwareBuffer buffer) throws IOException {
        if (window || thread != Thread.currentThread() || !context.equals(eglGetCurrentContext()))
            throw new IllegalStateException("Output requires an active offscreen context");
        int framebuffer = output(buffer);
        if (framebuffer == 0) throw new IOException("Cannot attach compositor buffer");
        return framebuffer;
    }

    public void render() throws IOException {
        render(0);
    }

    void render(int framebuffer) throws IOException {
        if (thread != Thread.currentThread() || EGL_NO_CONTEXT.equals(context) || !context.equals(eglGetCurrentContext()))
            throw new IllegalStateException("Inactive EGL thread");
        int fd = -1;
        if (source == null) {
            fd = acquire(path);
            if (fd < 0) throw new IOException("Shared scanout unavailable " + fd);
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, source);
        }
        try {
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glUniform1i(outputMode, framebuffer == 0 ? 0 : 1);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            if (glGetError() != GL_NO_ERROR) throw new IOException("Failed to sample scanout");
        } finally {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            if (fd >= 0 && !release(fd)) throw new IOException("Scanout release failed");
        }
        if (window && !eglSwapBuffers(display, surface)) throw new IOException("Scanout swap failed");
    }

    public int[] readForValidation() throws IOException {
        if (window) throw new IllegalStateException("Validation requires an offscreen surface");
        render();
        ByteBuffer bytes = ByteBuffer.allocateDirect(WIDTH * HEIGHT * 4).order(ByteOrder.LITTLE_ENDIAN);
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
        if (glGetError() != GL_NO_ERROR) throw new IOException("Validation readback failed");
        int[] data = new int[WIDTH * HEIGHT];
        for (int y = 0; y < HEIGHT; y++) {
            for (int x = 0; x < WIDTH; x++) {
                int pixel = bytes.getInt(((HEIGHT - 1 - y) * WIDTH + x) * 4);
                data[y * WIDTH + x] = 0xff000000 | ((pixel & 255) << 16) | (pixel & 65280) | ((pixel >>> 16) & 255);
            }
        }
        return data;
    }

    @Override public void close() {
        if (thread != Thread.currentThread()) throw new IllegalStateException("Wrong EGL thread");
        if (EGL_NO_DISPLAY.equals(display)) return;
        if (context.equals(eglGetCurrentContext())) eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (!EGL_NO_SURFACE.equals(surface)) eglDestroySurface(display, surface);
        if (!EGL_NO_CONTEXT.equals(context)) eglDestroyContext(display, context);
        eglTerminate(display);
        context = EGL_NO_CONTEXT;
        display = EGL_NO_DISPLAY;
    }
}
