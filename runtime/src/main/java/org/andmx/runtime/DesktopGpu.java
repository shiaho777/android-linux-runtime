package org.andmx.runtime;

import android.view.Surface;
import java.io.IOException;
import java.nio.ByteBuffer;

public final class DesktopGpu implements AutoCloseable {
    private final ExecSession session;
    private final ByteBuffer pixels;
    private final Thread owner = Thread.currentThread();
    private GpuScanout renderer;
    private boolean suspended;
    private boolean closed;

    DesktopGpu(ExecSession session, ByteBuffer pixels, Surface surface) throws IOException {
        this.session = session;
        this.pixels = pixels;
        renderer = new GpuScanout(null, surface, pixels);
    }

    private void checkThread() {
        if (Thread.currentThread() != owner || closed) throw new IllegalStateException("Inactive desktop renderer");
    }

    private GpuScanout current() {
        checkThread();
        if (renderer == null) throw new IllegalStateException("Desktop GPU is suspended");
        return renderer;
    }

    public void render() throws IOException {
        current().render();
    }

    public int[] readForValidation() throws IOException {
        return current().readForValidation();
    }

    public long suspendToDisk() throws IOException {
        GpuScanout active = current();
        long bytes = session.suspendToDisk();
        active.close();
        renderer = null;
        suspended = true;
        return bytes;
    }

    public void resume(Surface target) throws IOException {
        checkThread();
        if (!suspended) throw new IllegalStateException("No GPU checkpoint");
        GpuScanout next = new GpuScanout(null, target, pixels);
        try {
            session.resume();
            next.render();
        } catch (IOException | RuntimeException failure) {
            next.close();
            throw failure;
        }
        suspended = false;
        renderer = next;
    }

    @Override public void close() {
        if (closed) return;
        checkThread();
        if (renderer != null) renderer.close();
        closed = true;
    }
}
