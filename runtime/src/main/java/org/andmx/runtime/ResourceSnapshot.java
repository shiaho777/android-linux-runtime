package org.andmx.runtime;

import android.util.AtomicFile;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.security.MessageDigest;

public final class ResourceSnapshot {
    private static final int VERSION = 0x414c5201;
    private static final int LIMIT = 16 * 1024 * 1024;
    private final AtomicFile file;
    private final String identity;

    public ResourceSnapshot(File target, String identity) {
        if (identity.isEmpty() || identity.length() > 512) throw new IllegalArgumentException("Invalid resource identity");
        this.identity = identity;
        file = new AtomicFile(target);
    }

    public synchronized void save(byte[] resources) throws IOException {
        if (resources.length == 0 || resources.length > LIMIT) throw new IOException("Invalid payload size");
        FileOutputStream stream = file.startWrite();
        try {
            DataOutputStream out = new DataOutputStream(stream);
            out.writeInt(VERSION);
            out.writeUTF(identity);
            out.writeInt(resources.length);
            out.write(UbuntuProgram.hash().digest(resources));
            out.write(resources);
            out.flush();
            file.finishWrite(stream);
        } catch (IOException | RuntimeException e) {
            file.failWrite(stream);
            throw e;
        }
    }

    public synchronized byte[] load() throws IOException {
        try (DataInputStream in = new DataInputStream(file.openRead())) {
            if (in.readInt() != VERSION || !identity.equals(in.readUTF())) throw new IOException("Wrong resource snapshot");
            int length = in.readInt();
            if (length < 1 || length > LIMIT) throw new IOException("Invalid payload size");
            byte[] expected = new byte[32];
            in.readFully(expected);
            byte[] data = new byte[length];
            in.readFully(data);
            if (in.read() != -1 || !MessageDigest.isEqual(expected, UbuntuProgram.hash().digest(data)))
                throw new IOException("Corrupt resource snapshot");
            return data;
        }
    }
}
