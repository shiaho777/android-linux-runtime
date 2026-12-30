package org.andmx.runtime;

import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import java.io.File;
import java.io.FileDescriptor;
import java.io.IOException;

public final class FileIntegrity {
    static {
        System.loadLibrary("alr_integrity");
    }

    private static volatile boolean denied;

    private FileIntegrity() {}

    private static native byte[] sha256(int fd, long length, byte[] pages) throws IOException;
    private static native String[] dependencies(int fd, String name, boolean executable, boolean search) throws IOException;

    static java.util.Set<String> inspect(ParcelFileDescriptor file, String name, boolean executable,
            java.util.List<String> search) throws IOException {
        String[] rows = dependencies(file.getFd(), name, executable, search != null);
        if (rows[0] != null) {
            for (String folder : rows[0].split(":", -1)) {
                if (search == null || search.size() >= 16 ||
                        !folder.matches("/usr/lib/(aarch64-linux-gnu/)?[A-Za-z0-9_+][A-Za-z0-9_+.-]*"))
                    throw new IOException("Untrusted RUNPATH directory");
                search.add(folder.substring(1) + "/");
            }
        }
        java.util.Set<String> result = new java.util.LinkedHashSet<>();
        for (int i = 1; i < rows.length; i++) result.add(rows[i]);
        return result;
    }

    static native int[] resolveLibraries(String base, String[] initial, byte[] table, int entries,
        String[] rows, long[] lengths, int parallel, long[] cost) throws IOException;
    public static native long[] adviseLaunch(String libraries, String fonts);
    public static native long adviseData(String base, String[] paths);
    public static native String resolveSource(String input);
    static native boolean validGraph(String[] keys, String[] rows);
    static native int[] renewLeases(int[] previous, String[] paths) throws IOException;
    static native int[] verifyBatchUnder(String prefix, String[] paths, String[] hashes, long[] lengths, int parallel) throws IOException;
    static native int[] packageLayout(int[] descriptors) throws IOException;
    static native long[] adviseObjects(int[] descriptors, int[] layout, int width);
    static int[] openInstalled(String path, byte[] digests, int[] layout, byte[] objects, boolean prefetch, long[] stats) throws IOException {
        return openObjects(path, digests, layout, objects, prefetch, stats, 0);
    }
    static native int[] openObjects(String path, byte[] digests, int[] layout, byte[] objects, boolean prefetch, long[] stats, int width) throws IOException;
    static native int[] takeObjects(int socket, int count) throws IOException;
    static native boolean descriptorAliases(String directory, String[] names, int base, boolean create) throws IOException;
    static native boolean descriptorAlias(String source, String target) throws IOException;

    private static native byte[] installedIdentity(int fd) throws IOException;

    public static byte[] enrollInstalled(File directory, String digest) throws IOException {
        if (!UbuntuProgram.DIGEST.matcher(digest).matches() || !directory.getPath().startsWith("/data/app/") ||
                !directory.equals(directory.getCanonicalFile())) throw new IOException("Invalid installed object");
        File file = new File(directory, "libalr_obj_" + digest + ".so");
        try (ParcelFileDescriptor input = open(file)) {
            byte[] before = installedIdentity(input.getFd());
            try {
                FileDescriptor write = Os.open(file.getPath(), OsConstants.O_WRONLY | OsConstants.O_NOFOLLOW |
                    OsConstants.O_CLOEXEC | OsConstants.O_NONBLOCK, 0);
                Os.close(write);
                throw new IOException("Writable installed ELF");
            } catch (ErrnoException denied) {
                if (denied.errno != OsConstants.EACCES && denied.errno != OsConstants.EROFS &&
                    denied.errno != OsConstants.EPERM) throw new IOException("Cannot verify installed write protection", denied);
            }
            if (!matches(input, input.getStatSize(), digest, null) ||
                    !java.util.Arrays.equals(before, installedIdentity(input.getFd())))
                throw new IOException("Installed ELF changed");
            return before;
        }
    }

    private static native int enable(int fd);
    private static native byte[] measure(int fd) throws IOException;

    private static native byte[] pathDigest(String path) throws IOException;

    public static byte[] digest(File file) throws IOException {
        String path = file.getPath();
        if (path.indexOf('\0') != -1) throw new IOException("Invalid integrity input");
        if (path.codePointCount(0, path.length()) == path.length()) return pathDigest(path);
        try (ParcelFileDescriptor input = open(file)) {
            return sha256(input.getFd(), input.getStatSize(), null);
        }
    }

    static boolean unavailable() {
        return denied;
    }

    static ParcelFileDescriptor open(File file) throws IOException {
        try {
            FileDescriptor fd = Os.open(file.getPath(), OsConstants.O_NOFOLLOW | OsConstants.O_CLOEXEC |
                OsConstants.O_NONBLOCK | OsConstants.O_RDONLY, 0);
            try {
                return ParcelFileDescriptor.dup(fd);
            } finally {
                Os.close(fd);
            }
        } catch (ErrnoException e) {
            throw new IOException("Cannot open integrity input", e);
        }
    }

    static String measurement(ParcelFileDescriptor input) throws IOException {
        byte[] digest = measure(input.getFd());
        return digest == null ? null : UbuntuProgram.hex(digest);
    }

    static boolean matches(ParcelFileDescriptor input, long size, String expected, byte[] pages) throws IOException {
        return expected.equals(UbuntuProgram.hex(sha256(input.getFd(), size, pages)));
    }

    static boolean sealTemporary(File file) throws IOException, ErrnoException {
        if (denied) return false;
        try (ParcelFileDescriptor input = open(file)) {
            FileDescriptor fd = input.getFileDescriptor();
            Os.fchmod(fd, 0600);
            int result;
            try {
                result = enable(input.getFd());
            } finally {
                Os.fchmod(fd, 0400);
            }
            if (result == OsConstants.EPERM || result == OsConstants.EACCES || result == OsConstants.ENOSYS ||
                result == OsConstants.EOPNOTSUPP || result == OsConstants.ENOTTY || result == OsConstants.EINVAL) {
                denied = true;
                android.util.Log.i("ElfIntegrity", "fs-verity unavailable errno=" + result + ", full SHA-256 required");
                return false;
            }
            if (result != 0 || measurement(input) == null)
                throw new IOException("Cannot seal runtime object, errno=" + result);
            return true;
        }
    }
}
