package org.andmx.runtime;

import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.StandardCopyOption;
import java.util.HashMap;
import java.util.Map;

final class SealedLibraries {
    private static final long LIMIT = 192L << 20;
    private static final long HEADROOM = 64L << 20;

    static File directory(File parent) throws IOException {
        File folder = new File(parent.getCanonicalFile(), "elf-verity-v1");
        if (!folder.equals(folder.getCanonicalFile())) throw new IOException("Redirected verity store");
        return folder;
    }

    static File object(File folder, String hash) throws IOException {
        if (!UbuntuProgram.DIGEST.matcher(hash).matches()) throw new IOException("Invalid library digest");
        return new File(folder, hash);
    }

    private static boolean probe(File directory) throws IOException, ErrnoException {
        if (FileIntegrity.unavailable()) return false;
        Files.createDirectories(directory.toPath());
        File file = File.createTempFile("probe", ".tmp", directory);
        try {
            try (FileOutputStream output = new FileOutputStream(file)) {
                output.write(1);
            }
            return FileIntegrity.sealTemporary(file);
        } finally {
            Files.deleteIfExists(file.toPath());
        }
    }

    private static String verified(File file, String digest) throws IOException {
        try (ParcelFileDescriptor input = FileIntegrity.open(file)) {
            String measurement = FileIntegrity.measurement(input);
            if (measurement == null) throw new IOException("Unprotected library object");
            long size = input.getStatSize();
            if (size <= 0 || size > LIMIT || !FileIntegrity.matches(input, size, digest, null))
                throw new IOException("Invalid sealed library content");
            return measurement;
        }
    }

    private static String install(File target, ParcelFileDescriptor source, String digest, long length)
            throws IOException, ErrnoException {
        File temp = File.createTempFile("library-", ".tmp", target.getParentFile());
        try {
            try (FileOutputStream output = new FileOutputStream(temp)) {
                byte[] block = new byte[(int)Math.min(length, 131072)];
                for (long offset = 0; offset < length;) {
                    int count = Os.pread(source.getFileDescriptor(), block, 0,
                            (int)Math.min(length - offset, block.length), offset);
                    if (count <= 0) throw new IOException("Truncated library");
                    output.write(block, 0, count);
                    offset += count;
                }
                output.getFD().sync();
            }
            if (!FileIntegrity.sealTemporary(temp)) throw new IOException("Cannot protect library copy");
            String measurement = verified(temp, digest);
            Files.move(temp.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE);
            return measurement;
        } finally {
            Files.deleteIfExists(temp.toPath());
        }
    }

    static synchronized Map<String, String> create(File parent, Map<String, ParcelFileDescriptor> inputs,
                                                     UbuntuProgram program) throws IOException {
        Map<String, String> sealed = new HashMap<>();
        File folder = directory(parent);
        try {
            if (!probe(folder)) return sealed;
            File[] contents = folder.listFiles();
            if (contents == null) throw new IOException("Cannot read library store");
            long available = LIMIT;
            for (File file : contents) available -= file.length();
            available = Math.min(available, folder.getUsableSpace() - HEADROOM);
            for (String name : program.graph.keySet()) {
                if (program.verityMeasurements().containsKey(name)) continue;
                ParcelFileDescriptor source = inputs.get(name);
                String digest = program.graph.get(name).substring(0, 64);
                File target = object(folder, digest);
                if (Files.isRegularFile(target.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                    sealed.put(name, verified(target, digest));
                    continue;
                }
                long length = source.getStatSize();
                if (length < 1 || length > available) continue;
                sealed.put(name, install(target, source, digest, length));
                available -= length;
            }
        } catch (ErrnoException error) {
            throw new IOException("Cannot seal ELF library", error);
        }
        Log.d("ElfIntegrity", "sealed_libraries=" + sealed.size());
        return sealed;
    }
}
