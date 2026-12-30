package org.andmx.runtime.demo;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;

import org.andmx.runtime.ExecSession;
import org.andmx.runtime.UbuntuProgram;
import org.andmx.runtime.Arm64Engine;
import org.andmx.runtime.LinuxRuntime;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.io.ByteArrayOutputStream;
import java.util.concurrent.ScheduledThreadPoolExecutor;
import java.util.concurrent.ScheduledFuture;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.TimeUnit;

public final class Comparison extends Activity {
    private static final String TAG = "RuntimeComparison";
    private final byte[] empty = new byte[0];
    private List<String> base;
    private File lib;
    private Process shell;
    private BufferedReader lines;
    private final ScheduledThreadPoolExecutor timer = new ScheduledThreadPoolExecutor(1);

    @Override
    public void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            try {
                runComparison();
                Log.i(TAG, "COMPLETE");
            } catch (Exception e) {
                Log.e(TAG, "FAILED", e);
            } finally {
                timer.shutdownNow();
                finish();
            }
        }, "Compare guest execution").start();
    }

    private void runComparison() throws Exception {
        lib = new File(getApplicationInfo().nativeLibraryDir);
        File root = new File(getCacheDir(), "comparison");
        File link = new File(getCacheDir(), "libtalloc.so.2");
        Files.deleteIfExists(link.toPath());
        Files.createSymbolicLink(link.toPath(), new File(lib, "libtalloc.so").toPath());
        base = Arrays.asList(new File(lib, "libproot.so").getPath(), "--rootfs=" + root,
            "--bind=/dev", "--bind=/proc", "--bind=/sys", "-0", "--kill-on-exit", "--pwd=/root");
        LinuxRuntime runtime = new LinuxRuntime(this);
        runtime.prepare(message -> Log.i(TAG, message));
        timer.setRemoveOnCancelPolicy(true);
        if (getIntent().getBooleanExtra("gui", false)) {
            graphical(runtime, root);
            return;
        }
        shell = launch(new String[]{"/bin/sh"});
        lines = new BufferedReader(new InputStreamReader(shell.getInputStream(), StandardCharsets.UTF_8));
        long start = System.nanoTime();
        try (ExecSession session = getIntent().getBooleanExtra("elf", false) ? null : runtime.openSession(false)) {
            if (session == null) {
                elf(new Arm64Engine(this));
                return;
            }
            Log.i(TAG, "boot_us=" + (System.nanoTime() - start) / 1000);
            if (getIntent().getBooleanExtra("arm64", false)) {
                compute(session);
                return;
            }
            measure(session, "true", "", "/bin/true");
            measure(session, "jq", "42\n", "/usr/bin/jq", "-n", "6 * 7");
            measure(session, "stat2000", "2000\n", "/bin/sh", "-c",
                "i=0; while [ $i -lt 2000 ]; do [ -f /bin/busybox ] || exit 2; i=$((i+1)); done; echo $i");
            measure(session, "open1000", "1000\n", "/bin/sh", "-c",
                "i=0; while [ $i -lt 1000 ]; do read -r value </etc/alpine-release || exit 2; i=$((i+1)); done; echo $i");
            measure(session, "compute", "49995000\n", "/usr/bin/jq", "-n", "[range(0;10000)] | add");
            filters(session);
        } finally {
            shell.getOutputStream().close();
            if (!shell.waitFor(2, TimeUnit.SECONDS)) shell.destroyForcibly();
        }
    }

    private void graphical(LinuxRuntime runtime, File root) throws Exception {
        UbuntuApps apps = new UbuntuApps(this);
        UbuntuProgram eyes = apps.install("xeyes");
        UbuntuProgram query = apps.install("xset");
        Files.createDirectories(new File(root, "tmp/.X11-unix").toPath());
        try (ExecSession s = UbuntuApps.open(this, runtime);
             org.andmx.runtime.SharedDisplay screen = s.openDisplay()) {
            base = new ArrayList<>(base);
            base.add("--bind=" + s.x11Socket() + ":/tmp/.X11-unix/X1");
            for (int round = 0; round <= 10; round++) {
                long[] elapsed = new long[2];
                for (int k = 0; k < 2; k++) {
                    int mode = (k + round) % 2;
                    long start = System.nanoTime();
                    byte[] out = collect(mode == 0 ? launch(new String[]{"/usr/bin/xset", "-display", ":1", "q"}) :
                        query.startX11(s, "-display", ":1", "q"));
                    elapsed[mode] = (System.nanoTime() - start) / 1000;
                    if (!new String(out, StandardCharsets.UTF_8).contains("Keyboard Control:"))
                        throw new IOException("X11 query returned no keyboard state");
                }
                Log.i(TAG, "xset round=" + round + " proot=" + elapsed[0] + " arm64=" + elapsed[1]);
            }
            screen.captureDesktop();
            int[] initial = screen.read();
            for (int round = 0; round <= 10; round++) {
                long[] elapsed = new long[2];
                for (int k = 0; k < 2; k++) {
                    int mode = (k + round) % 2;
                    long start = System.nanoTime();
                    Process proc = mode == 0 ? launch(new String[]{"/usr/bin/xeyes", "-display", ":1", "-geometry", "480x320+60+60"}) :
                        eyes.startX11(s, "-display", ":1", "-geometry", "480x320+60+60");
                    try {
                        int pixels = 0;
                        for (int attempt = 0; attempt < 32; attempt++) {
                            if (!proc.isAlive()) throw new IOException("xeyes " + UbuntuApps.error(proc));
                            screen.captureDesktop();
                            pixels = UbuntuApps.differences(initial, screen.read());
                            if (pixels > 50000) break;
                        }
                        if (pixels <= 50000) throw new IOException("xeyes did not paint");
                        elapsed[mode] = (System.nanoTime() - start) / 1000;
                        if (!screen.requestClose("xeyes")) throw new IOException("Cannot locate xeyes window");
                        if (!proc.waitFor(8, TimeUnit.SECONDS)) throw new IOException("xeyes did not accept WM_DELETE_WINDOW");
                    } finally {
                        if (proc.isAlive()) proc.destroyForcibly();
                    }
                    for (int attempt = 0; attempt < 24; attempt++) {
                        screen.captureDesktop();
                        if (UbuntuApps.differences(initial, screen.read()) < 100) break;
                        if (attempt == 23) throw new IOException("xeyes window did not close " + mode);
                    }
                }
                Log.i(TAG, "xeyes round=" + round + " proot=" + elapsed[0] + " arm64=" + elapsed[1]);
            }
        }
    }

    private static String request(Process worker, BufferedReader replies, String input) throws IOException {
        worker.getOutputStream().write((input + "\n").getBytes(StandardCharsets.UTF_8));
        worker.getOutputStream().flush();
        return replies.readLine();
    }

    private final java.util.Map<String, UbuntuProgram> imports = new java.util.LinkedHashMap<>();

    private Process start(Arm64Engine engine, String name, String... args) throws IOException {
        if (imports.isEmpty()) return engine.start(name, args);
        UbuntuProgram program = imports.get(name);
        if (program == null) throw new IOException("Missing Ubuntu program " + name);
        return program.start(args);
    }

    private void installPrograms(Arm64Engine engine) throws IOException {
        try (BufferedReader table = new BufferedReader(new InputStreamReader(
                getAssets().open("ubuntu-programs.sha256"), StandardCharsets.US_ASCII))) {
            String row;
            while ((row = table.readLine()) != null) {
                String[] columns = row.split("  ");
                String name = columns[1];
                try (java.io.InputStream in = new java.io.FileInputStream(new File(getCacheDir(), "comparison/usr/bin/" + name))) {
                    imports.put(name, engine.installUbuntu(name, in, columns[0]));
                }
            }
        }
    }

    private void elf(Arm64Engine engine) throws Exception {
        if (getIntent().getBooleanExtra("installed", false)) {
            installPrograms(engine);
            Log.i(TAG, "INSTALLED=" + imports.size());
        }
        if (getIntent().getBooleanExtra("longMawk", false)) {
            timeElf(engine, "mawk", 10000000);
            return;
        }
        String[][] cases = {{"cat"}, {"wc", "-l"}, {"sort"}, {"uniq"}, {"tr", "ab", "AB"}, {"cut", "-c1"},
            {"base64"}, {"gzip", "-cn"}, {"head", "-n", "2"}, {"seq", "1", "5"}, {"mawk", "{print $1}"}};
        List<String[]> checks = new ArrayList<>(Arrays.asList(cases));
        if (!imports.isEmpty()) {
            checks.addAll(Arrays.asList(new String[][]{{"paste", "-sd,"}, {"basename", "/tmp/abc"},
                {"expand"}, {"tail", "-n", "1"}, {"date", "-u", "-d", "@0", "+%F"},
                {"od", "-An", "-tx1"}, {"uname", "-s"}, {"printf", "%04d", "123"}}));
            if (checks.size() != imports.size()) throw new IOException("Incomplete test set");
        }
        for (String[] test : checks) {
            String[] argv = test.clone();
            argv[0] = "/usr/bin/" + test[0];
            byte[] input = "beta 3\nalpha 2\nalpha 2\ngamma 1\n".getBytes(StandardCharsets.UTF_8);
            if (Arrays.asList("seq", "date", "uname", "basename", "printf").contains(test[0])) input = empty;
            byte[] expected = collect(launch(argv), input);
            byte[] got = collect(start(engine, test[0], Arrays.copyOfRange(test, 1, test.length)), input);
            if (expected.length == 0 || !Arrays.equals(expected, got)) throw new IOException("Output mismatch " + test[0]);
            Log.i(TAG, "MATCH=" + test[0] + " bytes=" + got.length);
        }
        timeElf(engine, "seq", 300);
        timeElf(engine, "mawk", 200000);
    }

    private void timeElf(Arm64Engine engine, String name, int size) throws Exception {
        for (int round = 0; round <= 24; round++) {
            int n = size + round;
            String[] args = name.equals("seq") ? new String[]{"1", Integer.toString(n)} :
                new String[]{"BEGIN {s=0; for(i=0;i<" + n + ";i++)s+=i; printf \"%.0f\\n\", s}"};
            String[] argv = new String[args.length + 1];
            argv[0] = "/usr/bin/" + name;
            System.arraycopy(args, 0, argv, 1, args.length);
            StringBuilder wanted = new StringBuilder();
            if (name.equals("mawk")) wanted.append((long)n * (n - 1) / 2).append('\n');
            else for (int i=1; i<=n; i++) wanted.append(i).append('\n');
            byte[] expected = wanted.toString().getBytes(StandardCharsets.UTF_8);
            long[] times = new long[3];
            for (int k=0; k<3; k++) {
                int j = (round + k) % 3;
                long start = System.nanoTime();
                byte[] value = j == 0 ? proot(argv) : j == 1 ? resident(argv) : collect(start(engine, name, args));
                times[j] = (System.nanoTime()-start)/1000;
                if (!Arrays.equals(value, expected)) throw new IOException(name + " output mismatch on " + j);
            }
            Log.i(TAG, name + " round=" + round + " proot=" + times[0] + " resident=" + times[1] + " arm64=" + times[2]);
        }
    }

    private void compute(ExecSession session) throws Exception {
        Arm64Engine engine = new Arm64Engine(this);
        String filter = "[range(0;.)] | add";
        String[] args = {"/usr/bin/jq", "--unbuffered", "-c", filter};
        Process traced = launch(args);
        Process direct = null;
        try {
            direct = engine.startJq("--unbuffered", "-c", filter);
            timer.schedule(traced::destroyForcibly, 60, TimeUnit.SECONDS);
            timer.schedule(direct::destroyForcibly, 60, TimeUnit.SECONDS);
            try (ExecSession.LineFilter vm = session.openLineFilter(10000, args);
                 BufferedReader a = new BufferedReader(new InputStreamReader(traced.getInputStream(), StandardCharsets.UTF_8));
                 BufferedReader b = new BufferedReader(new InputStreamReader(direct.getInputStream(), StandardCharsets.UTF_8))) {
                for (int i = 0; i <= 24; i++) {
                    int n = 10000 + i;
                    String expected = Long.toString((long)n * (n - 1) / 2);
                    String input = Integer.toString(n);
                    long[] t = new long[3];
                    for (int k = 0; k < t.length; k++) {
                        int j = (i+k) % t.length;
                        long start = System.nanoTime();
                        String value = j == 0 ? vm.request(input) : j == 1 ? request(traced, a, input) : request(direct, b, input);
                        t[j] = (System.nanoTime() - start) / 1000;
                        if (!expected.equals(value)) throw new IOException("Wrong worker result " + j);
                    }
                    Log.i(TAG, "warm round=" + i + " vm=" + t[0] + " proot=" + t[1] + " arm64=" + t[2]);
                }
            }
            for (Process process : new Process[]{traced, direct}) {
                process.getOutputStream().close();
                if (process.waitFor() != 0) throw new IOException("Worker exit failed");
            }
        } finally {
            if (traced.isAlive()) traced.destroyForcibly();
            if (direct != null && direct.isAlive()) direct.destroyForcibly();
        }
        for (int i = 0; i <= 24; i++) {
            int n = 10000 + i;
            byte[] expected = ((long)n * (n - 1) / 2 + "\n").getBytes(StandardCharsets.UTF_8);
            String expr = "[range(0;" + n + ")] | add";
            String[] argv = {"/usr/bin/jq", "-n", expr};
            long[] t = new long[4];
            for (int k = 0; k < t.length; k++) {
                int j = (i+k) % t.length;
                long start = System.nanoTime();
                byte[] value;
                if (j == 0) {
                    ExecSession.Result r = session.execute(10000, empty, argv);
                    if (r.exitCode != 0 || r.timedOut || r.outputLimited || r.stderr.length != 0) throw new IOException("VM failed");
                    value = r.stdout;
                } else if (j == 1) value = proot(argv);
                else if (j == 2) value = resident(argv);
                else value = collect(engine.startJq("-n", expr));
                t[j] = (System.nanoTime() - start) / 1000;
                if (!Arrays.equals(expected, value)) throw new IOException("Wrong command result " + j);
            }
            Log.i(TAG, "command round=" + i + " vm=" + t[0] + " proot=" + t[1] + " resident=" + t[2] + " arm64=" + t[3]);
        }
    }

    private void filters(ExecSession session) throws Exception {
        String[] args = {"/usr/bin/jq", "--unbuffered", "-c", ".n + 1"};
        Process jq = launch(args);
        ScheduledFuture<?> alarm = timer.schedule(() -> jq.destroyForcibly(), 15, TimeUnit.SECONDS);
        try (ExecSession.LineFilter filter = session.openLineFilter(5000, args);
             BufferedReader reader = new BufferedReader(new InputStreamReader(jq.getInputStream(), StandardCharsets.UTF_8))) {
            for (int i = 0; i <= 100; i++) {
                String request = "{\"n\":" + i + "}";
                long[] times = new long[2];
                for (int k = 0; k < 2; k++) {
                    int index = (i + k) % 2;
                    long start = System.nanoTime();
                    String reply;
                    if (index == 0) {
                        reply = filter.request(request);
                    } else {
                        jq.getOutputStream().write((request + "\n").getBytes(StandardCharsets.UTF_8));
                        jq.getOutputStream().flush();
                        reply = reader.readLine();
                    }
                    times[index] = (System.nanoTime() - start) / 1000;
                    if (!Integer.toString(i + 1).equals(reply)) throw new IOException("Unexpected filter reply");
                }
                Log.i(TAG, "filter round=" + i + " vm_us=" + times[0] + " worker_us=" + times[1]);
            }
            jq.getOutputStream().close();
            if (jq.waitFor() != 0) throw new IOException("PRoot filter failed");
        } finally {
            alarm.cancel(false);
            if (jq.isAlive()) jq.destroyForcibly();
        }
    }

    private void measure(ExecSession session, String name, String expected, String... argv) throws Exception {
        for (int round = 0; round <= 9; round++) {
            long[] times = new long[3];
            for (int k = 0; k < 3; k++) {
                int index = (round + k) % 3;
                long start = System.nanoTime();
                byte[] bytes;
                if (index == 0) {
                    ExecSession.Result result = session.execute(10000, empty, argv);
                    if (result.exitCode != 0 || result.timedOut || result.outputLimited || result.stderr.length != 0)
                        throw new IOException(name + " VM failed " + result.exitCode);
                    bytes = result.stdout;
                } else {
                    bytes = index == 1 ? proot(argv) : resident(argv);
                }
                times[index] = (System.nanoTime() - start) / 1000;
                if (!Arrays.equals(bytes, expected.getBytes(StandardCharsets.UTF_8))) {
                    throw new IOException(name + " unexpected output " + new String(bytes, StandardCharsets.UTF_8));
                }
            }
            Log.i(TAG, name + " round=" + round + " vm_us=" + times[0] + " proot_us=" + times[1] + " resident_us=" + times[2]);
        }
    }

    private Process launch(String[] argv) throws IOException {
        List<String> args = new ArrayList<>(base);
        args.addAll(Arrays.asList(argv));
        ProcessBuilder builder = new ProcessBuilder(args).redirectErrorStream(true);
        builder.environment().clear();
        builder.environment().put("PATH", "/sbin:/bin:/usr/sbin:/usr/bin");
        builder.environment().put("HOME", "/root");
        builder.environment().put("LD_LIBRARY_PATH", getCacheDir() + ":" + lib);
        builder.environment().put("PROOT_TMP_DIR", getCacheDir().toString());
        builder.environment().put("PROOT_LOADER", new File(lib, "libloader.so").getPath());
        return builder.start();
    }

    private byte[] resident(String[] argv) throws Exception {
        ScheduledFuture<?> alarm = timer.schedule(() -> shell.destroyForcibly(), 10, TimeUnit.SECONDS);
        try {
            StringBuilder command = new StringBuilder();
            for (String arg : argv) command.append(" '").append(arg.replace("'", "'\\''")).append("'");
            command.append(" </dev/null; echo RESULT=$?\n");
            shell.getOutputStream().write(command.toString().getBytes(StandardCharsets.UTF_8));
            shell.getOutputStream().flush();
            StringBuilder reply = new StringBuilder();
            String line;
            while ((line = lines.readLine()) != null) {
                if (line.equals("RESULT=0")) return reply.toString().getBytes(StandardCharsets.UTF_8);
                if (line.startsWith("RESULT=")) throw new IOException(line + " " + reply);
                reply.append(line).append('\n');
            }
            throw new IOException("PRoot shell closed");
        } finally {
            alarm.cancel(false);
        }
    }

    private byte[] proot(String[] argv) throws Exception {
        return collect(launch(argv));
    }

    private byte[] collect(Process p) throws Exception {
        return collect(p, empty);
    }

    private byte[] collect(Process p, byte[] input) throws Exception {
        ScheduledFuture<?> alarm = timer.schedule(() -> p.destroyForcibly(), 10, TimeUnit.SECONDS);
        try {
            if (input.length > 0) p.getOutputStream().write(input);
            p.getOutputStream().close();
            p.waitFor();
            ByteArrayOutputStream bytes = new ByteArrayOutputStream();
            byte[] buffer = new byte[1024];
            int n;
            while ((n = p.getInputStream().read(buffer)) != -1) bytes.write(buffer, 0, n);
            if (p.exitValue() != 0) {
                String error = new BufferedReader(new InputStreamReader(p.getErrorStream(), StandardCharsets.UTF_8)).readLine();
                throw new IOException("Command " + p.exitValue() + " " + bytes.toString("UTF-8") + " " + error);
            }
            return bytes.toByteArray();
        } finally {
            alarm.cancel(false);
            if (p.isAlive()) p.destroyForcibly();
        }
    }
}
