package org.andmx.runtime.demo;

import android.content.Context;
import android.graphics.Bitmap;
import android.util.Log;
import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Arrays;
import java.util.concurrent.TimeUnit;
import org.andmx.runtime.Arm64Engine;
import org.andmx.runtime.ExecSession;
import org.andmx.runtime.LinuxRuntime;
import org.andmx.runtime.MachineOptions;
import org.andmx.runtime.SharedDisplay;
import org.andmx.runtime.UbuntuProgram;

final class UbuntuApps {
    final File root;
    private final Arm64Engine engine;
    private final Map<String,String> catalog = new LinkedHashMap<>();

    UbuntuApps(Context app) throws IOException {
        root = new File(app.getFilesDir(), "ubuntu-x11");
        engine = new Arm64Engine(app);
        try (BufferedReader input = new BufferedReader(new InputStreamReader(
                app.getAssets().open("ubuntu-x11.tsv"), StandardCharsets.US_ASCII))) {
            String line;
            while ((line = input.readLine()) != null) {
                String[] fields = line.split("\t");
                if (fields.length != 2 || catalog.put(fields[0], fields[1]) != null)
                    throw new IOException("Invalid Ubuntu catalog");
            }
        }
        java.nio.file.Files.createDirectories(new File(root, "home/ubuntu").toPath());
        java.nio.file.Files.createDirectories(new File(root, "tmp").toPath());
    }

    UbuntuProgram install(String name) throws IOException {
        UbuntuProgram program = engine.installFromRoot(root, "/usr/bin/" + name, catalog);
        Log.i("LinuxRuntimeDemo", "PROGRAM=" + name + " DEPS=" + program.dependencies.size());
        return program;
    }

    static ExecSession open(Context app, LinuxRuntime runtime) throws IOException {
        ExecSession session = runtime.openUbuntu(RuntimeLab.digest(app), false, false, MachineOptions.Desktop.NATIVE_X11);
        try {
            ExecSession.Result ready = session.execute(120000, new byte[0], "/bin/sh", "-c",
                "i=0; while [ ! -f /ubuntu/run/alr/x11-ready ] && [ $i -lt 120 ]; do sleep .5; i=$((i+1)); done; " +
                "tail -8 /run/ubuntu.log; test -f /ubuntu/run/alr/x11-ready");
            if (ready.exitCode != 0) throw new IOException("X11 failed " + new String(ready.stdout, StandardCharsets.UTF_8));
            Log.i("LinuxRuntimeDemo", "X11_READY=" + session.x11Socket().exists());
            return session;
        } catch (IOException e) {
            try { session.close(); } catch (IOException failure) { e.addSuppressed(failure); }
            throw e;
        }
    }

    static String error(Process child) throws IOException {
        byte[] buf = new byte[2048];
        int n = child.getErrorStream().read(buf);
        return "exit=" + child.exitValue() + " " + new String(buf, 0, Math.max(n, 0), StandardCharsets.UTF_8);
    }

    static void save(Context app, int[] data, String name) throws IOException {
        Bitmap bitmap = Bitmap.createBitmap(data, 640, 480, Bitmap.Config.ARGB_8888);
        try (OutputStream out = app.openFileOutput(name + ".png", 0)) {
            if (!bitmap.compress(Bitmap.CompressFormat.PNG, 100, out)) throw new IOException("Cannot save " + name);
        } finally {
            bitmap.recycle();
        }
    }

    static Process launch(UbuntuProgram app, ExecSession session, String name) throws IOException {
        if (name.equals("xeyes")) return app.startX11(session, "-geometry", "480x320+60+60");
        if (name.equals("ico")) return app.startX11(session, "-faces", "-sleep", "0.08");
        if (name.equals("xcalc")) return app.startX11WithDefaults(session, "XCalc", "-geometry", "320x448+160+10", "-xrm", "*font: fixed");
        throw new IOException("Unsupported demo " + name);
    }

    private String invoke(String name, String input, String... args) throws Exception {
        Process child = install(name).start(args);
        try {
            try (OutputStream out = child.getOutputStream()) {
                out.write(input.getBytes(StandardCharsets.UTF_8));
            }
            if (!child.waitFor(12, TimeUnit.SECONDS)) throw new IOException(name + " timed out");
            if (child.exitValue() != 0) throw new IOException(name + " " + error(child));
            try (BufferedReader reader = new BufferedReader(new InputStreamReader(child.getInputStream(), StandardCharsets.UTF_8))) {
                String first = reader.readLine();
                return first == null ? "" : first;
            }
        } finally {
            if (child.isAlive()) child.destroyForcibly();
        }
    }

    static void filesystem(Context app) throws Exception {
        UbuntuApps apps = new UbuntuApps(app);
        String release = apps.invoke("cat", "", "/etc/os-release");
        if (!release.contains("Ubuntu 25.04")) throw new IOException("Wrong guest release " + release);
        String suffix = "runtime-" + java.util.UUID.randomUUID();
        String file = "/home/ubuntu/" + suffix;
        String alias = "/tmp/" + suffix;
        File actual = new File(apps.root, file.substring(1));
        File link = new File(apps.root, alias.substring(1));
        try {
            String value = "ubuntu arm64";
            if (!value.equals(apps.invoke("tee", value + "\n", file)) ||
                !Arrays.equals(java.nio.file.Files.readAllBytes(actual.toPath()), (value + "\n").getBytes(StandardCharsets.UTF_8)))
                throw new IOException("Guest write mismatch");
            apps.invoke("ln", "", "-s", file, alias);
            if (!file.equals(apps.invoke("readlink", "", alias))) throw new IOException("Symlink mismatch");
            apps.invoke("truncate", "", "-s", "6", file);
            if (!"ubuntu".equals(apps.invoke("head", "", "-n", "1", alias))) throw new IOException("Truncate mismatch");
            apps.invoke("unlink", "", alias);
            apps.invoke("unlink", "", file);
            if (actual.exists() || java.nio.file.Files.exists(link.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS))
                throw new IOException("Guest unlink mismatch");
            Log.i("LinuxRuntimeDemo", "FILESYSTEM_OK=" + release);
        } finally {
            java.nio.file.Files.deleteIfExists(link.toPath());
            java.nio.file.Files.deleteIfExists(actual.toPath());
        }
        Map<String,String> missing = new LinkedHashMap<>(apps.catalog);
        missing.remove("lib/aarch64-linux-gnu/libXau.so.6");
        try {
            apps.engine.installFromRoot(apps.root, "/usr/bin/ico", missing);
            throw new IOException("Missing transitive dependency accepted");
        } catch (IOException expected) {
            if (!expected.getMessage().contains("Missing trusted dependency libXau.so.6")) throw expected;
        }
        Log.i("LinuxRuntimeDemo", "MISSING_TRANSITIVE_REJECTED");
    }

    static void test(Context app, LinuxRuntime runtime) throws Exception {
        UbuntuApps apps = new UbuntuApps(app);
        UbuntuProgram ico = apps.install("ico");
        UbuntuProgram eyes = apps.install("xeyes");
        try (ExecSession session = open(app, runtime)) {
            UbuntuProgram query = apps.engine.importFromGuest(session, "/usr/bin/xset", apps.catalog);
            if (!query.dependencies.contains("libXau.so.6")) throw new IOException("Missing X11 transport");
            Log.i("LinuxRuntimeDemo", "GUEST_XSET_DEPS=" + query.dependencies.size());
            Process q = query.startX11(session, "q");
            try {
                if (!q.waitFor(12, TimeUnit.SECONDS)) throw new IOException("X11 query timeout");
                if (q.exitValue() != 0) throw new IOException("X11 query " + error(q));
                Log.i("LinuxRuntimeDemo", "XSET_OK");
            } finally {
                if (q.isAlive()) q.destroyForcibly();
            }
            try (SharedDisplay screen = session.openDisplay()) {
                screen.captureDesktop();
                for (String name : new String[]{"ico", "xeyes"}) {
                    screen.pointer(120, 140, 0, false);
                    int[] background = screen.read();
                    Process child = name.equals("ico") ? ico.startX11(session, "-faces", "-sleep", "0.08") :
                        eyes.startX11(session, "-geometry", "480x320+60+60");
                    try {
                        int changed = 0;
                        int[] frame = null;
                        for (int t = 0; t < 24; t++) {
                            if (!child.isAlive()) throw new IOException(name + " " + error(child));
                            screen.captureDesktop();
                            frame = screen.read();
                            changed = differences(background, frame);
                            if (changed > 600) break;
                            android.os.SystemClock.sleep(80);
                        }
                        if (changed <= 600) throw new IOException(name + " empty frame " + changed);
                        if (name.equals("xeyes")) {
                            android.os.SystemClock.sleep(300);
                            screen.captureDesktop();
                            frame = screen.read();
                            changed = differences(background, frame);
                            if (changed < 50000) throw new IOException("Incomplete xeyes window");
                        }
                        save(app, frame, name);
                        screen.pointer(510, 310, 0, false);
                        int delta = 0;
                        for (int t = 0; t < 24 && delta < 100; t++) {
                            android.os.SystemClock.sleep(100);
                            screen.captureDesktop();
                            delta = differences(frame, screen.read());
                        }
                        if (delta < 100 || !child.isAlive()) throw new IOException(name + " stale frame " + delta);
                        Log.i("LinuxRuntimeDemo", "XCLIENT=" + name + " PIXELS=" + changed + " CHANGED=" + delta);
                    } finally {
                        child.destroyForcibly();
                        child.waitFor(3, TimeUnit.SECONDS);
                    }
                    android.os.SystemClock.sleep(350);
                    screen.captureDesktop();
                }
            }
        }
    }

    static int differences(int[] a, int[] b) {
        int count = 0;
        for (int i = 0; i < a.length; i++) if (a[i] != b[i]) count++;
        return count;
    }
}
