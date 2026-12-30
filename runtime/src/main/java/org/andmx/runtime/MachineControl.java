package org.andmx.runtime;

import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.SystemClock;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.Closeable;
import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Collections;

final class MachineControl implements Closeable {
    private final LocalSocket socket = new LocalSocket();
    private final BufferedReader reader;
    private final OutputStream writer;

    MachineControl(File directory, Process process) throws IOException {
        File path = new File(directory, "alr.qmp");
        long until = SystemClock.elapsedRealtime() + 5000;
        while (!path.exists() && process.isAlive() && SystemClock.elapsedRealtime() < until) {
            SystemClock.sleep(10);
        }
        try {
            socket.connect(new LocalSocketAddress(path.getAbsolutePath(), LocalSocketAddress.Namespace.FILESYSTEM));
            socket.setSoTimeout(5000);
            reader = new BufferedReader(new InputStreamReader(socket.getInputStream(), StandardCharsets.UTF_8));
            writer = socket.getOutputStream();
            if (!receive().has("QMP")) throw new IOException("Invalid QMP greeting");
            command("qmp_capabilities");
        } catch (IOException failure) {
            socket.close();
            throw failure;
        }
    }

    private JSONObject receive() throws IOException {
        String line = reader.readLine();
        if (line == null) throw new IOException("QMP connection closed");
        try {
            return new JSONObject(line);
        } catch (JSONException error) {
            throw new IOException("Malformed QMP response", error);
        }
    }

    JSONObject command(String operation) throws IOException {
        return command(operation, null, null);
    }

    JSONObject command(String operation, String key, String value) throws IOException {
        Object reply = request(operation, key, value);
        if (!(reply instanceof JSONObject)) throw new IOException("Unexpected reply for " + operation);
        return (JSONObject) reply;
    }

    String jit() throws IOException {
        Object reply = request("human-monitor-command", "command-line", "info jit");
        if (!(reply instanceof String) || !((String)reply).contains("Translation buffer"))
            throw new IOException("No TCG statistics " + reply);
        return (String)reply;
    }

    private Object request(String operation, String key, String value) throws IOException {
        try {
            JSONObject message = new JSONObject().put("execute", operation);
            if (key != null) message.put("arguments", new JSONObject(Collections.singletonMap(key, value)));
            writer.write((message + "\r\n").getBytes(StandardCharsets.UTF_8));
            writer.flush();
            for (int n = 0; n < 64; n++) {
                JSONObject event = receive();
                if (event.has("error")) throw new IOException(operation + " failed " + event.get("error"));
                if (event.has("return")) return event.get("return");
            }
            throw new IOException("Missing QMP response to " + operation);
        } catch (JSONException error) {
            throw new IOException("Invalid QMP reply for " + operation, error);
        }
    }

    void save() throws IOException {
        command("stop");
        command("migrate", "uri", "file:alr.state");
        long until = SystemClock.elapsedRealtime() + 30000;
        while (SystemClock.elapsedRealtime() < until) {
            JSONObject migration = command("query-migrate");
            String status = migration.optString("status");
            if ("completed".equals(status)) {
                command("quit");
                return;
            }
            if ("failed".equals(status) || "cancelled".equals(status)) throw new IOException(migration.toString());
            SystemClock.sleep(10);
        }
        throw new IOException("Snapshot timed out");
    }

    void waitForRestore() throws IOException {
        long until = SystemClock.elapsedRealtime() + 30000;
        while (SystemClock.elapsedRealtime() < until) {
            String status = command("query-status").optString("status");
            if ("paused".equals(status)) {
                command("cont");
                return;
            }
            if ("running".equals(status)) return;
            SystemClock.sleep(10);
        }
        throw new IOException("Restore timed out");
    }

    @Override public void close() throws IOException {
        socket.close();
    }
}
