package org.andmx.runtime;

import android.graphics.Bitmap;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.file.StandardOpenOption;

public final class SharedDisplay implements AutoCloseable {
    public static final int WIDTH = 640;
    public static final int HEIGHT = 480;
    private static final int BYTES = WIDTH * HEIGHT * 4;
    private final ExecSession.LineFilter guest;
    private final ByteBuffer pixels;
    private final boolean desktop;
    private final String gpu;
    private final ExecSession session;
    final String front;

    static {
        System.loadLibrary("alr_frame");
    }

    SharedDisplay(ExecSession session, LinuxRuntime.Console machine) throws IOException {
        try (FileChannel file = FileChannel.open(machine.file("alr.pixels").toPath(), StandardOpenOption.READ, StandardOpenOption.WRITE)) {
            if (file.size() < BYTES) throw new IOException("Invalid ivshmem size");
            pixels = file.map(FileChannel.MapMode.READ_WRITE, 0, BYTES).order(ByteOrder.LITTLE_ENDIAN);
        }
        this.session = session;
        desktop = machine.options.ubuntu != null;
        front = machine.options.desktop == MachineOptions.Desktop.FRONT_GPU ? machine.file("alr.gpu").getAbsolutePath() : null;
        gpu = machine.options.desktop == MachineOptions.Desktop.SHARED_GPU || front != null ? machine.file("alr.gpu").getAbsolutePath() : null;
        guest = desktop ? session.openLineFilter(machine.options.virgl ? 20000 : 60000, "/bin/busybox", "chroot", "/ubuntu", "/usr/bin/python3", "-B", "-u", "/run/desktop.py")
            : session.openLineFilter(5000, "/sbin/android-runtime-exec", "--frame");
    }

    private static native boolean submit(ByteBuffer frame, android.view.Surface surface);

    public synchronized void renderTo(android.view.Surface surface) throws IOException {
        if (!submit(pixels, surface)) throw new IOException("Failed to post shared frame to Surface");
    }

    private static native void gray(ByteBuffer frame);

    private void send(String command) throws IOException {
        String response = guest.request(command);
        if (!"OK".equals(response)) throw new IOException("Frame command failed " + response);
    }

    private void requireDesktop() {
        if (!desktop) throw new IllegalStateException("Open an Ubuntu desktop first");
    }

    public DesktopGpu openDesktopGpu(android.view.Surface surface) throws IOException {
        requireDesktop();
        if (gpu != null) throw new IOException("Use the shared GPU scanout for this profile");
        return new DesktopGpu(session, pixels.duplicate(), surface);
    }

    public VirglDisplay openVirglDisplay(android.view.Surface target) throws IOException {
        if (gpu == null || front != null) throw new IllegalStateException("Use the shared VirGL profile");
        return new VirglDisplay(this, session, target);
    }

    public GpuScanout openGpuScanout(android.view.Surface surface) throws IOException {
        if (gpu == null) throw new IllegalStateException("Shared GPU was not requested");
        return new GpuScanout(gpu, surface);
    }

    public synchronized void captureDesktop() throws IOException {
        requireDesktop();
        send("desktop");
    }

    public synchronized boolean captureChangedDesktop() throws IOException {
        requireDesktop();
        return changed("changed");
    }

    public synchronized boolean consumeGpuDamage() throws IOException {
        if (gpu == null) throw new IllegalStateException("Shared GPU was not requested");
        return changed("dirty");
    }

    private boolean changed(String command) throws IOException {
        String status = guest.request(command);
        if ("IDLE".equals(status)) return false;
        if (!"OK".equals(status)) throw new IOException("Capture failed " + status);
        return true;
    }

    public synchronized String focusedTitle() throws IOException {
        requireDesktop();
        return guest.request("focus");
    }

    public synchronized boolean requestClose(String windowClass) throws IOException {
        return requestWindow("close-app", windowClass);
    }

    public synchronized boolean requestActivation(String windowClass) throws IOException {
        return requestWindow("activate", windowClass);
    }

    private boolean requestWindow(String operation, String windowClass) throws IOException {
        requireDesktop();
        if (!windowClass.matches("[a-zA-Z0-9_.-]{1,128}")) throw new IllegalArgumentException("Invalid window class");
        String result = guest.request(operation + " " + windowClass);
        if ("PENDING".equals(result)) return false;
        if (!"OK".equals(result)) throw new IOException(result);
        return true;
    }

    public static final class InputBatch {
        private final StringBuilder command = new StringBuilder("input");

        private void append(String event) {
            if (command.length() + event.length() >= 4095) throw new IllegalArgumentException("Input batch is full");
            command.append(' ').append(event);
        }

        public void pointer(int x, int y, int button, boolean pressed) {
            if (x < 0 || x >= WIDTH || y < 0 || y >= HEIGHT || button < 0 || button > 7)
                throw new IllegalArgumentException("Invalid pointer event");
            append("pointer," + x + "," + y + "," + button + "," + (pressed ? 1 : 0));
        }

        public void key(int keysym, boolean pressed) {
            if (keysym <= 0) throw new IllegalArgumentException("Invalid keysym");
            append("key," + keysym + "," + (pressed ? 1 : 0));
        }
    }

    public synchronized void input(InputBatch batch) throws IOException {
        requireDesktop();
        if (batch.command.length() > 5) send(batch.command.toString());
    }

    public void pointer(int x, int y, int button, boolean pressed) throws IOException {
        InputBatch batch = new InputBatch();
        batch.pointer(x, y, button, pressed);
        input(batch);
    }

    public void key(int keysym, boolean pressed) throws IOException {
        InputBatch batch = new InputBatch();
        batch.key(keysym, pressed);
        input(batch);
    }

    private void framebuffer(String action) throws IOException {
        if (desktop) throw new IllegalStateException("Ubuntu uses X11 capture");
        send(action);
    }

    public synchronized void pattern() throws IOException { framebuffer("pattern"); }
    public synchronized void present() throws IOException { framebuffer("present"); }
    public synchronized void capture() throws IOException { framebuffer("capture"); }

    public synchronized void grayscale(boolean accelerate) throws IOException {
        if (desktop) throw new IllegalStateException("Ubuntu uses X11 capture");
        if (accelerate) {
            if (!"BGRX_GRAY_640x480".equals(guest.request("host-gray"))) throw new IOException("Unsupported host request");
            gray(pixels);
        } else {
            send("gray");
        }
    }

    public synchronized void write(int[] argb) {
        if (argb.length != WIDTH * HEIGHT) throw new IllegalArgumentException("Wrong pixel count");
        pixels.asIntBuffer().put(argb);
    }

    public synchronized int[] read() {
        int[] data = new int[WIDTH * HEIGHT];
        pixels.asIntBuffer().get(data);
        if (desktop) for (int i = 0; i < data.length; i++) data[i] |= 0xff000000;
        return data;
    }

    public synchronized Bitmap hardwareBitmap() {
        Bitmap software = Bitmap.createBitmap(read(), WIDTH, HEIGHT, Bitmap.Config.ARGB_8888);
        try {
            return software.copy(Bitmap.Config.HARDWARE, false);
        } finally {
            software.recycle();
        }
    }

    @Override public synchronized void close() throws IOException { guest.close(); }
}
