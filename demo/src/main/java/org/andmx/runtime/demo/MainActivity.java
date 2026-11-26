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
        if (BuildConfig.NATIVE_PROBE && "policy".equals(smoke)) {
            new Thread(this::probePolicy, "ELF policy probe").start();
        } else if (BuildConfig.DEBUG && ("install".equals(smoke) || "persist".equals(smoke)
            || "first-stop".equals(smoke))) {
            start("install".equals(smoke), smoke);
        }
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
