package org.andmx.runtime;

import android.view.Surface;
import java.io.IOException;

public final class VirglDisplay implements AutoCloseable {
    private final SharedDisplay display;
    private final ExecSession session;
    private final Thread owner = Thread.currentThread();
    private GpuScanout renderer;
    private boolean paused;
    private boolean closed;

    VirglDisplay(SharedDisplay display, ExecSession session, Surface target) throws IOException {
        this.display = display;
        this.session = session;
        renderer = display.openGpuScanout(target);
    }

    private void checkOwner() {
        if (closed || owner != Thread.currentThread()) throw new IllegalStateException("Invalid VirGL display thread or lifetime");
    }

    private GpuScanout current() {
        checkOwner();
        if (renderer == null) throw new IllegalStateException("VirGL surface detached");
        return renderer;
    }

    public void render() throws IOException {
        current().render();
    }

    public int[] readForValidation() throws IOException {
        return current().readForValidation();
    }

    public void pause() throws IOException {
        current();
        if (paused) throw new IllegalStateException("VirGL session already paused");
        session.pause();
        paused = true;
    }

    public void detach() {
        GpuScanout previous = current();
        if (!paused) throw new IllegalStateException("Pause before detaching");
        previous.close();
        renderer = null;
    }

    public void attach(Surface target) throws IOException {
        checkOwner();
        if (!paused || renderer != null) throw new IllegalStateException("Expected detached VirGL surface");
        GpuScanout next = display.openGpuScanout(target);
        try {
            next.render();
            renderer = next;
        } catch (IOException | RuntimeException failure) {
            next.close();
            throw failure;
        }
    }

    public void resume() throws IOException {
        current();
        if (!paused) throw new IllegalStateException("VirGL session already running");
        session.resume();
        paused = false;
    }

    @Override public void close() throws IOException {
        if (closed) return;
        checkOwner();
        closed = true;
        if (renderer != null) renderer.close();
        if (paused) session.resume();
    }
}
