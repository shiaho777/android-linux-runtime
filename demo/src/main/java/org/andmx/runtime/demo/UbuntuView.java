package org.andmx.runtime.demo;

import android.app.Activity;
import android.os.SystemClock;
import android.util.Log;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.widget.Toast;
import org.andmx.runtime.DirectScanout;
import org.andmx.runtime.ExecSession;
import org.andmx.runtime.GpuScanout;
import org.andmx.runtime.MachineOptions;
import org.andmx.runtime.LinuxRuntime;
import org.andmx.runtime.SharedDisplay;
import java.io.IOException;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

final class UbuntuView extends SurfaceView implements SurfaceHolder.Callback {
    private interface Input {
        void apply(SharedDisplay.InputBatch batch);
    }

    private final ArrayBlockingQueue<Input> events = new ArrayBlockingQueue<>(128);
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private volatile int generation;
    private volatile boolean connected;

    private final boolean shared;

    private final boolean direct;
    private final boolean front;
    private final boolean checkpoint;
    private final String client;
    private final Object visibility = new Object();
    private volatile boolean attached = true;
    private volatile boolean visible;

    UbuntuView(Activity context, String mode) {
        super(context);
        front = "desktop-front".equals(mode);
        direct = front || "desktop-direct".equals(mode);
        shared = direct || "desktop-gpu".equals(mode);
        checkpoint = "desktop-resume".equals(mode);
        client = mode.startsWith("app-") ? mode.substring(4) : null;
        getHolder().setFixedSize(640, 480);
        getHolder().addCallback(this);
        setFocusableInTouchMode(true);
        requestFocus();
    }

    @Override protected void onMeasure(int width, int height) {
        int w = Math.min(MeasureSpec.getSize(width), MeasureSpec.getSize(height) * 4 / 3);
        setMeasuredDimension(w, w * 3 / 4);
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        int id = ++generation;
        synchronized (visibility) {
            visible = true;
            visibility.notifyAll();
        }
        worker.execute(() -> {
            if (id == generation && !connected) display(holder, id);
        });
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        visible = false;
        generation++;
        connected = false;
    }

    @Override protected void onDetachedFromWindow() {
        generation++;
        synchronized (visibility) {
            attached = false;
            visibility.notifyAll();
        }
        worker.shutdown();
        super.onDetachedFromWindow();
    }

    private void display(SurfaceHolder holder, int id) {
        Process application = null;
        try {
            if (direct) {
                if (android.os.Build.VERSION.SDK_INT < 33) throw new IOException("SurfaceControl requires API 33");
                Log.i("LinuxRuntimeDemo", "FRONT_CAPABLE=" + DirectScanout.supportsFront() + " FRONT_REQUEST=" + front);
                if (front && !DirectScanout.supportsFront()) throw new IOException("No front-buffer support");
            }
            LinuxRuntime runtime = new LinuxRuntime(getContext());
            runtime.prepare(message -> Log.i("LinuxRuntimeDemo", message));
            if (id != generation) return;
            org.andmx.runtime.UbuntuProgram program = client == null ? null : new UbuntuApps(getContext()).install(client);
            try (ExecSession session = client != null ? UbuntuApps.open(getContext(), runtime) : runtime.openUbuntu(RuntimeLab.digest(getContext()), !checkpoint, true,
                    front ? MachineOptions.Desktop.FRONT_GPU : shared ? MachineOptions.Desktop.SHARED_GPU : MachineOptions.Desktop.SEQUENTIAL)) {
                boolean ready = client != null;
                if (client != null) application = UbuntuApps.launch(program, session, client);
                for (int i = 0; i < 240 && !ready && id == generation; ++i) {
                    ExecSession.Result r = session.execute(5000, new byte[0], "/bin/sh", "-c",
                        "test -S /ubuntu/tmp/.X11-unix/X1 && pidof xfwm4 >/dev/null");
                    if (r.exitCode == 0) {
                        ready = true;
                        break;
                    }
                    if (i % 20 == 0) {
                        ExecSession.Result progress = session.execute(20000, new byte[0], "/bin/sh", "-c",
                            "test -S /ubuntu/tmp/.X11-unix/X1 && echo X11_READY; ps -o comm | grep -E 'Xorg|Xvfb|xfce|mousepad|xfwm'");
                        Log.i("LinuxRuntimeDemo", "DESKTOP_POLL=" + i + " " +
                            new String(progress.stdout, java.nio.charset.StandardCharsets.UTF_8).trim());
                    }
                    SystemClock.sleep(500);
                }
                if (id != generation) return;
                if (!ready) throw new IOException("X server or window manager startup timeout");
                try (SharedDisplay screen = session.openDisplay();
                     org.andmx.runtime.DesktopGpu desktop = checkpoint || client != null ? screen.openDesktopGpu(holder.getSurface()) : null;
                     GpuScanout gpu = shared && !direct ? screen.openGpuScanout(holder.getSurface()) : null;
                     DirectScanout layer = direct ? new DirectScanout(screen, getSurfaceControl()) : null) {
                    if (direct) {
                        android.graphics.Canvas canvas = holder.lockCanvas();
                        if (canvas == null) throw new IOException("No SurfaceView background");
                        try {
                            canvas.drawColor(android.graphics.Color.BLACK);
                        } finally {
                            holder.unlockCanvasAndPost(canvas);
                        }
                    }
                    events.clear();
                    connected = true;
                    long start = SystemClock.elapsedRealtime();
                    int count = 0;
                    int polls = 0;
                    long nextLog = start + 5000;
                    boolean pending = false;
                    long resumeStart = 0;
                    while (attached) {
                        if (application != null && application.getErrorStream().available() > 0) {
                            byte[] message = new byte[1024];
                            int n = application.getErrorStream().read(message);
                            if (n > 0) Log.w("LinuxRuntimeDemo", client + " " + new String(message, 0, n, java.nio.charset.StandardCharsets.UTF_8));
                        }
                        if (application != null && !application.isAlive()) {
                            if (application.exitValue() != 0) throw new IOException(client + " " + UbuntuApps.error(application));
                            post(() -> ((Activity)getContext()).finish());
                            break;
                        }
                        if (id != generation) {
                            if (!checkpoint || count == 0 || visible) break;
                            long bytes = desktop.suspendToDisk();
                            Log.i("LinuxRuntimeDemo", "SUSPENDED_BYTES=" + bytes);
                            synchronized (visibility) {
                                while (attached && !visible) visibility.wait();
                                if (!attached) return;
                                id = generation;
                            }
                            resumeStart = SystemClock.elapsedRealtime();
                            desktop.resume(holder.getSurface());
                            Log.i("LinuxRuntimeDemo", "RESTORED_GPU_POST_MS=" + (SystemClock.elapsedRealtime() - resumeStart));
                            events.clear();
                            count = 0;
                            connected = true;
                        }
                        long frame = SystemClock.elapsedRealtime();
                        if (!events.isEmpty()) {
                            SharedDisplay.InputBatch batch = new SharedDisplay.InputBatch();
                            for (int i = 0; i < 64; i++) {
                                Input event = events.poll();
                                if (event == null) break;
                                event.apply(batch);
                            }
                            screen.input(batch);
                        }
                        if (!shared && count == 0) screen.captureDesktop();
                        if (pending || count == 0 || (shared ? screen.consumeGpuDamage() : screen.captureChangedDesktop())) {
                            if (id != generation) continue;
                            if (layer != null) pending = !layer.render();
                            else if (gpu != null) gpu.render();
                            else if (desktop != null) desktop.render();
                            else screen.renderTo(holder.getSurface());
                            if (!pending) {
                                count++;
                                if (resumeStart != 0) {
                                    Log.i("LinuxRuntimeDemo", "RESUMED_POST_MS=" + (SystemClock.elapsedRealtime() - resumeStart));
                                    resumeStart = 0;
                                }
                            }
                        }
                        polls++;
                        if (polls == 1 || frame >= nextLog) {
                            Log.i("LinuxRuntimeDemo", "SHARED_GPU=" + shared + " SURFACE_POSTS=" + count + " POLLS=" + polls +
                                " ELAPSED_MS=" + (SystemClock.elapsedRealtime() - start));
                            if (layer != null) Log.i("LinuxRuntimeDemo", layer.statistics());
                            nextLog = frame + 5000;
                        }
                        long wait = 33 + frame - SystemClock.elapsedRealtime();
                        if (wait > 0 && events.isEmpty()) SystemClock.sleep(wait);
                    }
                }
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            Log.e("LinuxRuntimeDemo", "Desktop wait interrupted", e);
        } catch (IOException | RuntimeException failure) {
            if (id == generation) {
                Log.e("LinuxRuntimeDemo", "Desktop session failed", failure);
                post(() -> Toast.makeText(getContext(), failure.toString(), Toast.LENGTH_LONG).show());
            }
        } finally {
            if (application != null && application.isAlive()) application.destroyForcibly();
            connected = false;
        }
    }

    private void enqueue(Input event) {
        if (connected && !events.offer(event)) {
            events.clear();
            generation++;
            connected = false;
            Log.e("LinuxRuntimeDemo", "Input overflow, closing desktop");
            ((Activity)getContext()).finish();
        }
    }

    @Override public boolean onTouchEvent(MotionEvent e) {
        int action = e.getActionMasked();
        if (action != MotionEvent.ACTION_DOWN && action != MotionEvent.ACTION_UP &&
            action != MotionEvent.ACTION_CANCEL && action != MotionEvent.ACTION_MOVE) return true;
        int x = Math.max(0, Math.min(639, (int)(e.getX() * 640 / getWidth())));
        int y = Math.max(0, Math.min(479, (int)(e.getY() * 480 / getHeight())));
        int button = action == MotionEvent.ACTION_MOVE ? 0 : 1;
        if (button != 0 || events.remainingCapacity() > 120) {
            enqueue(screen -> screen.pointer(x, y, button, action == MotionEvent.ACTION_DOWN));
        }
        return true;
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int sym;
        switch (event.getKeyCode()) {
            case KeyEvent.KEYCODE_ENTER: sym = 0xff0d; break;
            case KeyEvent.KEYCODE_DEL: sym = 0xff08; break;
            case KeyEvent.KEYCODE_TAB: sym = 0xff09; break;
            case KeyEvent.KEYCODE_SHIFT_LEFT: case KeyEvent.KEYCODE_SHIFT_RIGHT: sym = 0xffe1; break;
            case KeyEvent.KEYCODE_CTRL_LEFT: case KeyEvent.KEYCODE_CTRL_RIGHT: sym = 0xffe3; break;
            case KeyEvent.KEYCODE_DPAD_LEFT: sym = 0xff51; break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: sym = 0xff53; break;
            case KeyEvent.KEYCODE_DPAD_UP: sym = 0xff52; break;
            case KeyEvent.KEYCODE_DPAD_DOWN: sym = 0xff54; break;
            default:
                sym = event.getUnicodeChar(0);
                if (sym < 32 || sym >= 127) return super.dispatchKeyEvent(event);
        }
        boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
        enqueue(screen -> screen.key(sym, down));
        return true;
    }
}
