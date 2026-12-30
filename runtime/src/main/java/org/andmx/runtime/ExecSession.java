package org.andmx.runtime;

import java.io.BufferedOutputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.ScheduledThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

public final class ExecSession implements AutoCloseable {
    private static final int MAGIC = 0x414c5202;
    private static final int LIMIT = 2 * 1024 * 1024;
    private final LinuxRuntime.Console machine;
    private DataInputStream input;
    private DataOutputStream output;
    private final ScheduledThreadPoolExecutor timer = new ScheduledThreadPoolExecutor(1, r -> {
        Thread t = new Thread(r, "Alpine execution watchdog");
        t.setDaemon(true);
        return t;
    });
    private boolean closed;
    private boolean suspended;
    private boolean inMemory;
    private LineFilter filter;

    public static final class Result {
        private final int reason;
        public final int exitCode;
        public final boolean timedOut;
        public final boolean outputLimited;
        public final byte[] stdout;
        public final byte[] stderr;

        private Result(int code, int reason, byte[] stdout, byte[] stderr) {
            this.reason = reason;
            exitCode = code;
            timedOut = reason == 1;
            outputLimited = reason == 2;
            this.stdout = stdout;
            this.stderr = stderr;
        }
    }

    ExecSession(LinuxRuntime.Console machine) throws IOException {
        this(machine, false);
    }

    ExecSession(LinuxRuntime.Console machine, boolean restored) throws IOException {
        this.machine = machine;
        input = new DataInputStream(machine.input());
        output = new DataOutputStream(new BufferedOutputStream(machine.output()));
        timer.setRemoveOnCancelPolicy(true);
        if (restored) {
            try {
                Result probe = execute(15000, new byte[0], "/bin/true");
                if (probe.exitCode != 0 || probe.timedOut || probe.outputLimited)
                    throw new IOException("Restored guest unresponsive");
                machine.archive.discard();
            } catch (IOException e) {
                if (!closed) release();
                throw e;
            }
        } else exchange(null, null, 60000, false);
    }

    public synchronized Result execute(int timeoutMillis, byte[] stdin, String... argv) throws IOException {
        checkIdle();
        return exchange(arguments(timeoutMillis, stdin, argv), stdin, timeoutMillis, false);
    }

    public synchronized java.io.File x11Socket() throws IOException {
        if (closed || suspended || machine.options == null || machine.options.desktop != MachineOptions.Desktop.NATIVE_X11)
            throw new IOException("No native X11 server in this session");
        return machine.file("alr.x11");
    }

    public synchronized SharedDisplay openDisplay() throws IOException {
        checkIdle();
        if (machine.options == null || !machine.options.graphics) throw new IOException("Graphics not configured");
        return new SharedDisplay(this, machine);
    }

    public synchronized boolean engineSupportsKvm() throws IOException {
        checkIdle();
        try (MachineControl control = machine.monitor()) {
            return control.command("query-kvm").optBoolean("present");
        }
    }

    public synchronized boolean kvmEnabled() throws IOException {
        checkIdle();
        try (MachineControl control = machine.monitor()) {
            return control.command("query-kvm").optBoolean("enabled");
        }
    }

    public synchronized String translationStatistics() throws IOException {
        if (closed || suspended) throw new IOException("Session is closed or suspended");
        try (MachineControl control = machine.monitor()) {
            return control.jit();
        }
    }

    public synchronized void pause() throws IOException {
        if (closed || suspended) throw new IOException("Session is closed or suspended");
        try (MachineControl control = machine.monitor()) {
            control.command("stop");
            inMemory = true;
            suspended = true;
        }
    }

    public synchronized long saveDesktop() throws IOException {
        checkIdle();
        if (machine.archive == null) throw new IOException("Requires an offline software Ubuntu session");
        long size = suspendToDisk();
        try {
            machine.persist();
            return size;
        } finally {
            release();
        }
    }

    public synchronized long suspendToDisk() throws IOException {
        if (closed || suspended) throw new IOException("Session is closed or suspended");
        if (machine.options == null || machine.options.virgl || machine.options.desktop == MachineOptions.Desktop.NATIVE_X11 || (machine.options.graphics && machine.options.ubuntu == null))
            throw new IOException("Snapshot requires an offline console or software Ubuntu desktop");
        if (filter != null && !filter.started) throw new IOException("Start or close the filter before suspending");
        Result sync = filter != null && filter.started ? syncWorker() : execute(10000, new byte[0], "/bin/sync");
        if (sync.exitCode != 0) throw new IOException("Cannot sync guest disk");
        try {
            long size = machine.save();
            suspended = true;
            return size;
        } catch (IOException e) {
            release();
            throw e;
        }
    }

    public synchronized void resume() throws IOException {
        if (closed || !suspended) throw new IOException("Session is not suspended");
        try {
            if (inMemory) {
                try (MachineControl control = machine.monitor()) {
                    control.command("cont");
                }
                suspended = false;
                inMemory = false;
                return;
            }
            machine.restore();
            input = new DataInputStream(machine.input());
            output = new DataOutputStream(new BufferedOutputStream(machine.output()));
            suspended = false;
            Result ready = filter != null && filter.started ? syncWorker() : execute(5000, new byte[0], "/bin/true");
            if (ready.exitCode != 0) throw new IOException("Guest resume failed");
        } catch (IOException e) {
            if (!closed) release();
            throw e;
        }
    }

    private Result syncWorker() throws IOException {
        return exchange(new byte[0], new byte[0], -1, false);
    }

    private void checkIdle() throws IOException {
        if (closed || suspended) throw new IOException("Session is closed or suspended");
        if (filter != null) throw new IOException("Close the current filter before executing another program");
    }

    private static byte[] arguments(int timeoutMillis, byte[] stdin, String[] argv) throws IOException {
        if (timeoutMillis < 1 || timeoutMillis > 900000 || stdin.length > LIMIT ||
            argv.length == 0 || argv.length > 256 || !argv[0].startsWith("/")) {
            throw new IllegalArgumentException("Invalid guest execution request");
        }
        ByteArrayOutputStream args = new ByteArrayOutputStream();
        for (String arg : argv) {
            if (arg.indexOf(0) >= 0 || arg.length() > 65535) throw new IllegalArgumentException("Invalid argument");
            byte[] bytes = arg.getBytes(StandardCharsets.UTF_8);
            if (args.size() + bytes.length + 1 > 65536) throw new IllegalArgumentException("Arguments exceed 64 KiB");
            args.write(bytes);
            args.write(0);
        }
        return args.toByteArray();
    }

    public synchronized LineFilter prewarm(int timeoutMillis, String request, String expected, String... argv) throws IOException {
        LineFilter worker = openLineFilter(timeoutMillis, argv);
        try {
            if (!worker.request(request).equals(expected)) throw new IOException("Unexpected warm-up reply");
            return worker;
        } catch (IOException | RuntimeException failure) {
            try {
                worker.close();
            } catch (IOException closeError) {
                failure.addSuppressed(closeError);
            }
            throw failure;
        }
    }

    public synchronized LineFilter openLineFilter(int timeoutMillis, String... argv) throws IOException {
        checkIdle();
        filter = new LineFilter(arguments(timeoutMillis, new byte[0], argv), timeoutMillis);
        return filter;
    }

    public final class LineFilter implements AutoCloseable {
        private final byte[] args;
        private final int timeout;
        private boolean started;

        private LineFilter(byte[] args, int timeout) {
            this.args = args;
            this.timeout = timeout;
        }

        public String request(String line) throws IOException {
            synchronized (ExecSession.this) {
                if (closed || suspended || filter != this) throw new IOException("Filter is closed or suspended");
                if (line.length() > 4095 || line.indexOf('\n') >= 0) throw new IllegalArgumentException("Invalid line");
                byte[] data = (line + "\n").getBytes(StandardCharsets.UTF_8);
                if (data.length > 4096) throw new IllegalArgumentException("Line exceeds 4096 bytes");
                Result result = exchange(started ? new byte[0] : args, data, timeout, !started);
                if (result.reason != 3) {
                    filter = null;
                    if (result.timedOut) throw new SocketTimeoutException("Guest filter timed out");
                    if (result.outputLimited) throw new IOException("Guest filter exceeded output limit");
                    throw new IOException("Guest filter failed to return one line, exit " + result.exitCode);
                }
                started = true;
                return new String(result.stdout, 0, result.stdout.length - 1, StandardCharsets.UTF_8);
            }
        }

        @Override public void close() throws IOException {
            synchronized (ExecSession.this) {
                if (closed || filter != this) return;
                if (suspended && inMemory) resume();
                filter = null;
                if (suspended) {
                    ExecSession.this.close();
                    return;
                }
                if (started) {
                    Result end = exchange(new byte[0], new byte[0], timeout, false);
                    if (end.reason != 0 || end.exitCode != 0 || end.stdout.length != 0 || end.stderr.length != 0)
                        throw new IOException("Filter did not exit cleanly");
                }
            }
        }
    }

    private Result exchange(byte[] args, byte[] stdin, int timeout, boolean startFilter) throws IOException {
        AtomicBoolean expired = new AtomicBoolean();
        ScheduledFuture<?> alarm = timer.schedule(() -> {
            expired.set(true);
            machine.abort();
        }, timeout + 10000L, TimeUnit.MILLISECONDS);
        try {
            if (args != null) {
                output.writeInt(MAGIC);
                output.writeInt(args.length | (startFilter ? Integer.MIN_VALUE : 0));
                output.writeInt(stdin.length);
                output.writeInt(timeout);
                output.write(args);
                output.write(stdin);
                output.flush();
            }
            if (input.readInt() != MAGIC) throw new IOException("Guest protocol mismatch");
            if (args == null) return null;
            int reason = input.readInt();
            int status = input.readInt();
            int out = input.readInt();
            int err = input.readInt();
            if (reason < 0 || reason > 4 || (reason == 3 && out == 0) || status < 0 || status > 255 ||
                out < 0 || out > LIMIT || err < 0 || err > LIMIT) {
                throw new IOException("Invalid guest reply");
            }
            Result result = new Result(status, reason, new byte[out], new byte[err]);
            input.readFully(result.stdout);
            input.readFully(result.stderr);
            return result;
        } catch (IOException failure) {
            try {
                release();
            } catch (IOException closing) {
                failure.addSuppressed(closing);
            }
            throw new IOException(expired.get() ? "Guest transport timed out" : "Guest execution channel failed", failure);
        } finally {
            alarm.cancel(false);
        }
    }

    private void release() throws IOException {
        closed = true;
        timer.shutdownNow();
        machine.close();
    }

    @Override
    public synchronized void close() throws IOException {
        if (closed) return;
        try {
            if (suspended && inMemory) resume();
            if (suspended) return;
            IOException filterFailure = null;
            if (filter != null) {
                try {
                    filter.close();
                } catch (IOException failure) {
                    if (closed) throw failure;
                    filterFailure = failure;
                }
            }
            output.writeInt(MAGIC);
            output.write(new byte[12]);
            output.flush();
            if (!machine.awaitExit() || machine.waitFor() != 0) throw new IOException("Guest shutdown failed");
            if (filterFailure != null) throw filterFailure;
        } catch (InterruptedException failure) {
            Thread.currentThread().interrupt();
            throw new IOException("Interrupted during shutdown", failure);
        } finally {
            if (!closed) release();
        }
    }
}
