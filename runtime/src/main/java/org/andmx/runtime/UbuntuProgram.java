package org.andmx.runtime;

import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import java.io.File;
import java.io.FileDescriptor;
import java.io.IOException;
import java.io.InputStream;
import java.util.Set;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

public final class UbuntuProgram {
    static final java.util.regex.Pattern DIGEST = java.util.regex.Pattern.compile("[a-f0-9]{64}");
    int descriptorCount;
    private java.util.Map<String, String> measurements = java.util.Collections.emptyMap();

    void recordMeasurements(java.util.Map<String, String> values) {
        measurements = java.util.Collections.unmodifiableMap(new java.util.HashMap<>(values));
    }

    public java.util.Map<String, String> verityMeasurements() {
        return measurements;
    }
    private final File loader;
    private final File libraries;
    private final File program;
    private final File root;
    public final java.util.Set<String> dependencies;
    public final java.util.Map<String, String> graph;
    public final java.util.Map<String, String> sources;

    UbuntuProgram(File loader, File libraries, File program) {
        this(loader, libraries, program, null, java.util.Collections.emptySet());
    }

    UbuntuProgram(File loader, File libraries, File program, File root, java.util.Set<String> dependencies) {
        this(loader, libraries, program, root, dependencies, java.util.Collections.emptyMap());
    }

    UbuntuProgram(File loader, File libraries, File program, File root, Set<String> dependencies,
                  java.util.Map<String, String> graph) {
        this(loader, libraries, program, root, dependencies, graph, java.util.Collections.emptyMap());
    }

    UbuntuProgram(File loader, File libraries, File program, File root, Set<String> dependencies,
                  java.util.Map<String, String> graph, java.util.Map<String, String> sources) {
        this.sources = java.util.Collections.unmodifiableMap(new java.util.LinkedHashMap<>(sources));
        this.graph = java.util.Collections.unmodifiableMap(new java.util.LinkedHashMap<>(graph));
        this.root = root;
        this.dependencies = java.util.Collections.unmodifiableSet(new java.util.LinkedHashSet<>(dependencies));
        this.loader = loader;
        this.libraries = libraries;
        this.program = program;
    }

    static MessageDigest hash() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new AssertionError(e);
        }
    }

    private static final ThreadLocal<byte[]> BUFFER = ThreadLocal.withInitial(() -> new byte[131072]);
    private static final String HEX = "0123456789abcdef";

    static String hex(byte[] digest) {
        char[] result = new char[2 * digest.length];
        int pos = 0;
        for (byte b : digest) {
            result[pos++] = HEX.charAt((b & 255) >>> 4);
            result[pos++] = HEX.charAt(b & 15);
        }
        return new String(result);
    }

    static Set<String> installObject(File object, File target, String expected, boolean executable,
                                     List<String> search) throws IOException {
        if (!verified(object, expected, true)) throw new IOException("Package ELF digest mismatch");
        Set<String> deps = inspect(object.toPath(), executable, target.getName(), true, search);
        if (!linked(object, target)) publishLink(object, target);
        return deps;
    }

    static boolean restoreObject(File object, File target, String expected, boolean authorized,
                                 boolean repair) throws IOException {
        if (!authorized && !verified(object, expected, true)) throw new IOException("Package ELF digest mismatch");
        if (!linked(object, target)) {
            if (!repair) return false;
            publishLink(object, target);
        }
        return true;
    }

    static Set<String> copyLocal(File source, File target, String expected, boolean executable, List<String> search, File shared) throws IOException {
        File object = shared == null ? target : shared;
        Set<String> dependencies;
        if (Files.isRegularFile(object.toPath(), LinkOption.NOFOLLOW_LINKS) && verified(object, expected)) {
            dependencies = inspect(object.toPath(), executable, target.getName(), true, search);
        } else {
            try (InputStream input = new java.io.FileInputStream(source)) {
                dependencies = write(input, object, expected, executable, true, search, target.getName());
            }
        }
        if (shared != null && (!Files.isSymbolicLink(target.toPath()) || !linked(shared, target))) publishLink(shared, target);
        return dependencies;
    }

    static boolean restore(File root, String source, File target, File shared, String expected, boolean executable) throws IOException {
        File object = shared == null ? target : shared;
        if (!verified(object, expected)) {
            if (source == null) return false;
            File original = new File(root, source).getCanonicalFile();
            if (!original.toPath().startsWith(root.toPath()) || !original.isFile())
                throw new IOException("Missing or redirected Ubuntu source");
            try (InputStream in = new java.io.FileInputStream(original)) {
                write(in, object, expected, executable, true, executable ? new ArrayList<>() : null, target.getName());
            }
        }
        if (shared != null && !linked(shared, target)) {
            if (source == null) return false;
            publishLink(shared, target);
        }
        return true;
    }

    static boolean linked(File source, File target) throws IOException {
        try {
            return Os.readlink(target.getPath()).equals(source.getPath());
        } catch (ErrnoException e) {
            if (e.errno == OsConstants.ENOENT || e.errno == OsConstants.EINVAL) return false;
            throw new IOException("Cannot read Ubuntu library link", e);
        }
    }

    static void publishLink(File source, File target) throws IOException {
        try {
            Os.symlink(source.getPath(), target.getPath());
            return;
        } catch (ErrnoException e) {
            if (e.errno != OsConstants.EEXIST) throw new IOException("Cannot link Ubuntu library", e);
        }
        File stage = new File(target.getParentFile(), ".link-" +
            Long.toHexString(java.util.concurrent.ThreadLocalRandom.current().nextLong()));
        try {
            Os.symlink(source.getPath(), stage.getPath());
            try {
                Os.rename(stage.getPath(), target.getPath());
            } finally {
                Files.deleteIfExists(stage.toPath());
            }
        } catch (ErrnoException e) {
            throw new IOException("Cannot publish verified Ubuntu library", e);
        }
    }

    static void copy(InputStream input, File target, String expected, boolean executable) throws IOException {
        if (verified(target, expected)) inspect(target.toPath(), executable, target.getName(), false, null);
        else write(input, target, expected, executable, false, null, target.getName());
    }

    private static final boolean TRACE = Boolean.getBoolean("org.andmx.runtime.profileElf");
    private static final ThreadLocal<MessageDigest> VERIFY_HASH = ThreadLocal.withInitial(UbuntuProgram::hash);

    static boolean matches(FileDescriptor fd, long remaining, String expected) throws IOException, ErrnoException {
        MessageDigest digest = VERIFY_HASH.get();
        digest.reset();
        byte[] buffer = BUFFER.get();
        while (remaining > 0) {
            int n = Os.read(fd, buffer, 0, buffer.length);
            if (n <= 0 || n > remaining) return false;
            digest.update(buffer, 0, n);
            remaining -= n;
        }
        return expected.equals(hex(digest.digest()));
    }

    static boolean verified(File target, String expected) throws IOException {
        return verified(target, expected, false);
    }

    private static boolean verified(File target, String expected, boolean packaged) throws IOException {
        if (expected == null || !DIGEST.matcher(expected).matches()) throw new IllegalArgumentException("Missing trusted SHA-256");
        try {
            FileDescriptor fd = Os.open(target.getPath(), OsConstants.O_RDONLY | OsConstants.O_CLOEXEC |
                OsConstants.O_NONBLOCK | OsConstants.O_NOFOLLOW, 0);
            try {
                android.system.StructStat before = Os.fstat(fd);
                if (packaged ? !PackageObjects.protectedFile(before) : !OsConstants.S_ISREG(before.st_mode) || (before.st_mode & 0222) != 0 ||
                    before.st_size <= 0 || before.st_size > 512L << 20) return false;
                if (!matches(fd, before.st_size, expected)) return false;
                android.system.StructStat after = Os.lstat(target.getPath());
                return before.st_dev == after.st_dev && before.st_ino == after.st_ino &&
                    before.st_size == after.st_size && before.st_mode == after.st_mode;
            } finally {
                Os.close(fd);
            }
        } catch (ErrnoException e) {
            if (e.errno == OsConstants.ENOENT || e.errno == OsConstants.ELOOP) return false;
            throw new IOException("Cannot verify installed ELF", e);
        }
    }

    @android.annotation.TargetApi(28)
    private static long transfer(java.io.FileInputStream input, FileDescriptor output) throws IOException, ErrnoException {
        FileDescriptor fd = input.getFD();
        android.system.StructStat stat = Os.fstat(fd);
        if (!OsConstants.S_ISREG(stat.st_mode) || stat.st_size < 1048576) return 0;
        if (stat.st_size > 512L << 20) throw new IOException("ELF too large");
        long copied = 0;
        while (copied < stat.st_size) {
            long n;
            try {
                n = Os.sendfile(output, fd, null, stat.st_size - copied);
            } catch (ErrnoException e) {
                if (copied == 0 && (e.errno == OsConstants.EINVAL || e.errno == OsConstants.ENOSYS ||
                    e.errno == OsConstants.EOPNOTSUPP)) return 0;
                throw e;
            }
            if (n <= 0) throw new IOException("Short ELF transfer");
            copied += n;
        }
        if (input.read() != -1) throw new IOException("ELF changed during transfer");
        return copied;
    }

    private static Set<String> write(InputStream input, File target, String expected, boolean executable,
                                     boolean resolve, List<String> search, String name) throws IOException {
        long start = TRACE ? System.nanoTime() : 0;
        long read = 0, sha = 0, write = 0, total = 0;
        MessageDigest digest = VERIFY_HASH.get();
        digest.reset();
        File temp = new File(target.getParentFile(), ".install-" +
            Long.toHexString(java.util.concurrent.ThreadLocalRandom.current().nextLong()));
        boolean created = false;
        try {
            FileDescriptor out = Os.open(temp.getPath(), OsConstants.O_WRONLY | OsConstants.O_CREAT |
                OsConstants.O_EXCL | OsConstants.O_NOFOLLOW | OsConstants.O_CLOEXEC, 0400);
            created = true;
            long transferred;
            try {
                long begin = TRACE ? System.nanoTime() : 0;
                transferred = resolve && android.os.Build.VERSION.SDK_INT >= 28 && input.getClass() == java.io.FileInputStream.class
                    ? transfer((java.io.FileInputStream)input, out) : 0;
                if (transferred != 0) {
                    total = transferred;
                    if (TRACE) write = System.nanoTime() - begin;
                } else {
                    byte[] buffer = BUFFER.get();
                    long when = TRACE ? System.nanoTime() : 0;
                    int length;
                    while ((length = input.read(buffer)) != -1) {
                        if (TRACE) {
                            long now = System.nanoTime();
                            read += now - when;
                            when = now;
                        }
                        total += length;
                        if (total > 512L << 20) throw new IOException("ELF too large");
                        digest.update(buffer, 0, length);
                        if (TRACE) {
                            long now = System.nanoTime();
                            sha += now - when;
                            when = now;
                        }
                        for (int offset = 0; offset < length;) {
                            int written = Os.write(out, buffer, offset, length - offset);
                            if (written <= 0) throw new IOException("Short ELF write");
                            offset += written;
                        }
                        if (TRACE) {
                            long now = System.nanoTime();
                            write += now - when;
                            when = now;
                        }
                    }
                }
            } finally {
                Os.close(out);
            }
            long checkStart = TRACE ? System.nanoTime() : 0;
            boolean seal = resolve && total >= (1L << 20);
            if (seal) FileIntegrity.sealTemporary(temp);
            if (transferred != 0 || seal ? !verified(temp, expected) : !expected.equals(hex(digest.digest())))
                throw new IOException("Ubuntu ELF digest mismatch");
            if (TRACE) sha += System.nanoTime() - checkStart;
            Set<String> needed = inspect(temp.toPath(), executable, name, resolve, search);
            Os.rename(temp.getPath(), target.getPath());
            created = false;
            if (TRACE) android.util.Log.i("ElfTransfer", "start=" + start + " end=" + System.nanoTime() +
                " kernel=" + transferred + " size=" + total + " read=" + read + " sha=" + sha + " write=" + write);
            return needed;
        } catch (ErrnoException e) {
            throw new IOException("Cannot install Ubuntu ELF", e);
        } finally {
            if (created) Files.deleteIfExists(temp.toPath());
        }
    }

    static Set<String> inspect(Path file, boolean executable, String name, boolean resolve,
                                       List<String> search) throws IOException {
        try (java.io.RandomAccessFile data = new java.io.RandomAccessFile(file.toFile(), "r")) {
            byte[] header = new byte[64];
            data.readFully(header);
            if (header[0] != 127 || header[1] != 'E' || header[2] != 'L' || header[3] != 'F' ||
                header[4] != 2 || header[5] != 1 || (header[16] != 3 && !(executable && header[16] == 2)) || header[17] != 0 ||
                header[18] != (byte)183 || header[19] != 0) throw new IOException("Expected AArch64 executable or shared object");
            java.nio.ByteBuffer elf = java.nio.ByteBuffer.wrap(header).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            long offset = elf.getLong(32);
            int count = Short.toUnsignedInt(elf.getShort(56));
            long length = data.length();
            if (elf.getShort(54) != 56 || count == 0 || count > 96 || offset < 64 || offset > length - 56L * count)
                throw new IOException("Invalid ELF program headers");
            boolean interpreter = false;
            boolean code = false;
            byte[] rows = new byte[56 * count];
            data.seek(offset);
            data.readFully(rows);
            java.nio.ByteBuffer ph = java.nio.ByteBuffer.wrap(rows).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            for (int i = 0; i < rows.length; i += 56) {
                int type = ph.getInt(i);
                int flags = ph.getInt(i + 4);
                long start = ph.getLong(i + 8), size = ph.getLong(i + 32);
                if (start < 0 || size < 0 || start > length - size) throw new IOException("ELF segment outside file");
                if (type == 1 && (flags & 1) != 0) {
                    if ((flags & 2) != 0) throw new IOException("Writable code segment");
                    code = true;
                }
                if (type == 3) {
                    byte[] expected = "/lib/ld-linux-aarch64.so.1\0".getBytes(java.nio.charset.StandardCharsets.US_ASCII);
                    if (interpreter || size != expected.length) throw new IOException("Unexpected interpreter");
                    byte[] actual = new byte[expected.length];
                    data.seek(start);
                    data.readFully(actual);
                    if (!Arrays.equals(actual, expected)) throw new IOException("Unsupported Ubuntu interpreter");
                    interpreter = true;
                }
            }
            if (!code || (executable && !interpreter)) throw new IOException("Unexpected ELF role for " + name);
            String library = interpreter && !executable ? name : null;
            if (resolve || library != null)
                return ElfDependencies.inspect(data, ph, library, library == null ? search : null);
            return java.util.Collections.emptySet();
        }
    }

    public String installationId() {
        return program.getParentFile().getName() + "/" + program.getName();
    }

    public ProcessBuilder prepareGlibc(String... args) throws IOException {
        if (root == null || !dependencies.contains("ld-linux-aarch64.so.1")) throw new IOException("Expected a glibc program");
        ProcessBuilder command = prepare(null, null, args).directory(root);
        command.environment().put("ALR_TOOLS", "");
        command.environment().put("DEBIAN_FRONTEND", "noninteractive");
        return command;
    }

    public Process start(String... args) throws IOException {
        return launch(null, null, args);
    }

    public ProcessBuilder prepareCommand(Iterable<UbuntuProgram> children, String... args) throws IOException {
        if (root == null || dependencies.contains("ld-linux-aarch64.so.1")) throw new IOException("Expected a local compatibility program");
        ProcessBuilder command = prepare(null, null, args).directory(root);
        StringBuilder tools = new StringBuilder();
        for (UbuntuProgram child : children) {
            if (!root.equals(child.root) || !libraries.equals(child.libraries) || child.dependencies.contains("ld-linux-aarch64.so.1"))
                throw new IOException("Incompatible child program");
            if (tools.length() > 0) tools.append(':');
            tools.append(child.program.getName()).append('=').append(child.program.getParentFile().getName());
        }
        if (tools.length() > 4096) throw new IOException("Command list exceeds limit");
        command.environment().put("ALR_LIBS", libraries.getAbsolutePath());
        command.environment().put("ALR_TOOLS", tools.toString());
        command.environment().put("DEBIAN_FRONTEND", "noninteractive");
        command.environment().put("PYTHONHOME", new File(root, "usr").getAbsolutePath());
        return command;
    }

    public Process startX11(ExecSession server, String... args) throws IOException {
        return launch(server.x11Socket(), null, args);
    }

    public Process startOnDisplay(File socket, String... args) throws IOException {
        return prepareOnDisplay(socket, args).start();
    }

    public ProcessBuilder prepareDuringDisplayStart(File socket, String... args) throws IOException {
        if (root == null || !socket.isAbsolute() || !socket.toPath().normalize().equals(socket.toPath()) || Files.isSymbolicLink(socket.toPath()))
            throw new IOException("Invalid pending display");
        ProcessBuilder builder = prepare(socket, null, args);
        builder.environment().put("ALR_X11", "wait:" + socket.getPath());
        return builder;
    }

    public ProcessBuilder prepareOnDisplay(File socket, String... args) throws IOException {
        if (root == null || !socket.isAbsolute() || !socket.exists()) throw new IOException("Missing local display or Ubuntu tree");
        return prepare(socket, null, args);
    }

    public Process startX11WithDefaults(ExecSession server, String resource, String... args) throws IOException {
        if (root == null || !resource.matches("[A-Za-z0-9_-]+")) throw new IllegalArgumentException("Invalid resource");
        File file = new File(root, "etc/X11/app-defaults/" + resource);
        if (!file.isFile() || !file.getCanonicalFile().toPath().startsWith(root.toPath()))
            throw new IOException("Missing X11 resources");
        return launch(server.x11Socket(), file, args);
    }

    private Process launch(File socket, File resource, String... args) throws IOException {
        return prepare(socket, resource, args).start();
    }

    private void bindObject(ProcessBuilder builder, String key, String node, File path) throws IOException {
        String row = graph.get(node);
        if (row != null) {
            String digest = row.substring(0, 64);
            File expected = new File(loader.getParentFile(), "libalr_obj_" + digest + ".so");
            if (expected.exists()) {
                if (!linked(expected, path)) throw new IOException("Redirected package link");
                builder.environment().put(key, digest);
                return;
            }
        }
        if (!Files.isRegularFile(path.toPath(), LinkOption.NOFOLLOW_LINKS) || path.canWrite())
            throw new IOException("Invalid Ubuntu installation");
    }

    boolean matchesLaunch(ProcessBuilder command) {
        List<String> args = command.command();
        java.util.Map<String, String> env = command.environment();
        return args.size() >= 4 && new File(loader.getParentFile(), "libalr_entry.so").getAbsolutePath().equals(args.get(0))
            && ("installed/" + installationId()).equals(args.get(1)) && "glibc".equals(args.get(2))
            && program.getName().equals(args.get(3)) && libraries.equals(command.directory())
            && libraries.getAbsolutePath().equals(env.get("ALR_LIBS")) && root != null
            && root.getAbsolutePath().equals(env.get("ALR_ROOT")) && "2".equals(env.get("ALR_PAGE_DATA"))
            && Integer.toString(descriptorCount).equals(env.get("ALR_FD_COUNT"));
    }

    private ProcessBuilder prepare(File socket, File resource, String... args) throws IOException {
        if (args.length > 1024) throw new IllegalArgumentException("Too many arguments");
        List<String> command = new ArrayList<>(Arrays.asList(
            new File(loader.getParentFile(), "libalr_entry.so").getAbsolutePath(),
            libraries.toPath().relativize(program.toPath()).toString(),
            dependencies.contains("ld-linux-aarch64.so.1") ? "glibc" : loader.getAbsolutePath(), program.getName()));
        command.addAll(Arrays.asList(args));
        ProcessBuilder builder = new ProcessBuilder(command).directory(libraries);
        builder.environment().clear();
        if (descriptorCount != 0) {
            builder.environment().put("ALR_FD_COUNT", Integer.toString(descriptorCount));
        } else {
            bindObject(builder, "ALR_ENTRY_OBJECT", "@", program);
            if (dependencies.contains("ld-linux-aarch64.so.1"))
                bindObject(builder, "ALR_LD_OBJECT", "ld-linux-aarch64.so.1",
                    new File(program.getParentFile(), "lib/ld-linux-aarch64.so.1"));
        }
        builder.environment().put("LANG", "C.UTF-8");
        if (root != null) {
            builder.environment().put("ALR_ROOT", root.getAbsolutePath());
            builder.environment().put("ALR_LIBS", libraries.getAbsolutePath());
            builder.environment().put("PYTHONHOME", new File(root, "usr").getAbsolutePath());
            String base = root.getAbsolutePath();
            if (dependencies.contains("ld-linux-aarch64.so.1"))
                builder.environment().put("LOCPATH", base + "/usr/lib/locale");
            builder.environment().put("TMPDIR", base + "/tmp");
            builder.environment().put("HOME", base + "/home/ubuntu");
            if (socket != null) {
                builder.environment().put("XDG_DATA_DIRS", base + "/usr/share");
                builder.environment().put("XDG_CONFIG_DIRS", base + "/etc/xdg");
                builder.environment().put("XDG_RUNTIME_DIR", base + "/tmp");
                builder.environment().put("GSETTINGS_SCHEMA_DIR", base + "/usr/share/glib-2.0/schemas");
                builder.environment().put("GSETTINGS_BACKEND", "memory");
                builder.environment().put("GIO_USE_VFS", "local");
                builder.environment().put("GDK_BACKEND", "x11");
                builder.environment().put("NO_AT_BRIDGE", "1");
                builder.environment().put("FONTCONFIG_FILE", base + "/etc/fonts/fonts.conf");
                builder.environment().put("FONTCONFIG_PATH", base + "/etc/fonts");
                builder.environment().put("GTK_THEME", "Adwaita");
                builder.environment().put("GTK_IM_MODULE", "simple");
                if (dependencies.contains("libqxcb.so")) {
                    builder.environment().put("QT_QPA_PLATFORM", "xcb");
                    builder.environment().put("QT_XCB_GL_INTEGRATION", "none");
                    builder.environment().put("QT_X11_NO_MITSHM", "1");
                    builder.environment().put("QT_QPA_PLATFORM_PLUGIN_PATH",
                        new File(program.getParentFile(), "lib/platforms").getAbsolutePath());
                }
            }
            builder.environment().put("XLOCALEDIR", root.getAbsolutePath() + "/usr/share/X11/locale");
            builder.environment().put("XFILESEARCHPATH", root.getAbsolutePath() + "/etc/X11/app-defaults/%N");
        }
        if (resource != null) builder.environment().put("XENVIRONMENT", resource.getAbsolutePath());
        if (socket != null) {
            builder.environment().put("DISPLAY", ":1");
            builder.environment().put("ALR_X11", socket.getAbsolutePath());
        }
        return builder;
    }
}
