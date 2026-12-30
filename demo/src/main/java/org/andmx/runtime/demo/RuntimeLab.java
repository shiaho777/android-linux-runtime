package org.andmx.runtime.demo;

import android.content.Context;
import android.util.Log;
import org.andmx.runtime.ExecSession;
import org.andmx.runtime.Arm64Engine;
import org.andmx.runtime.PortableTools;
import org.andmx.runtime.SharedDisplay;
import org.andmx.runtime.GpuScanout;
import org.andmx.runtime.LinuxRuntime;
import org.andmx.runtime.MachineOptions;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

final class RuntimeLab {
    private static void report(String line) {
        Log.i("LinuxRuntimeDemo", line);
    }

    private static String command(ExecSession s, String... args) throws IOException {
        ExecSession.Result r = s.execute(60000, new byte[0], args);
        if (r.exitCode != 0 || r.timedOut || r.outputLimited) {
            throw new IOException("Exit " + r.exitCode + " " + new String(r.stderr, StandardCharsets.UTF_8));
        }
        return new String(r.stdout, StandardCharsets.UTF_8).trim();
    }

    private static long micros() {
        return System.nanoTime() / 1000;
    }

    private static String stats(ExecSession s) throws IOException {
        String info = s.translationStatistics().replaceAll("\\s+", " ");
        return info.substring(0, Math.min(info.length(), 224));
    }

    private static void translation(LinuxRuntime runtime) throws IOException {
        String[] argv = {"/usr/bin/jq", "--unbuffered", "-c", ".n+1"};
        try (ExecSession s = runtime.openOfflineSession(new MachineOptions(MachineOptions.Cpu.TCG,
                MachineOptions.Storage.WRITETHROUGH, false))) {
            for (int mode : new int[]{0, 1, 1, 0}) {
                try (ExecSession.LineFilter worker = mode == 0 ? null : s.prewarm(5000, "{\"n\":0}", "1", argv)) {
                    if (worker == null) s.execute(5000, "{\"n\":0}".getBytes(StandardCharsets.UTF_8), argv);
                    report("TB_START mode=" + mode + " " + stats(s));
                    long start = micros();
                    for (int i = 1; i <= 16; i++) {
                        String input = "{\"n\":" + i + "}";
                        String value;
                        if (worker == null) {
                            ExecSession.Result r = s.execute(5000, input.getBytes(StandardCharsets.UTF_8), argv);
                            if (r.exitCode != 0 || r.stderr.length != 0) throw new IOException("jq failed");
                            value = new String(r.stdout, StandardCharsets.UTF_8).trim();
                        } else value = worker.request(input);
                        if (!value.equals(Integer.toString(i + 1))) throw new IOException("jq mismatch");
                    }
                    long elapsed = micros() - start;
                    report("TB_END mode=" + mode + " elapsed_us=" + elapsed + " " + stats(s));
                }
            }
        }
    }

    static String digest(Context app) throws IOException {
        return new String(java.nio.file.Files.readAllBytes(new java.io.File(app.getFilesDir(), "ubuntu.sha256").toPath()),
            StandardCharsets.US_ASCII).trim();
    }

    private static void verifyScanout(SharedDisplay screen) throws IOException {
        try (GpuScanout gpu = screen.openGpuScanout(null)) {
            screen.captureDesktop();
            int[] reference = screen.read();
            int[] data = gpu.readForValidation();
            int matches = 0;
            int colorful = 0;
            for (int i = 0; i < reference.length; i++) {
                if (reference[i] == data[i]) matches++;
                if ((data[i] & 255) != ((data[i] >>> 16) & 255)) colorful++;
            }
            report("GPU_MATCH=" + matches + " COLOR_PIXELS=" + colorful);
            if (matches < 304128 || colorful < 250) throw new IOException("Scanout pixel mismatch");
            SharedDisplay.InputBatch batch = new SharedDisplay.InputBatch();
            batch.key(0xff0d, true);
            batch.key(0xff0d, false);
            for (int i = 0; i < 8; i++) {
                batch.key(0x77, true);
                batch.key(0x77, false);
            }
            screen.input(batch);
            int changed = 0;
            for (int trial = 0; trial < 15; trial++) {
                android.os.SystemClock.sleep(150);
                if (!screen.consumeGpuDamage()) continue;
                int[] after = gpu.readForValidation();
                changed = 0;
                for (int i = 0; i < data.length; i++) if (data[i] != after[i]) changed++;
                if (changed >= 100) break;
            }
            if (changed < 100) throw new IOException("Stale scanout");
            report("GPU_CHANGED=" + changed);
            long[][] times = new long[2][12];
            for (int i = 0; i < 12; i++) {
                for (int k = 0; k < 2; k++) {
                    int j = (i + k) % 2;
                    long start = micros();
                    if (j == 0) screen.captureDesktop();
                    else gpu.render();
                    times[j][i] = micros() - start;
                }
            }
            report("CAPTURE_VS_GPU_US=" + Arrays.deepToString(times));
        }
    }

    private static void restoreVirgl(ExecSession s) throws IOException {
        String renderer = command(s, "/bin/busybox", "chroot", "/ubuntu", "/bin/bash", "-c",
            "export DISPLAY=:1 LIBGL_ALWAYS_SOFTWARE=0; glxinfo -B | grep 'OpenGL renderer string'");
        if (!renderer.contains("virgl")) throw new IOException(renderer);
        report("VIRGL_RENDERER=" + renderer.trim());
        String pid = command(s, "/bin/busybox", "chroot", "/ubuntu", "/usr/bin/python3", "-c",
            "import subprocess,os; os.environ.update(DISPLAY=':1',LIBGL_ALWAYS_SOFTWARE='0'); " +
            "p=subprocess.Popen(['/usr/bin/glxgears','-geometry','320x240+20+60'],start_new_session=True," +
            "stdin=subprocess.DEVNULL,stdout=open('/run/gears.log','wb'),stderr=subprocess.STDOUT); print(p.pid)").trim();
        if (!pid.matches("[0-9]+")) throw new IOException("Invalid GL client PID");
        android.os.SystemClock.sleep(3000);
        report("GEARS_STATUS=" + command(s, "/bin/sh", "-c", "cat /ubuntu/run/gears.log; cat /proc/" + pid + "/comm"));
        try (SharedDisplay screen = s.openDisplay();
             org.andmx.runtime.VirglDisplay gpu = screen.openVirglDisplay(null)) {
            boolean mapped = false;
            for (int trial = 0; trial < 40; trial++) {
                if (screen.focusedTitle().equalsIgnoreCase("glxgears") || screen.requestActivation("glxgears")) {
                    mapped = true;
                    break;
                }
                android.os.SystemClock.sleep(300);
            }
            if (!mapped) throw new IOException("No glxgears window " + screen.focusedTitle());
            android.os.SystemClock.sleep(1000);
            report("GEARS_FOCUS=" + screen.focusedTitle());
            int[] initial = gpu.readForValidation();
            int moving = 0;
            for (int t = 0; t < 30 && moving < 1500; t++) {
                android.os.SystemClock.sleep(200);
                moving = UbuntuApps.differences(initial, gpu.readForValidation());
            }
            report("GEARS_BEFORE=" + moving);
            if (moving < 1500) throw new IOException("Static GL surface before pause");
            for (int round = 0; round < 3; round++) {
                gpu.pause();
                android.os.SystemClock.sleep(200);
                int[] before = gpu.readForValidation();
                gpu.detach();
                long start = micros();
                gpu.attach(null);
                int[] restored = gpu.readForValidation();
                int delta = UbuntuApps.differences(before, restored);
                report("VIRGL_REATTACH_US=" + (micros() - start) + " MISMATCH=" + delta);
                if (delta != 0) throw new IOException("Changed paused scanout");
                gpu.resume();
                int changed = 0;
                for (int t = 0; t < 40 && changed < 1500; t++) {
                    android.os.SystemClock.sleep(150);
                    int[] next = gpu.readForValidation();
                    changed = 0;
                    for (int i = 0; i < next.length; i++) {
                        int color = next[i];
                        int spread = Math.abs((color & 255) - ((color >>> 8) & 255)) +
                            Math.abs(((color >>> 16) & 255) - ((color >>> 8) & 255));
                        if (spread > 100 && next[i] != restored[i]) changed++;
                    }
                }
                report("VIRGL_ANIMATED=" + changed);
                if (changed < 1500) throw new IOException("No 3D animation after resume");
            }
        }
        String active = command(s, "/bin/sh", "-c", "cat /proc/" + pid + "/comm").trim();
        if (!active.equals("glxgears")) throw new IOException("Lost GL process " + active);
        report("VIRGL_PID_OK=" + pid);
    }

    private static void editorCheckpoint(Context app, LinuxRuntime runtime, boolean save) throws IOException {
        String image = digest(app);
        MachineOptions.Desktop mode = MachineOptions.Desktop.READ_ONLY_USR;
        long begin = micros();
        try (ExecSession s = save ? runtime.openUbuntu(image, false, false, mode) : runtime.restoreUbuntu(image, false, mode)) {
            report("MACHINE_READY_US=" + (micros() - begin) + " ANDROID_PID=" + android.os.Process.myPid());
            if (save) {
                report(command(s, "/bin/sh", "-ec", "cd /mnt/ubuntu; test -x usr/bin/Xvfb; " +
                    "test -x usr/bin/featherpad; test -x usr/bin/mousepad; " +
                    "grep ' /mnt/ubuntu squashfs ro,' /proc/mounts; sha256sum usr/bin/featherpad usr/bin/mousepad"));
            }
            String script;
            try (java.io.InputStream in = app.getAssets().open("editor_checkpoint.py")) {
                byte[] data = new byte[in.available()];
                new java.io.DataInputStream(in).readFully(data);
                script = new String(data, StandardCharsets.UTF_8);
            }
            ExecSession.Result proof = s.execute(180000, new byte[0], "/bin/busybox", "chroot", "/ubuntu",
                "/usr/bin/python3", "-c", script, save ? "save" : "resume");
            report(new String(proof.stdout, StandardCharsets.UTF_8).trim());
            if (proof.exitCode != 0 || proof.timedOut || proof.outputLimited)
                throw new IOException("Editor proof " + proof.exitCode + " " + new String(proof.stderr, StandardCharsets.UTF_8));
            if (save) {
                long now = micros();
                long size = s.saveDesktop();
                report("DESKTOP_BYTES=" + size + " SAVE_US=" + (micros() - now));
            } else report("EDITORS_VALIDATED_US=" + (micros() - begin));
        }
    }

    private static void ubuntu(Context app, LinuxRuntime runtime, String test) throws IOException {
        boolean virgl = !"ubuntu".equals(test) && !"resume".equals(test);
        MachineOptions.Desktop mode = test.equals("parallel") ? MachineOptions.Desktop.PARALLEL :
            (test.equals("glsave") || test.equals("glload") || test.equals("glresume") || test.equals("scanout")) ? MachineOptions.Desktop.SHARED_GPU : MachineOptions.Desktop.SEQUENTIAL;
        String digest = digest(app);
        long start = micros();
        try (ExecSession s = runtime.openUbuntu(digest, virgl, true, mode)) {
            report("UBUNTU_BOOT_US=" + (micros() - start));
            report(command(s, "/bin/sh", "-c", "dmesg | grep -E 'virgl|drm|overlay|squashfs'; ls /dev/dri; cat /run/ubuntu.log"));
            for (int i = 0; i < 24; i++) {
                String ready = command(s, "/bin/sh", "-c", "for n in 1 2 3 4 5; do " +
                    "if pidof xfce4-session >/dev/null && pidof xfwm4 >/dev/null && pidof xfdesktop >/dev/null && pidof xfce4-panel >/dev/null && pidof mousepad >/dev/null; then echo READY; break; fi; sleep 1; done; " +
                    "ps -o comm | grep -E 'Xorg|Xvfb|xfce|xfdesk|mousepad|xfwm'; tail -6 /run/ubuntu.log; if test -f /ubuntu/run/alr/Xorg.log; then grep -E 'glamor|DRI3|Fatal|[(]EE[)]' /ubuntu/run/alr/Xorg.log |tail -10; fi");
                report("DESKTOP_US=" + (micros() - start) + " " + (ready.contains("READY") || i == 23 ? ready : "waiting"));
                if (ready.contains("READY")) break;
                if (i == 23 || ready.contains("Fatal server") || ready.contains("mount:") || ready.contains("error while loading")) throw new IOException("Desktop failed");
            }
            report(command(s, "/bin/sh", "-c", "head -1 /ubuntu/etc/os-release; grep -E 'MemAvailable|SwapFree' /proc/meminfo; ls -l /ubuntu/tmp/.X11-unix/X1"));
            if (test.equals("glsave") || test.equals("glload")) {
                org.andmx.runtime.ResourceSnapshot snapshot = new org.andmx.runtime.ResourceSnapshot(
                    new java.io.File(app.getNoBackupFilesDir(), "virgl.resources"), "gles3-1/" + digest);
                boolean restore = test.equals("glload");
                byte[] input = restore ? snapshot.load() : new byte[0];
                String script;
                try (java.io.InputStream in = app.getAssets().open("virgl_resources.py")) {
                    byte[] data = new byte[in.available()];
                    new java.io.DataInputStream(in).readFully(data);
                    script = new String(data, StandardCharsets.UTF_8);
                }
                long begin = micros();
                ExecSession.Result r = s.execute(90000, input, "/bin/busybox", "chroot", "/ubuntu", "/usr/bin/python3", "-c", script);
                String renderer = new String(r.stderr, StandardCharsets.UTF_8).trim();
                if (r.exitCode != 0 || r.timedOut || r.outputLimited || !renderer.contains("virgl") || r.stdout.length < 4160)
                    throw new IOException("GL resource test failed " + renderer);
                if (restore) {
                    if (!Arrays.equals(input, r.stdout)) throw new IOException("GPU readback differs");
                } else snapshot.save(r.stdout);
                report("VIRGL_RESOURCES=" + test + " PID=" + android.os.Process.myPid() + " BYTES=" + r.stdout.length +
                    " US=" + (micros() - begin) + " FRAME=" + android.util.Base64.encodeToString(r.stdout, r.stdout.length - 32, 32, 2) +
                    " RENDERER=" + renderer);
                return;
            }
            if (test.equals("glresume")) {
                restoreVirgl(s);
                return;
            }
            try (SharedDisplay screen = s.openDisplay()) {
                report("FOCUS=" + screen.focusedTitle());
                int[] data = null;
                int changes = 0;
                int requests = 0;
                for (int trial = 0; trial < 20; trial++) {
                    screen.captureDesktop();
                    data = screen.read();
                    changes = 0;
                    for (int i = 1; i < data.length; i++) if (data[i] != data[i-1]) changes++;
                    report("FRAME=" + trial + " EDGES=" + changes + " PIXEL=" + Integer.toHexString(data[0]));
                    if (changes > 2500) {
                        if (screen.focusedTitle().contains("Mousepad")) break;
                        if (requests < 2 && screen.requestActivation("Mousepad")) report("ACTIVATE=" + ++requests);
                    }
                    android.os.SystemClock.sleep(1500);
                }
                long captured = micros() - start;
                android.graphics.Bitmap image = android.graphics.Bitmap.createBitmap(data, 640, 480, android.graphics.Bitmap.Config.ARGB_8888);
                try (java.io.OutputStream output = app.openFileOutput("desktop.png", 0)) {
                    if (!image.compress(android.graphics.Bitmap.CompressFormat.PNG, 100, output)) throw new IOException("PNG failure");
                } finally {
                    image.recycle();
                }
                if (changes < 500) throw new IOException("Empty desktop");
                String title = screen.focusedTitle();
                report("TITLE=" + title);
                if (!title.contains("Mousepad")) throw new IOException("Mousepad did not receive focus");
                screen.pointer(160, 160, 1, true);
                screen.pointer(160, 160, 1, false);
                screen.key(0x78, true);
                screen.key(0x78, false);
                for (int t = 0; t < 30; t++) {
                    android.os.SystemClock.sleep(100);
                    String after = screen.focusedTitle();
                    if (after.contains("*") && after.contains("Mousepad")) {
                        report("INPUT_OK=" + after);
                        break;
                    }
                    if (t == 29) throw new IOException("Mousepad did not acknowledge input " + after);
                }
                if (test.equals("scanout")) verifyScanout(screen);
                report("DESKTOP_EDGES=" + changes + " CAPTURE_US=" + captured);
            }
            if (test.equals("resume")) {
                String identity = "cat /proc/sys/kernel/random/boot_id && pidof mousepad && pidof xfce4-session";
                String ids = command(s, "/bin/sh", "-c", identity);
                try (SharedDisplay screen = s.openDisplay();
                     org.andmx.runtime.DesktopGpu desktop = screen.openDesktopGpu(null)) {
                    screen.captureDesktop();
                    for (int round = 0; round < 3; round++) {
                        int[] expected = screen.read();
                        if (!Arrays.equals(expected, desktop.readForValidation())) throw new IOException("Initial GPU mismatch");
                        long before = micros();
                        long bytes = desktop.suspendToDisk();
                        report("CHECKPOINT=" + bytes + " SAVE_US=" + (micros() - before));
                        screen.write(new int[expected.length]);
                        before = micros();
                        desktop.resume(null);
                        long ready = micros() - before;
                        int mismatch = UbuntuApps.differences(expected, desktop.readForValidation());
                        if (mismatch != 0) throw new IOException("Restored GPU pixel mismatch " + mismatch);
                        report("GPU_RESTORE_US=" + ready + " GPU_MATCH=" + expected.length);
                        String title = screen.focusedTitle();
                        if (!title.contains("Mousepad") || !title.contains("*")) throw new IOException("Editor lost state " + title);
                        screen.captureDesktop();
                        int[] prior = screen.read();
                        long frame = micros() - before;
                        SharedDisplay.InputBatch batch = new SharedDisplay.InputBatch();
                        batch.pointer(160, 160, 1, true);
                        batch.pointer(160, 160, 1, false);
                        batch.key(0xff0d, true);
                        batch.key(0xff0d, false);
                        for (int i = 0; i < 10; i++) {
                            batch.key('w' - round, true);
                            batch.key('w' - round, false);
                        }
                        screen.input(batch);
                        int changed = 0;
                        long deadline = micros() + 10000000L;
                        while (changed < 100 && micros() < deadline) {
                            android.os.SystemClock.sleep(70);
                            screen.captureDesktop();
                            int[] next = screen.read();
                            changed = 0;
                            for (int y = 100; y < 370; y++) {
                                for (int x = 0; x < 580; x++) {
                                    int offset = y * 640 + x;
                                    if (next[offset] != prior[offset]) changed++;
                                }
                            }
                        }
                        if (!Arrays.equals(screen.read(), desktop.readForValidation())) throw new IOException("Stale GPU after input");
                        if (changed < 100) throw new IOException("No visible response after restore " + changed + " " + screen.focusedTitle());
                        long response = micros() - before;
                        UbuntuApps.save(app, screen.read(), "restored-" + round);
                        report("RESTORE_US=" + ready + " FRAME_US=" + frame + " INTERACTIVE_US=" + response + " CHANGED=" + changed);
                    }
                }
                if (!ids.equals(command(s, "/bin/sh", "-c", identity))) throw new IOException("Guest restarted");
                report("IDENTITY_OK=3");
                Arm64Engine engine = new Arm64Engine(app);
                Process tool = engine.importUbuntu(s, "/usr/bin/tput",
                    "79fc79ca3de31fad09e9cff2023d2c3f642de6517ae5c50ac257e90c3fa58e9a",
                    java.util.Collections.singletonMap("libtinfo.so.6",
                        "1c21b88a0241e5d039861ac01d3f0fbcc72136007e0db55b55901a8d684fc6be")).start("-V");
                try {
                    tool.getOutputStream().close();
                    if (!tool.waitFor(10, java.util.concurrent.TimeUnit.SECONDS)) throw new IOException("Imported tput timeout");
                    String output = new java.io.BufferedReader(new java.io.InputStreamReader(tool.getInputStream())).readLine();
                    String error = new java.io.BufferedReader(new java.io.InputStreamReader(tool.getErrorStream())).readLine();
                    String guest = command(s, "/bin/busybox", "chroot", "/ubuntu", "/usr/bin/tput", "-V");
                    if (tool.exitValue() != 0 || !guest.equals(output) || !guest.startsWith("ncurses"))
                        throw new IOException("Imported tput " + tool.exitValue() + " " + output + " " + error);
                    report("GUEST_IMPORT_OK=" + output);
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    throw new IOException(e);
                } finally {
                    if (tool.isAlive()) tool.destroyForcibly();
                }
            }
            if (test.equals("virgl")) {
                for (boolean hardware : new boolean[]{true, false}) {
                    ExecSession.Result info = s.execute(90000, new byte[0], "/bin/busybox", "chroot", "/ubuntu", "/bin/bash", "-c",
                        "export DISPLAY=:1 LP_NUM_THREADS=2 LIBGL_ALWAYS_SOFTWARE=" + (hardware ? "0" : "1") +
                        "; glxinfo -B && timeout 14 stdbuf -oL glxgears -geometry 320x240");
                    String log = new String(info.stdout, StandardCharsets.UTF_8);
                    report("GLX_EXIT=" + info.exitCode + " " + log + new String(info.stderr, StandardCharsets.UTF_8));
                    if (info.exitCode != 124 || info.timedOut || info.outputLimited ||
                        !log.contains("OpenGL renderer string: " + (hardware ? "virgl" : "llvmpipe")) ||
                        !log.contains("frames in")) throw new IOException("GLX workload failed");
                }
            }
        }
    }

    private static void checkTool(Arm64Engine engine, Arm64Engine.Tool tool, String input, String expected, String... args) throws Exception {
        Process process = engine.start(tool, args);
        try {
            try (java.io.OutputStream stream = process.getOutputStream()) {
                stream.write(input.getBytes(StandardCharsets.UTF_8));
            }
            if (!process.waitFor(8, java.util.concurrent.TimeUnit.SECONDS)) throw new IOException("ARM64 timeout");
            byte[] buffer = new byte[2048];
            int n = (process.exitValue() == 0 ? process.getInputStream() : process.getErrorStream()).read(buffer);
            String result = new String(buffer, 0, Math.max(0, n), StandardCharsets.UTF_8).trim();
            if (process.exitValue() != 0 || !expected.equals(result)) throw new IOException(tool + " exit=" + process.exitValue() + " size=" + n + " output=" + result);
            report("ARM64_TOOL=" + tool + " EXIT=0");
        } finally {
            if (process.isAlive()) process.destroyForcibly();
        }
    }

    static void run(Context app, String test) {
        try {
            if ("installed".equals(test)) {
                Arm64Engine engine = new Arm64Engine(app);
                if (engine.programs().contains("paste")) throw new IOException("Expected an external paste executable");
                try {
                    engine.installUbuntu("paste", new java.io.ByteArrayInputStream(new byte[]{1}),
                        "05af4359d9dce1f76b9113a01584e300b0588091393ac386969060f9c9e5fa18");
                    throw new IOException("Corrupt program accepted");
                } catch (IOException expected) {
                    if (!"Ubuntu ELF digest mismatch".equals(expected.getMessage())) throw expected;
                    report("IMPORT_DIGEST_REJECTED");
                }
                try (java.io.InputStream stream = new java.io.FileInputStream(new java.io.File(app.getFilesDir(), "import/paste"))) {
                    Process proc = engine.installUbuntu("paste", stream, "05af4359d9dce1f76b9113a01584e300b0588091393ac386969060f9c9e5fa18").start("-sd,");
                    proc.getOutputStream().write("one\ntwo\n".getBytes(StandardCharsets.UTF_8));
                    proc.getOutputStream().close();
                    if (!proc.waitFor(5, java.util.concurrent.TimeUnit.SECONDS)) {
                        proc.destroyForcibly();
                        throw new IOException("Timeout");
                    }
                    String line = new java.io.BufferedReader(new java.io.InputStreamReader(proc.getInputStream())).readLine();
                    String err = new java.io.BufferedReader(new java.io.InputStreamReader(proc.getErrorStream())).readLine();
                    if (!"one,two".equals(line) || proc.exitValue() != 0) throw new IOException("import failed " + line + " " + proc.exitValue() + " " + err);
                    report("IMPORTED=" + line);
                }
            }
            if ("arm64".equals(test)) {
                Arm64Engine engine = new Arm64Engine(app);
                checkTool(engine, Arm64Engine.Tool.JQ, "", "49995000", "-n", "[range(0;10000)] | add");
                checkTool(engine, Arm64Engine.Tool.JQ, "\"a1\"\n", "true", "test(\"[0-9]\")");
                checkTool(engine, Arm64Engine.Tool.ICONV, "Linux 你好", "Linux 你好", "-f", "UTF-8", "-t", "UTF-8");
                try {
                    engine.start("../bin/false");
                    throw new IOException("Rejected program was accepted");
                } catch (IllegalArgumentException expected) {
                    report("ARM64_UNKNOWN_REJECTED");
                }
                for (String program : new String[]{"cat","wc","sort","uniq","tr","grep","sed","cut","base64","gzip","head","seq","mawk"}) {
                    if (!engine.programs().contains(program)) continue;
                    Process process = engine.start(program, program.equals("mawk") ? "-Wversion" : "--version");
                    process.getOutputStream().close();
                    try {
                        if (!process.waitFor(5, java.util.concurrent.TimeUnit.SECONDS)) throw new IOException("ELF timeout " + program);
                        byte[] line = new byte[256];
                        int n = process.getInputStream().read(line);
                        int m = process.getErrorStream().read(line, Math.max(n, 0), line.length - Math.max(n, 0));
                        report("ELF=" + program + " EXIT=" + process.exitValue() + " " +
                            new String(line, 0, Math.max(n, 0) + Math.max(m, 0), StandardCharsets.UTF_8).split("\n")[0]);
                        if (process.exitValue() != 0 || n <= 0) throw new IOException("ELF version failed " + program);
                    } finally {
                        if (process.isAlive()) process.destroyForcibly();
                    }
                }
                report("LAB_OK=" + test);
                return;
            }
            LinuxRuntime runtime = new LinuxRuntime(app);
            runtime.prepare(RuntimeLab::report);
            if (test.equals("editors-policy")) {
                try (ExecSession ignored = runtime.restoreUbuntu(digest(app), false, MachineOptions.Desktop.PACKAGES)) {
                    throw new IOException("Restored a read-only desktop without its policy");
                } catch (IOException failure) {
                    if (!"Desktop checkpoint authentication failed".equals(failure.getMessage())) throw failure;
                    report("WRONG_PROFILE_REJECTED");
                }
            }
            if (test.equals("editors-save") || test.equals("editors-resume")) editorCheckpoint(app, runtime, test.equals("editors-save"));
            if ("filesystem".equals(test)) UbuntuApps.filesystem(app);
            if ("gui".equals(test)) UbuntuApps.test(app, runtime);
            if (Arrays.asList("ubuntu", "virgl", "cold", "parallel", "resume", "glresume", "glsave", "glload", "scanout").contains(test)) ubuntu(app, runtime, test);
            if (test.equals("translation")) translation(runtime);
            if (test.equals("checkpoint")) {
                report("ANDROID_AVF_PERMISSION=" + app.checkSelfPermission("android.permission.MANAGE_VIRTUAL_MACHINE"));
                try (ExecSession hw = runtime.openOfflineSession(new MachineOptions(MachineOptions.Cpu.KVM,
                        MachineOptions.Storage.WRITETHROUGH, false))) {
                    if (!hw.kvmEnabled()) throw new IOException("Accelerator mismatch");
                    report("KVM_GUEST=" + command(hw, "/bin/uname", "-r"));
                } catch (IOException error) {
                    report("ANDROID_KVM=" + error + " " + error.getCause());
                }
                long before = micros();
                try (ExecSession s = runtime.openOfflineSession(new MachineOptions(MachineOptions.Cpu.TCG_SINGLE,
                        MachineOptions.Storage.WRITEBACK, false))) {
                    report("BOOT_US=" + (micros() - before));
                    report("ENGINE_KVM=" + s.engineSupportsKvm() + " ACTIVE=" + s.kvmEnabled());
                    String id = command(s, "/bin/cat", "/proc/sys/kernel/random/boot_id");
                    if (id.isEmpty()) throw new IOException("Missing boot ID");
                    command(s, "/bin/sh", "-ec", "mkdir -p /run/checkpoint; mount -t tmpfs tmpfs /run/checkpoint; echo 789 >/run/checkpoint/only-in-ram");
                    long resume;
                    try (ExecSession.LineFilter worker = s.openLineFilter(5000, "/bin/sh", "-c",
                            "n=0; while read line; do n=$((n+1)); echo $$-$n; done")) {
                        String first = worker.request("warmup");
                        if (!first.endsWith("-1")) throw new IOException("Invalid worker");
                        before = micros();
                        long bytes = s.suspendToDisk();
                        report("CHECKPOINT_BYTES=" + bytes + " SAVE_US=" + (micros() - before));
                        before = micros();
                        s.resume();
                        String next = worker.request("continue");
                        resume = micros() - before;
                        if (!next.equals(first.substring(0, first.length()-1) + "2")) throw new IOException("Lost process state");
                        report("SAME_PID_AND_COUNTER");
                        s.pause();
                        long wake = micros();
                        s.resume();
                        if (!worker.request("wake").equals(first.substring(0, first.length()-1) + "3")) throw new IOException("Lost paused worker");
                        report("RAM_WAKE_US=" + (micros() - wake));
                    }
                    if (!id.equals(command(s, "/bin/cat", "/proc/sys/kernel/random/boot_id")) ||
                        !"789".equals(command(s, "/bin/cat", "/run/checkpoint/only-in-ram"))) throw new IOException("Lost guest state");
                    report("RESUME_US=" + resume + " SAME_BOOT_AND_TMPFS");
                }
            }
            if (test.equals("profiles")) {
                for (int profile : new int[]{0, 1, 2, 3, 3, 2, 1, 0}) {
                    MachineOptions config = new MachineOptions(profile == 0 || profile == 3 ? MachineOptions.Cpu.TCG : MachineOptions.Cpu.TCG_SINGLE,
                        profile == 3 ? MachineOptions.Storage.RAM_SCRATCH : profile == 2 ? MachineOptions.Storage.WRITEBACK : MachineOptions.Storage.WRITETHROUGH, false);
                    long boot = micros();
                    try (ExecSession s = runtime.openOfflineSession(config)) {
                        long startup = micros() - boot;
                        String opts = command(s, "/bin/sh", "-c", "awk '$2==\"/\" {print $4}' /proc/mounts");
                        if (opts.isEmpty() || (profile == 2) != opts.contains("noatime")) throw new IOException("Bad mount " + opts);
                        if (profile == 3) command(s, "/bin/sh", "-ec", "test \"$TMPDIR\" = /run/alr-scratch; grep -q /run/alr-scratch /proc/mounts");
                        long[][] samples = new long[3][5];
                        for (int i = -1; i < 5; i++) {
                            for (int k = 0; k < 3; k++) {
                                long start = micros();
                                String value;
                                if (k == 0) value = command(s, "/usr/bin/jq", "-n", "[range(0;10000)] | add");
                                else if (k == 1) value = command(s, "/bin/sh", "-ec",
                                    "p=$(mktemp); dd if=/bin/busybox of=$p bs=64k count=8 2>/dev/null; sync; wc -c <$p; rm $p");
                                else value = command(s, "/bin/sh", "-ec",
                                    "d=$(mktemp -d); i=0; while [ $i -lt 200 ]; do echo $i >$d/$i; i=$((i+1)); done; sync; cat $d/199; rm -r $d");
                                long elapsed = micros() - start;
                                if (!value.equals(new String[]{"49995000","524288","199"}[k])) throw new IOException("Bad result " + value);
                                if (i >= 0) samples[k][i] = elapsed;
                            }
                        }
                        report("JIT_" + profile + "=" + stats(s));
                        report("PROFILE=" + profile + " BOOT_US=" + startup + " SAMPLES_US=" + Arrays.deepToString(samples));
                    }
                }
            }
            if (test.equals("graphics")) {
                try (ExecSession s = runtime.openOfflineSession(new MachineOptions(MachineOptions.Cpu.TCG_SINGLE,
                        MachineOptions.Storage.WRITETHROUGH, true))) {
                    report("DRM=" + command(s, "/bin/sh", "-ec", "test -c /dev/dri/card0; cat /sys/class/graphics/fb0/virtual_size /sys/class/graphics/fb0/bits_per_pixel; dmesg | grep 'drm.*features'"));
                    try (SharedDisplay screen = s.openDisplay()) {
                        screen.pattern();
                        int[] source = screen.read();
                        for (int i = 0; i < source.length; i++) {
                            if (source[i] != (0xff000000 | (i * 7919 & 0xffffff))) throw new IOException("Bad shared pixel " + i);
                        }
                        long[][] times = new long[2][7];
                        for (int n = -1; n < 7; n++) {
                            int[] reference = null;
                            for (int k = 0; k < 2; k++) {
                                int kind = (n + k) & 1;
                                screen.write(source);
                                long start = micros();
                                screen.grayscale(kind == 1);
                                if (n >= 0) times[kind][n] = micros() - start;
                                int[] out = screen.read();
                                if (reference != null && !Arrays.equals(reference, out)) throw new IOException("Different grayscale");
                                reference = out;
                            }
                        }
                        for (long[] sample : times) Arrays.sort(sample);
                        report("GRAY_GUEST_US=" + Arrays.toString(times[0]) + " GRAY_HOST_US=" + Arrays.toString(times[1]));
                        screen.write(source);
                        screen.present();
                        screen.write(new int[source.length]);
                        screen.capture();
                        int[] copy = screen.read();
                        for (int i = 0; i < source.length; i++) {
                            if (((source[i] ^ copy[i]) & 0xffffff) != 0) throw new IOException("fb readback " + i);
                        }
                        try (android.media.ImageReader reader = android.media.ImageReader.newInstance(
                                SharedDisplay.WIDTH, SharedDisplay.HEIGHT, android.graphics.PixelFormat.RGBA_8888, 2)) {
                            screen.renderTo(reader.getSurface());
                            android.media.Image frame = null;
                            for (int attempt = 0; attempt < 100 && frame == null; attempt++) {
                                frame = reader.acquireNextImage();
                                if (frame == null) android.os.SystemClock.sleep(10);
                            }
                            if (frame == null) throw new IOException("Missing Android frame");
                            try (android.media.Image image = frame) {
                                android.media.Image.Plane plane = image.getPlanes()[0];
                                java.nio.ByteBuffer rgba = plane.getBuffer();
                                for (int i = 0; i < source.length; i++) {
                                    int offset = (i / SharedDisplay.WIDTH) * plane.getRowStride() + (i % SharedDisplay.WIDTH) * plane.getPixelStride();
                                    int pixel = (rgba.get(offset) & 255) << 16 | (rgba.get(offset+1) & 255) << 8 |
                                        (rgba.get(offset+2) & 255) | rgba.get(offset+3) << 24;
                                    if (pixel != source[i]) throw new IOException("Android pixel mismatch " + i);
                                }
                                report("SURFACE_RGBA_MATCH=" + source.length);
                            }
                        }
                        android.graphics.Bitmap hw = screen.hardwareBitmap();
                        if (hw == null || hw.getConfig() != android.graphics.Bitmap.Config.HARDWARE) throw new IOException("Hardware bitmap unavailable");
                        hw.recycle();
                        report("FRAME_RGB_MATCH=" + source.length);
                    }
                }
            }
            if (test.equals("portable")) {
                byte[] input = new byte[65537];
                new java.util.Random(71).nextBytes(input);
                input[4095] = 10;
                input[4096] = 10;
                input[65536] = 0;
                int count = 0;
                for (byte b : input) if (b == 10) count++;
                byte[] expected = (count + "\n").getBytes(StandardCharsets.US_ASCII);
                if (!Arrays.equals(PortableTools.countLines(new byte[0]), new byte[]{48,10})) throw new IOException("Empty WASI result");
                try (ExecSession s = runtime.openSession(false)) {
                    long[][] elapsed = new long[2][9];
                    for (int i = -1; i < 9; i++) {
                        for (int j = 0; j < 2; j++) {
                            int index = (j + i) & 1;
                            long start = micros();
                            byte[] output;
                            if (index == 0) {
                                ExecSession.Result result = s.execute(5000, input, "/usr/bin/wc", "-l");
                                if (result.exitCode != 0) throw new IOException("Guest wc failed");
                                output = result.stdout;
                            } else output = PortableTools.countLines(input);
                            if (i >= 0) elapsed[index][i] = micros() - start;
                            if (!Arrays.equals(expected, output)) throw new IOException("wc mismatch on " + index);
                        }
                    }
                    report("WC_LINES=" + count + " ALPINE_WASI_US=" + Arrays.deepToString(elapsed));
                }
            }
            report("LAB_OK=" + test);
        } catch (Exception e) {
            Log.e("LinuxRuntimeDemo", "LAB_FAILED=" + test, e);
        }
    }
}
