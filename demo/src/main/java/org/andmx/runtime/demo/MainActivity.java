package org.andmx.runtime.demo;

import android.app.Activity;
import android.os.Bundle;
import android.text.InputType;
import android.util.Log;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import org.andmx.runtime.LinuxRuntime;
import org.andmx.runtime.ExecSession;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;

public final class MainActivity extends Activity {
    private static final String TAG = "LinuxRuntimeDemo";
    private static final String JQ = "printf '%s\\n' '{\"n\":42}' | /usr/bin/jq -r .n";
    private static final String INSTALL = "test ! -e /usr/bin/jq && apk add --no-cache jq";
    private static final String OFFLINE = "test ! -e /sys/class/net/eth0";
    private volatile LinuxRuntime.Console console;
    private volatile boolean destroyed;
    private TextView transcript;
    private ScrollView scroll;
    private EditText command;
    private Button onlineButton;
    private Button offlineButton;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        String desktop = getIntent().getStringExtra("smoke");
        boolean gpu = "app-xeyes".equals(desktop) || "app-ico".equals(desktop) || "app-xcalc".equals(desktop) ||
            "desktop-front".equals(desktop) || "desktop-gpu".equals(desktop) || "desktop-direct".equals(desktop) || "desktop-resume".equals(desktop);
        if (BuildConfig.DEBUG && (gpu || "desktop".equals(getIntent().getStringExtra("smoke")))) {
            android.widget.FrameLayout layout = new android.widget.FrameLayout(this);
            layout.addView(new UbuntuView(this, desktop), new android.widget.FrameLayout.LayoutParams(-2, -2, android.view.Gravity.CENTER));
            setContentView(layout);
            return;
        }
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        onlineButton = new Button(this);
        onlineButton.setText("Start Alpine with network");
        onlineButton.setOnClickListener(view -> start(true, null));
        layout.addView(onlineButton);
        offlineButton = new Button(this);
        offlineButton.setText("Start Alpine offline");
        offlineButton.setOnClickListener(view -> start(false, null));
        layout.addView(offlineButton);
        transcript = new TextView(this);
        transcript.setTextIsSelectable(true);
        scroll = new ScrollView(this);
        scroll.addView(transcript);
        layout.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));
        command = new EditText(this);
        command.setSingleLine(true);
        command.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        command.setHint("Shell command");
        layout.addView(command);
        Button send = new Button(this);
        send.setText("Send");
        send.setOnClickListener(view -> {
            String input = command.getText().toString();
            command.setText("");
            new Thread(() -> {
                LinuxRuntime.Console active = console;
                if (active == null) return;
                try {
                    write(active, input + "\n");
                } catch (IOException failure) {
                    append(failure.toString());
                }
            }, "Alpine input").start();
        });
        layout.addView(send);
        setContentView(layout);

        String smoke = getIntent().getStringExtra("smoke");
        if (BuildConfig.DEBUG && ("editors-policy".equals(smoke) || "editors-save".equals(smoke) || "editors-resume".equals(smoke) || "filesystem".equals(smoke) || "gui".equals(smoke) || "installed".equals(smoke) || "resume".equals(smoke) || "cold".equals(smoke) || "parallel".equals(smoke) || "glsave".equals(smoke) || "glload".equals(smoke) || "glresume".equals(smoke) || "scanout".equals(smoke) || "ubuntu".equals(smoke) || "virgl".equals(smoke) || "arm64".equals(smoke) || "translation".equals(smoke) || "portable".equals(smoke) || "checkpoint".equals(smoke) || "graphics".equals(smoke) || "profiles".equals(smoke))) {
            onlineButton.setEnabled(false);
            offlineButton.setEnabled(false);
            new Thread(() -> RuntimeLab.run(getApplicationContext(), smoke), "Runtime experiments").start();
        } else if (BuildConfig.DEBUG && ("exec".equals(smoke) || "packages".equals(smoke))) {
            onlineButton.setEnabled(false);
            offlineButton.setEnabled(false);
            new Thread(() -> verifyExec(smoke), "Alpine execution test").start();
        } else if (BuildConfig.NATIVE_PROBE && "policy".equals(smoke)) {
            new Thread(this::probePolicy, "ELF policy probe").start();
        } else if (BuildConfig.DEBUG && ("install".equals(smoke) || "persist".equals(smoke)
            || "first-stop".equals(smoke))) {
            start("install".equals(smoke), smoke);
        }
    }

    private void verifyExec(String mode) {
        LinuxRuntime runtime = new LinuxRuntime(this);
        try {
            runtime.prepare(this::append);
            long start = System.nanoTime();
            try (ExecSession session = runtime.openSession(false)) {
                append("EXEC_BOOT_US=" + (System.nanoTime() - start) / 1000);
                byte[] empty = new byte[0];
                checked(session, empty, "/bin/sh", "-c", "test ! -e /sys/class/net/eth0");
                checked(session, empty, "/bin/sh", "-ec", "d=$(mktemp -d); mount -t tmpfs -o size=1m tmpfs $d; "
                    + "echo 42 >$d/value; test $(cat $d/value) = 42; umount $d; test ! -e $d/value; rmdir $d");
                append("GUEST_TMPFS_OK");
                if ("packages".equals(mode)) {
                    checked(session, empty, "/bin/sh", "-c", "test ! -e /usr/bin/jq");
                    for (String name : new String[]{"oniguruma", "jq"}) {
                        byte[] pkg = Files.readAllBytes(new File(getCacheDir(), name + ".apk").toPath());
                        checked(session, pkg, "/bin/sh", "-c", "cat >/tmp/" + name + ".apk");
                    }
                    checked(session, empty, "/sbin/apk", "add", "--no-network", "/tmp/oniguruma.apk", "/tmp/jq.apk");
                    checked(session, empty, "/bin/rm", "/tmp/oniguruma.apk", "/tmp/jq.apk");
                    append("EXEC_INSTALLED");
                }
                checked(session, empty, "/sbin/apk", "info", "-W", "/usr/bin/jq");
                byte[] json = "{\"n\":42}".getBytes(StandardCharsets.UTF_8);
                String[] jq = {"/usr/bin/jq", "--unbuffered", "-c", ".n"};
                byte[] expected = "42\n".getBytes(StandardCharsets.UTF_8);
                byte[] binary = new byte[1024 * 1024];
                new java.util.Random(239).nextBytes(binary);
                String literal = "中文 $HOME * '\n; exit 19";
                if (!java.util.Arrays.equals(literal.getBytes(StandardCharsets.UTF_8),
                        checked(session, empty, "/bin/busybox", "printf", "%s", literal, ""))) throw new IOException("argv changed");
                ExecSession.Result failed = session.execute(5000, empty, "/bin/sh", "-c", "echo out; echo err >&2; exit 23");
                if (failed.exitCode != 23 || !new String(failed.stdout, StandardCharsets.UTF_8).equals("out\n")
                        || !new String(failed.stderr, StandardCharsets.UTF_8).equals("err\n")) throw new IOException("Exit status or streams");
                if (!session.execute(100, empty, "/bin/sleep", "5").timedOut) throw new IOException("Missing timeout");
                if (!session.execute(5000, empty, "/bin/sh", "-c", "yes").outputLimited) throw new IOException("Missing output cap");
                if (session.execute(5000, empty, "/missing").exitCode != 127) throw new IOException("Missing command");
                long[] latency = new long[32];
                try (ExecSession.LineFilter filter = session.openLineFilter(3000, jq)) {
                    for (int i = 0; i < 32; i++) {
                        start = System.nanoTime();
                        if (!Integer.toString(i).equals(filter.request("{\"n\":" + i + "}"))) throw new IOException("Filter result");
                        latency[i] = (System.nanoTime() - start) / 1000;
                    }
                }
                append("FILTER_FIRST_US=" + latency[0]);
                java.util.Arrays.sort(latency, 1, latency.length);
                append("FILTER_MEDIAN_US=" + latency[16]);
                boolean timedOut = false;
                try (ExecSession.LineFilter filter = session.openLineFilter(100, "/bin/sleep", "4")) {
                    filter.request("timeout");
                } catch (java.net.SocketTimeoutException e) {
                    timedOut = true;
                }
                if (!timedOut) throw new IOException("Worker did not time out");
                append("EXEC_BOUNDARIES_OK");
                try {
                    runtime.openConsole(false).close();
                    throw new AssertionError("Disk guard lost");
                } catch (IOException locked) {
                    if (!locked.getMessage().contains("active Alpine session")) throw locked;
                }
                for (int n = 0; n < 3; n++) {
                    start = System.nanoTime();
                    if (!java.util.Arrays.equals(binary, checked(session, binary, "/bin/cat"))) throw new IOException("Data mismatch");
                    append("EXEC_1M_ROUNDTRIP_US=" + (System.nanoTime() - start) / 1000);
                }
                for (int n = 0; n < 21; n++) {
                    start = System.nanoTime();
                    if (!java.util.Arrays.equals(expected, checked(session, json, jq))) throw new IOException("jq mismatch");
                    append("EXEC_JQ_US=" + (System.nanoTime() - start) / 1000);
                }
            }
            append("EXEC_OK=42");
        } catch (IOException | RuntimeException failure) {
            Log.e(TAG, "EXEC_FAILED", failure);
        }
    }

    private byte[] checked(ExecSession session, byte[] data, String... argv) throws IOException {
        ExecSession.Result result = session.execute(30000, data, argv);
        if (result.exitCode != 0 || result.timedOut || result.outputLimited) {
            throw new IOException(argv[0] + " status " + result.exitCode + " " + new String(result.stderr, StandardCharsets.UTF_8));
        }
        return result.stdout;
    }

    private void probePolicy() {
        append("TARGET_SDK=" + getApplicationInfo().targetSdkVersion);
        File directory = new File(getCacheDir(), "elf-probe");
        File dynamic = new File(directory, "alpine-busybox");
        File staticBox = new File(directory, "alpine-busybox-static");
        File interpreter = new File(directory, "alpine-musl");
        try {
            Files.createDirectories(directory.toPath());
            for (File fixture : new File[] {dynamic, staticBox, interpreter}) {
                try (InputStream input = getAssets().open(fixture.getName())) {
                    Files.copy(input, fixture.toPath(), StandardCopyOption.REPLACE_EXISTING);
                }
            }
            if (!dynamic.setExecutable(true, true)) throw new IOException("Cannot set executable mode");
            int policy = launchProbe("liblinux_exec_probe.so", dynamic.getAbsolutePath());
            append("POLICY_PROBE_EXIT=" + policy);
            String elfStarter = new File(getApplicationInfo().nativeLibraryDir, "liblinux_elf_start.so").getAbsolutePath();
            int staticStatus = launchProbe("liblinux_exec_probe.so", "--trace", elfStarter, staticBox.getAbsolutePath(), "-",
                "busybox", "echo", "NATIVE_STATIC_BUSYBOX_OK");
            append("NATIVE_STATIC_EXIT=" + staticStatus);
            int dynamicStatus = launchProbe("liblinux_exec_probe.so", "--trace", elfStarter, dynamic.getAbsolutePath(),
                interpreter.getAbsolutePath(), "busybox", "echo", "NATIVE_DYNAMIC_BUSYBOX_OK");
            append("NATIVE_DYNAMIC_EXIT=" + dynamicStatus);
        } catch (IOException | InterruptedException failure) {
            append(failure.toString());
        } finally {
            for (File fixture : new File[] {dynamic, staticBox, interpreter}) {
                if (fixture.exists() && !fixture.delete()) Log.w(TAG, "Could not remove the probe fixture");
            }
        }
    }

    private int launchProbe(String library, String... arguments) throws IOException, InterruptedException {
        String executable = new File(getApplicationInfo().nativeLibraryDir, library).getAbsolutePath();
        String[] command = new String[arguments.length + 1];
        command[0] = executable;
        System.arraycopy(arguments, 0, command, 1, arguments.length);
        Process process = new ProcessBuilder(command).redirectErrorStream(true).start();
        try (BufferedReader input = new BufferedReader(new InputStreamReader(process.getInputStream(), StandardCharsets.UTF_8))) {
            String line;
            while ((line = input.readLine()) != null) append(line);
        }
        return process.waitFor();
    }

    private void start(boolean network, String smoke) {
        onlineButton.setEnabled(false);
        offlineButton.setEnabled(false);
        new Thread(() -> {
            LinuxRuntime runtime = new LinuxRuntime(this);
            try {
                runtime.prepare(this::append);
                if (destroyed) return;
                try (LinuxRuntime.Console active = runtime.openConsole(network)) {
                    console = active;
                    if (destroyed) return;
                    InputStreamReader input = new InputStreamReader(active.input(), StandardCharsets.UTF_8);
                    if (smoke == null) {
                        char[] buffer = new char[2048];
                        int count;
                        while ((count = input.read(buffer)) != -1) {
                            String output = new String(buffer, 0, count);
                            runOnUiThread(() -> render(output));
                        }
                    } else {
                        BufferedReader lines = new BufferedReader(input);
                        String line;
                        while ((line = lines.readLine()) != null) {
                            append(line);
                            if (line.equals("ALPINE_RUNTIME_READY")) {
                                if ("first-stop".equals(smoke)) {
                                    active.stop();
                                    append("ALPINE_FIRST_STOP_REQUESTED");
                                    break;
                                }
                                String check = network ? INSTALL : OFFLINE;
                                write(active, "if " + check + " && apk info -W /usr/bin/jq && "
                                    + "test \"$(" + JQ + ")\" = 42; then printf 'ALPINE_JQ_OK='; "
                                    + JQ + "; else echo ALPINE_JQ_FAILED; fi; sync; exit\n");
                            }
                        }
                    }
                    append("Alpine exited with status " + active.waitFor());
                }
            } catch (IOException | InterruptedException failure) {
                append(failure.toString());
            } finally {
                console = null;
                runOnUiThread(() -> {
                    onlineButton.setEnabled(true);
                    offlineButton.setEnabled(true);
                });
            }
        }, "Alpine console").start();
    }

    private static void write(LinuxRuntime.Console active, String text) throws IOException {
        active.output().write(text.getBytes(StandardCharsets.UTF_8));
        active.output().flush();
    }

    private void append(String line) {
        Log.i(TAG, line);
        runOnUiThread(() -> render(line + "\n"));
    }

    private void render(String output) {
        transcript.append(output);
        if (transcript.length() > 32_768) transcript.setText(transcript.getText().subSequence(transcript.length() - 24_576, transcript.length()));
        scroll.post(() -> scroll.fullScroll(ScrollView.FOCUS_DOWN));
    }

    @Override
    protected void onDestroy() {
        destroyed = true;
        LinuxRuntime.Console active = console;
        if (active != null) new Thread(() -> {
            try {
                active.close();
            } catch (IOException failure) {
                Log.w(TAG, "Closing Alpine", failure);
            }
        }, "Alpine shutdown").start();
        super.onDestroy();
    }
}
