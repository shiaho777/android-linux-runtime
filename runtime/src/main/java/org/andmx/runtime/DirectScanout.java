package org.andmx.runtime;

import android.annotation.TargetApi;
import android.hardware.HardwareBuffer;
import android.hardware.SyncFence;
import android.os.Build;
import android.view.SurfaceControl;
import java.io.IOException;
import java.time.Duration;
import java.util.concurrent.atomic.AtomicLong;

@TargetApi(33)
public final class DirectScanout implements AutoCloseable {
    private static final long USAGE = HardwareBuffer.USAGE_GPU_COLOR_OUTPUT |
        HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE | HardwareBuffer.USAGE_COMPOSER_OVERLAY;
    private final SurfaceControl layer;
    private static native int front(String path, HardwareBuffer[] buffer);
    private static native boolean ack(int fd);
    private final GpuScanout gpu;
    private final String path;
    private static final java.util.concurrent.ExecutorService observations =
        java.util.concurrent.Executors.newSingleThreadExecutor();
    private final AtomicLong missing = new AtomicLong();
    private final AtomicLong delayed = new AtomicLong();
    private final HardwareBuffer[] buffers = new HardwareBuffer[3];
    private final int[] framebuffers = new int[3];
    private final boolean[] owned = new boolean[3];
    private final SyncFence[] fences = new SyncFence[3];
    private final AtomicLong completed = new AtomicLong();
    private final AtomicLong presented = new AtomicLong();
    private final AtomicLong lastPresent = new AtomicLong();
    private final AtomicLong committed = new AtomicLong();
    private int cursor;
    private boolean closed;
    private long submitted;
    private long released;
    private long busy;
    private long blockedSince;

    public static boolean supportsFront() {
        return Build.VERSION.SDK_INT >= 33 && HardwareBuffer.isSupported(640, 480, HardwareBuffer.RGBA_8888,
            1, USAGE | HardwareBuffer.USAGE_FRONT_BUFFER);
    }

    public DirectScanout(SharedDisplay display, SurfaceControl parent) throws IOException {
        path = display.front;
        if (path != null && !supportsFront()) throw new IOException("Front-buffer rendering unavailable");
        if (Build.VERSION.SDK_INT < 33 || parent == null || !parent.isValid() ||
            !HardwareBuffer.isSupported(640, 480, HardwareBuffer.RGBA_8888, 1, USAGE))
            throw new IOException("SurfaceControl scanout unavailable");
        layer = new SurfaceControl.Builder().setName("Ubuntu-VirGL").setParent(parent).setOpaque(true).setHidden(true).build();
        if (path != null) {
            gpu = null;
            return;
        }
        try {
            gpu = display.openGpuScanout(null);
        } catch (IOException | RuntimeException e) {
            layer.release();
            throw e;
        }
        try {
            for (int i = 0; i < buffers.length; i++) {
                buffers[i] = HardwareBuffer.create(640, 480, HardwareBuffer.RGBA_8888, 1, USAGE);
                framebuffers[i] = gpu.attach(buffers[i]);
            }
        } catch (IOException | RuntimeException e) {
            close();
            throw e;
        }
    }

    private synchronized void release(int slot, SyncFence fence) {
        if (closed) {
            fence.close();
            return;
        }
        fences[slot] = fence;
        owned[slot] = false;
        released++;
    }

    private synchronized int take() throws IOException {
        if (closed) throw new IOException("SurfaceControl layer closed");
        for (int i = 0; i < buffers.length; i++) {
            int slot = (cursor + i) % buffers.length;
            if (owned[slot]) continue;
            SyncFence fence = fences[slot];
            if (fence != null) {
                if (fence.isValid() && !fence.await(Duration.ZERO)) continue;
                fence.close();
                fences[slot] = null;
            }
            blockedSince = 0;
            owned[slot] = true;
            cursor = (slot + 1) % buffers.length;
            return slot;
        }
        busy++;
        long now = System.nanoTime();
        if (blockedSince == 0) blockedSince = now;
        if (now - blockedSince > 2000000000L) throw new IOException("Compositor buffer release timed out");
        return -1;
    }

    @TargetApi(35)
    private void track(SurfaceControl.Transaction tx) {
        tx.addTransactionCompletedListener(observations, stats -> {
            completed.incrementAndGet();
            try (SyncFence fence = stats.getPresentFence()) {
                if (!fence.isValid()) {
                    missing.incrementAndGet();
                    return;
                }
                if (fence.getSignalTime() == SyncFence.SIGNAL_TIME_PENDING) {
                    delayed.incrementAndGet();
                    if (!fence.await(Duration.ofMillis(250))) {
                        missing.incrementAndGet();
                        return;
                    }
                }
                long signal = fence.getSignalTime();
                if (signal <= 0 || signal == SyncFence.SIGNAL_TIME_PENDING) return;
                if (lastPresent.getAndAccumulate(signal, Math::max) < signal) presented.incrementAndGet();
            }
        });
    }

    private boolean postFront() throws IOException {
        HardwareBuffer[] result = new HardwareBuffer[1];
        int fd = front(path, result);
        if (fd < 0) throw new IOException("Front buffer unavailable " + fd);
        try (HardwareBuffer buffer = result[0]; SurfaceControl.Transaction tx = new SurfaceControl.Transaction()) {
            tx.setLayer(layer, 1).setVisibility(layer, true).setBuffer(layer, buffer);
            tx.addTransactionCommittedListener(Runnable::run, committed::incrementAndGet);
            if (Build.VERSION.SDK_INT >= 35) track(tx);
            tx.apply();
            submitted++;
            return true;
        } finally {
            if (!ack(fd)) throw new IOException("Front-buffer handoff failed");
        }
    }

    public boolean render() throws IOException {
        if (path != null) return postFront();
        int slot = take();
        if (slot < 0) return false;
        gpu.render(framebuffers[slot]);
        try (SurfaceControl.Transaction tx = new SurfaceControl.Transaction()) {
            tx.setLayer(layer, 1).setVisibility(layer, true);
            tx.setBuffer(layer, buffers[slot], null, fence -> release(slot, fence));
            tx.addTransactionCommittedListener(Runnable::run, committed::incrementAndGet);
            if (Build.VERSION.SDK_INT >= 35) track(tx);
            tx.apply();
            submitted++;
            return true;
        }
    }

    public synchronized String statistics() {
        return "SUBMIT=" + submitted + " COMMIT=" + committed.get() + " COMPLETE=" + completed.get() +
            " UNIQUE_PRESENT_FENCE=" + presented.get() + " RELEASE=" + released + " BUSY=" + busy + " DELAYED=" + delayed.get() + " UNKNOWN=" + missing.get();
    }

    @Override public void close() {
        synchronized (this) {
            if (closed) return;
            closed = true;
            for (SyncFence fence : fences) if (fence != null) fence.close();
        }
        try (SurfaceControl.Transaction tx = new SurfaceControl.Transaction()) {
            tx.setBuffer(layer, null).setVisibility(layer, false).reparent(layer, null).apply();
        } finally {
            layer.release();
            if (gpu != null) gpu.close();
            for (HardwareBuffer buffer : buffers) if (buffer != null) buffer.close();
        }
    }
}
