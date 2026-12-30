package org.andmx.runtime;

import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructStat;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Map;
import java.util.TreeMap;

final class PackageObjects {
    private final File directory;
    private final boolean enabled;

    PackageObjects(File directory) throws IOException {
        this.directory = directory;
        String[] names = directory.list((dir, name) -> name.startsWith("libalr_obj_"));
        enabled = names != null && names.length > 0;
        if (enabled && (!directory.getPath().startsWith("/data/app/") ||
                !directory.getCanonicalFile().equals(directory) || directory.canWrite()))
            throw new IOException("Unexpected package library directory");
    }

    static boolean protectedFile(StructStat stat) {
        return OsConstants.S_ISREG(stat.st_mode) && (stat.st_uid == 1000 || stat.st_uid == 0)
            && (stat.st_mode & 0022) == 0 && stat.st_size > 0 && stat.st_size <= (512L << 20);
    }

    private static StructStat identity(File file) throws IOException {
        try {
            StructStat st = Os.lstat(file.getPath());
            if (!protectedFile(st) || file.canWrite()) throw new IOException("Unsafe package object");
            return st;
        } catch (ErrnoException error) {
            if (error.errno == OsConstants.ENOENT) return null;
            throw new IOException("Package object unavailable", error);
        }
    }

    File file(String digest) throws IOException {
        if (!UbuntuProgram.DIGEST.matcher(digest).matches()) throw new IOException("Invalid package digest");
        return new File(directory, "libalr_obj_" + digest + ".so");
    }

    File find(String digest) throws IOException {
        if (!enabled) return null;
        File object = file(digest);
        return identity(object) == null ? null : object;
    }

    String stamp(Map<String, String> graph) throws IOException {
        if (!enabled || graph.isEmpty()) return null;
        MessageDigest hash = UbuntuProgram.hash();
        hash.update(directory.getPath().getBytes(StandardCharsets.UTF_8));
        for (String value : new TreeMap<>(graph).values()) {
            String digest = value.substring(0, 64);
            StructStat st = identity(file(digest));
            if (st == null) return null;
            String row = digest + ":" + st.st_dev + ":" + st.st_ino + ":" + st.st_size + ":" +
                st.st_mode + ":" + st.st_mtime + ":" + st.st_ctime + "\n";
            hash.update(row.getBytes(StandardCharsets.US_ASCII));
        }
        return UbuntuProgram.hex(hash.digest());
    }
}
