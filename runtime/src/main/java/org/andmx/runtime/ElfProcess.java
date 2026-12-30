package org.andmx.runtime;

import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

public final class ElfProcess extends Process {
    static {
        System.loadLibrary("alr_integrity");
    }

    private static native int create(byte[] packet, int argc, int envc, int output);
    private static native int awaitExit(int pid);
    private static native int collect(int pid);
    private final int pid;
    private final CountDownLatch done = new CountDownLatch(1);
    private int status;
    private RuntimeException failure;

    private static void append(ByteArrayOutputStream packet, String value) throws IOException {
        if (value.indexOf(0) >= 0) throw new IOException("Invalid process argument");
        packet.write(value.getBytes(StandardCharsets.UTF_8));
        packet.write(0);
        if (packet.size() > 1048576) throw new IOException("Process arguments too large");
    }

    ElfProcess(ProcessBuilder command, File output) throws IOException {
        ByteArrayOutputStream packet = new ByteArrayOutputStream();
        append(packet, command.directory().getAbsolutePath());
        for (String arg : command.command()) append(packet, arg);
        for (java.util.Map.Entry<String, String> var : command.environment().entrySet())
            append(packet, var.getKey() + "=" + var.getValue());
        Thread waiter = new Thread(this::reap, "Ubuntu exit");
        waiter.setDaemon(true);
        try (ParcelFileDescriptor file = ParcelFileDescriptor.open(output,
                ParcelFileDescriptor.MODE_WRITE_ONLY | ParcelFileDescriptor.MODE_CREATE | ParcelFileDescriptor.MODE_TRUNCATE)) {
            pid = create(packet.toByteArray(), command.command().size(), command.environment().size(), file.getFd());
            if (pid <= 1) throw new IOException("ELF spawn failed: " + Os.strerror(-pid));
            try {
                waiter.start();
            } catch (Throwable e) {
                destroyForcibly();
                reap();
                throw e;
            }
        }
    }

    private void reap() {
        int error = awaitExit(pid);
        synchronized (this) {
            try {
                if (error != 0) throw new IllegalStateException("Waiting for ELF: " + Os.strerror(error));
                status = collect(pid);
                if (status < 0) throw new IllegalStateException(Os.strerror(-status));
            } catch (Exception e) {
                failure = new IllegalStateException("Failed to reap ELF", e);
            } finally {
                done.countDown();
            }
        }
    }

    public int childPid() { return pid; }
    @Override public boolean isAlive() { return done.getCount() != 0; }
    @Override public int waitFor() throws InterruptedException { done.await(); return exitValue(); }
    @Override public boolean waitFor(long time, TimeUnit unit) throws InterruptedException { return done.await(time, unit); }
    @Override public int exitValue() {
        if (isAlive()) throw new IllegalThreadStateException();
        if (failure != null) throw failure;
        return status;
    }

    private synchronized void signal(int sig) {
        if (!isAlive()) return;
        try {
            Os.kill(pid, sig);
        } catch (ErrnoException e) {
            if (e.errno != OsConstants.ESRCH) throw new IllegalStateException(e);
        }
    }

    @Override public void destroy() { signal(OsConstants.SIGTERM); }
    @Override public Process destroyForcibly() { signal(OsConstants.SIGKILL); return this; }
    @Override public OutputStream getOutputStream() {
        return new OutputStream() {
            @Override public void write(int b) throws IOException { throw new IOException("Standard input is closed"); }
        };
    }
    @Override public InputStream getInputStream() { return new ByteArrayInputStream(new byte[0]); }
    @Override public InputStream getErrorStream() { return new ByteArrayInputStream(new byte[0]); }
}
