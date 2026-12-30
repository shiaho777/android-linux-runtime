package org.andmx.runtime;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.LinkProperties;
import android.os.Build;

import java.io.BufferedInputStream;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.URL;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.DigestInputStream;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.TimeUnit;
import java.util.zip.GZIPInputStream;

import javax.net.ssl.HttpsURLConnection;

public final class LinuxRuntime {
    private static final String ASSETS = "linux-runtime/";
    private static final String ROOTFS_URL = "https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/aarch64/alpine-minirootfs-3.24.4-aarch64.tar.gz";
    private static final String ROOTFS_SHA256 = "4b14c18f7e90a063b61462ea1462a5732c154bf6adad594974fe6487cd98a8de";
    private static final long ROOTFS_LIMIT = 8L * 1024 * 1024;
    private static final long DISK_SIZE = 512L * 1024 * 1024;
    private final Context context;
    private final File directory;
    private final File launcher;
    private final File kernel;
    private final File initramfs;
    private final File disk;

    public interface Progress {
        void update(String stage);
    }

    public LinuxRuntime(Context context) {
        this.context = context.getApplicationContext();
        directory = new File(this.context.getFilesDir(), "linux-runtime/alpine-3.24.4");
        launcher = new File(this.context.getApplicationInfo().nativeLibraryDir, "liblinux_runtime.so");
        kernel = new File(directory, "vmlinuz");
        initramfs = new File(directory, "initramfs");
        disk = new File(directory, "alpine.ext4");
    }

    public boolean isAvailable() {
        return Arrays.asList(Build.SUPPORTED_ABIS).contains("arm64-v8a") && launcher.canExecute();
    }

    public void prepare(Progress progress) throws IOException {
        if (!isAvailable()) {
            throw new IOException("The ARM64 Linux engine is unavailable");
        }
        try (DiskGuard guard = lockDisk()) {
            prepareKeymap();
            File version = new File(directory, "boot.version");
            String bundled;
            try (BufferedReader reader = new BufferedReader(new InputStreamReader(
                    context.getAssets().open(ASSETS + "boot.version"), StandardCharsets.US_ASCII))) {
                bundled = reader.readLine();
            }
            if (bundled == null || bundled.length() != 64) throw new IOException("Invalid Alpine boot version");
            boolean current = version.isFile() && bundled.equals(
                new String(Files.readAllBytes(version.toPath()), StandardCharsets.US_ASCII));
            if (current && kernel.isFile() && initramfs.isFile() && disk.length() == DISK_SIZE) return;
            if (new DesktopCheckpoint(new File(context.getNoBackupFilesDir(), "alr")).pending())
                throw new IOException("Incompatible engine assets with a suspended desktop");
            if (!current || !kernel.isFile()) copyKernel();
            if (!current || !initramfs.isFile()) {
                File rootfs = new File(directory, "rootfs.tgz");
                if (!rootfs.isFile()) {
                    File partial = new File(directory, "rootfs.partial");
                    try {
                        progress.update("Downloading Alpine 3.24.4");
                        downloadRootfs(partial);
                        replace(partial, rootfs);
                        progress.update("Verified Alpine SHA-256");
                    } finally {
                        Files.deleteIfExists(partial.toPath());
                    }
                }
                writeInitramfs(rootfs);
            }
            if (disk.length() != DISK_SIZE) createDisk();
            File partialVersion = new File(directory, "boot.version.partial");
            Files.write(partialVersion.toPath(), bundled.getBytes(StandardCharsets.US_ASCII));
            replace(partialVersion, version);
            progress.update("Alpine is ready to boot");
        }
    }

    public Console openConsole(boolean allowNetwork) throws IOException {
        return launch(allowNetwork, false, null);
    }

    public ExecSession openSession(boolean allowNetwork) throws IOException {
        return new ExecSession(launch(allowNetwork, true, null));
    }

    public ExecSession openOfflineSession(MachineOptions options) throws IOException {
        if (options == null) throw new IllegalArgumentException("Missing machine options");
        if (options.cpu == MachineOptions.Cpu.KVM) {
            try {
                android.system.Os.close(android.system.Os.open("/dev/kvm", android.system.OsConstants.O_RDWR |
                    android.system.OsConstants.O_CLOEXEC, 0));
            } catch (android.system.ErrnoException e) {
                throw new IOException("KVM unavailable to this Android app", e);
            }
        }
        return new ExecSession(launch(false, true, options));
    }

    public ExecSession openUbuntu(String sha256, boolean virgl) throws IOException {
        return openUbuntu(sha256, virgl, false);
    }

    public ExecSession openUbuntu(String sha256, boolean virgl, boolean editor) throws IOException {
        return openUbuntu(sha256, virgl, editor, MachineOptions.Desktop.SEQUENTIAL);
    }

    public ExecSession openUbuntu(String sha256, boolean virgl, boolean editor, MachineOptions.Desktop desktop) throws IOException {
        if (!virgl && (desktop == MachineOptions.Desktop.SHARED_GPU || desktop == MachineOptions.Desktop.FRONT_GPU)) throw new IllegalArgumentException("Shared GPU requires VirGL");
        if (sha256 == null || !sha256.matches("[a-f0-9]{64}")) throw new IllegalArgumentException("Invalid Ubuntu digest");
        boolean immutable = desktop == MachineOptions.Desktop.READ_ONLY_USR;
        if (immutable && (virgl || editor)) throw new IllegalArgumentException("Read-only /usr requires explicit software startup");
        ExecSession session = openOfflineSession(new MachineOptions(MachineOptions.Cpu.TCG, MachineOptions.Storage.WRITETHROUGH,
            true, virgl, sha256, editor, desktop));
        if (immutable) {
            try {
                ExecSession.Result result = session.execute(60000, new byte[0], "/bin/sh", "-ec",
                    "for n in $(seq 1 160); do test -f /ubuntu/run/alr/ready && break; sleep .25; done; " +
                    "test -f /ubuntu/run/alr/ready; test ! -L /ubuntu/usr; " +
                    "mount -o bind /mnt/ubuntu/usr /ubuntu/usr; grep -q ' /ubuntu/usr squashfs ro,' /proc/mounts");
                if (result.exitCode != 0 || result.timedOut) throw new IOException("Cannot bind immutable Ubuntu programs");
            } catch (IOException failure) {
                try { session.close(); } catch (IOException closing) { failure.addSuppressed(closing); }
                throw failure;
            }
        }
        return session;
    }

    public ExecSession openPackageSession(String digest, boolean network) throws IOException {
        if (digest == null || !digest.matches("[a-f0-9]{64}")) throw new IllegalArgumentException("Invalid Ubuntu digest");
        MachineOptions options = new MachineOptions(MachineOptions.Cpu.TCG, MachineOptions.Storage.WRITEBACK,
            true, false, digest, false, MachineOptions.Desktop.PACKAGES);
        return new ExecSession(launch(network, true, options));
    }

    public ExecSession restoreUbuntu(String sha256, boolean editor, MachineOptions.Desktop desktop) throws IOException {
        if (sha256 == null || !sha256.matches("[a-f0-9]{64}") || !restorable(desktop) ||
            (editor && desktop == MachineOptions.Desktop.READ_ONLY_USR))
            throw new IllegalArgumentException("Invalid software Ubuntu configuration");
        MachineOptions options = new MachineOptions(MachineOptions.Cpu.TCG, MachineOptions.Storage.WRITETHROUGH,
            true, false, sha256, editor, desktop);
        return new ExecSession(launch(false, true, options, true), true);
    }

    public void discardDesktopCheckpoint() throws IOException {
        try (DiskGuard guard = lockDisk()) {
            new DesktopCheckpoint(new File(context.getNoBackupFilesDir(), "alr")).discard();
        }
    }

    private static boolean restorable(MachineOptions.Desktop desktop) {
        return desktop == MachineOptions.Desktop.SEQUENTIAL || desktop == MachineOptions.Desktop.PARALLEL ||
            desktop == MachineOptions.Desktop.PACKAGES || desktop == MachineOptions.Desktop.READ_ONLY_USR;
    }

    private Console launch(boolean allowNetwork, boolean execution, MachineOptions options) throws IOException {
        return launch(allowNetwork, execution, options, false);
    }

    private Console launch(boolean allowNetwork, boolean execution, MachineOptions options, boolean restoring) throws IOException {
        DiskGuard guard = lockDisk();
        try {
            if (!kernel.isFile() || !initramfs.isFile() || disk.length() != DISK_SIZE) {
                throw new IOException("Prepare Alpine before opening a console");
            }
            List<String> args = new ArrayList<>();
            boolean ubuntu = options != null && options.ubuntu != null;
            boolean virgl = options != null && options.virgl;
            String boot = "console=ttyAMA0 quiet loglevel=3 panic=5";
            boolean clients = ubuntu && options.desktop == MachineOptions.Desktop.NATIVE_X11;
            if (clients && (virgl || options.editor)) throw new IOException("Native X11 uses a dedicated software server");
            boolean packages = ubuntu && (options.desktop == MachineOptions.Desktop.PACKAGES ||
                options.desktop == MachineOptions.Desktop.READ_ONLY_USR);
            if (packages) boot += " runtime.packages=1";
            if (ubuntu && options.desktop == MachineOptions.Desktop.READ_ONLY_USR) boot += " runtime.readonlyusr=1";
            if (clients) boot += " runtime.xclient=1";
            boolean parallel = ubuntu && !clients && options.desktop != MachineOptions.Desktop.SEQUENTIAL;
            if (parallel) boot += " runtime.parallel=1";
            if (ubuntu && options.editor) boot += " runtime.editor=1";
            if (virgl) boot += " runtime.virgl=1";
            if (ubuntu) boot += " runtime.ubuntu=" + options.ubuntu;
            if (execution) boot += " runtime.exec=1";
            boolean writeback = options != null && options.storage == MachineOptions.Storage.WRITEBACK;
            if (options != null && options.storage == MachineOptions.Storage.RAM_SCRATCH) boot += " runtime.scratch=1";
            if (writeback) boot += " runtime.noatime=1";
            File work = new File(context.getNoBackupFilesDir(), "alr");
            Files.createDirectories(work.toPath());
            if (new DesktopCheckpoint(work).pending() != restoring)
                throw new IOException(restoring ? "No saved desktop" : "Restore or discard the saved desktop first");
            for (String name : new String[]{"alr.qmp", "alr.gpu", "alr.x11", "alr.pixels", "alr.state", "graphics.initramfs"}) {
                Files.deleteIfExists(new File(work, name).toPath());
            }
            File ramdisk = initramfs;
            if (options != null && options.graphics) {
                ramdisk = new File(work, "graphics.initramfs");
                try (InputStream base = Files.newInputStream(initramfs.toPath());
                     InputStream extra = context.getAssets().open(ASSETS + "graphics.cpio");
                     OutputStream out = new FileOutputStream(ramdisk)) {
                    pad(out, copy(base, out, 48L << 20));
                    copy(extra, out, 32L << 20);
                }
            }
            if (allowNetwork) {
                boot += " runtime.dns=" + dnsServer();
                String mirror = mirrorAddress();
                if (mirror != null) boot += " runtime.mirror=" + mirror;
            }
            Collections.addAll(args, launcher.getAbsolutePath(), "-M", "virt", "-accel", options == null ? "tcg" : options.accelerator(),
                "-cpu", options != null && options.cpu == MachineOptions.Cpu.KVM ? "host" : "cortex-a57", "-smp", parallel ? "4" : ubuntu ? "2" : execution ? "1" : "2", "-m", ubuntu ? "1024" : "384", "-display", virgl ? "qube-qge,gl=es" : "none",
                "-L", directory.getAbsolutePath(), "-nodefaults", "-monitor", "none", "-serial", ubuntu ? "file:ubuntu.log" : execution ? "null" : "stdio", "-no-reboot",
                "-kernel", kernel.getAbsolutePath(), "-initrd", ramdisk.getAbsolutePath(),
                "-append", boot,
                "-drive", "file=" + disk.getAbsolutePath() + ",if=none,id=alpine,format=raw,cache=" +
                    (writeback ? "writeback,discard=unmap,detect-zeroes=unmap" : "writethrough"),
                "-device", "virtio-blk-device,drive=alpine");
            if (allowNetwork) {
                Collections.addAll(args, "-netdev", "user,id=alpine-net,net=192.168.76.0/24",
                    "-device", "virtio-net-device,netdev=alpine-net");
            } else if (clients) {
                Collections.addAll(args, "-netdev",
                    "user,id=display,restrict=on,net=192.168.76.0/24,hostfwd=unix:" + new File(work, "alr.x11").getAbsolutePath() + "-192.168.76.15:6001",
                    "-device", "virtio-net-device,netdev=display");
            } else {
                Collections.addAll(args, "-nic", "none");
            }
            if (ubuntu) {
                File image = new File(context.getFilesDir(), "ubuntu.sqfs");
                MessageDigest hash = sha256();
                try (InputStream input = new FileInputStream(image)) {
                    byte[] chunk = new byte[131072];
                    int count;
                    while ((count = input.read(chunk)) != -1) hash.update(chunk, 0, count);
                }
                if (!options.ubuntu.equals(hex(hash))) throw new IOException("Ubuntu SHA-256 mismatch");
                Collections.addAll(args, "-drive", "file=" + image.getAbsolutePath() + ",if=none,id=ubuntu,format=raw,readonly=on",
                    "-device", "virtio-blk-device,drive=ubuntu");
            }
            if (execution) {
                Collections.addAll(args, "-chardev", "stdio,id=jobs,signal=off",
                    "-device", "virtio-serial-device", "-device", "virtserialport,nr=1,chardev=jobs,name=org.andmx.exec");
            }
            if (options != null) {
                Collections.addAll(args, "-qmp", "unix:alr.qmp,server=on,wait=off");
                if (options.graphics && !packages) {
                    Collections.addAll(args, "-device", (virgl ? "virtio-gpu-gl-pci" : "virtio-gpu-pci") + ",xres=640,yres=480",
                        "-object", "memory-backend-file,id=pixels,mem-path=alr.pixels,size=4M,share=on",
                        "-device", "ivshmem-plain,memdev=pixels" + (ubuntu && !virgl ? ",master=on" : ""));
                }
            }
            ProcessBuilder builder = new ProcessBuilder(args).directory(options == null ? directory : work);
            if (execution) builder.redirectError(new File(directory, "engine.log"));
            else builder.redirectErrorStream(true);
            builder.environment().clear();
            if (ubuntu && (options.desktop == MachineOptions.Desktop.SHARED_GPU || options.desktop == MachineOptions.Desktop.FRONT_GPU))
                builder.environment().put("ALR_SHARED_GPU", "1");
            if (ubuntu && options.desktop == MachineOptions.Desktop.FRONT_GPU)
                builder.environment().put("ALR_FRONT_GPU", "1");
            if (virgl) builder.environment().put("ALR_VIRGL", "1");
            builder.environment().put("LD_LIBRARY_PATH", launcher.getParent());
            DesktopCheckpoint archive = ubuntu && !virgl && !allowNetwork && !writeback && restorable(options.desktop)
                ? new DesktopCheckpoint(work, launcher, new File(launcher.getParentFile(), "libqemu-system-aarch64.so"),
                    kernel, ramdisk, disk) : null;
            return new Console(builder, guard, options, archive, restoring);
        } catch (IOException | RuntimeException failure) {
            guard.close();
            throw failure;
        }
    }

    private String dnsServer() {
        ConnectivityManager network = context.getSystemService(ConnectivityManager.class);
        LinkProperties link = network == null ? null : network.getLinkProperties(network.getActiveNetwork());
        if (link != null) {
            for (InetAddress address : link.getDnsServers()) {
                if (address instanceof Inet4Address) return address.getHostAddress();
            }
        }
        return "192.168.76.3";
    }

    private static String mirrorAddress() {
        try {
            for (InetAddress address : InetAddress.getAllByName("dl-cdn.alpinelinux.org")) {
                if (address instanceof Inet4Address) return address.getHostAddress();
            }
        } catch (IOException ignored) {
        }
        return null;
    }

    private DiskGuard lockDisk() throws IOException {
        if (!directory.mkdirs() && !directory.isDirectory()) {
            throw new IOException("Cannot create the Linux environment directory");
        }
        RandomAccessFile file = new RandomAccessFile(new File(directory, "console.lock"), "rw");
        try {
            FileLock lock = file.getChannel().tryLock();
            if (lock != null) return new DiskGuard(file, lock);
        } catch (OverlappingFileLockException ignored) {
        } catch (IOException | RuntimeException failure) {
            file.close();
            throw failure;
        }
        file.close();
        throw new IOException("Close the active Alpine session before starting another one");
    }

    private static MessageDigest sha256() throws IOException {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException failure) {
            throw new IOException(failure);
        }
    }

    private static String hex(MessageDigest hash) {
        StringBuilder actual = new StringBuilder();
        for (byte value : hash.digest()) actual.append(String.format(Locale.ROOT, "%02x", value & 0xff));
        return actual.toString();
    }

    private void downloadRootfs(File target) throws IOException {
        MessageDigest hash = sha256();
        HttpsURLConnection connection = (HttpsURLConnection) new URL(ROOTFS_URL).openConnection();
        connection.setConnectTimeout(15_000);
        connection.setReadTimeout(30_000);
        connection.setInstanceFollowRedirects(false);
        try {
            if (connection.getResponseCode() != 200) {
                throw new IOException("Alpine download returned HTTP " + connection.getResponseCode());
            }
            try (InputStream input = new DigestInputStream(connection.getInputStream(), hash);
                 OutputStream output = new FileOutputStream(target)) {
                copy(input, output, ROOTFS_LIMIT);
            }
        } finally {
            connection.disconnect();
        }
        if (!ROOTFS_SHA256.equals(hex(hash))) throw new IOException("Alpine SHA-256 mismatch");
    }

    private void prepareKeymap() throws IOException {
        File keymaps = new File(directory, "keymaps");
        Files.createDirectories(keymaps.toPath());
        File keymap = new File(keymaps, "en-us");
        if (keymap.isFile()) return;
        File partial = new File(keymaps, "en-us.partial");
        try (InputStream input = context.getAssets().open(ASSETS + "keymaps/en-us");
             OutputStream output = new FileOutputStream(partial)) {
            copy(input, output, 128 * 1024);
        }
        replace(partial, keymap);
    }

    private void copyKernel() throws IOException {
        File partial = new File(directory, "vmlinuz.partial");
        try (InputStream input = context.getAssets().open(ASSETS + "vmlinuz");
             OutputStream output = new FileOutputStream(partial)) {
            copy(input, output, 32L * 1024 * 1024);
        }
        replace(partial, kernel);
    }

    private void writeInitramfs(File rootfs) throws IOException {
        File partial = new File(directory, "initramfs.partial");
        try (InputStream input = context.getAssets().open(ASSETS + "initramfs");
             OutputStream output = new FileOutputStream(partial)) {
            pad(output, copy(input, output, 32L * 1024 * 1024));
            cpioHeader(output, 1, "payload.tgz", 0100644, rootfs.length());
            try (InputStream payload = new BufferedInputStream(Files.newInputStream(rootfs.toPath()))) {
                pad(output, copy(payload, output, ROOTFS_LIMIT));
            }
            cpioHeader(output, 0, "TRAILER!!!", 0, 0);
        }
        replace(partial, initramfs);
    }

    private void createDisk() throws IOException {
        File partial = new File(directory, "alpine.ext4.partial");
        try (InputStream input = new GZIPInputStream(context.getAssets().open(ASSETS + "disk.template"));
             RandomAccessFile output = new RandomAccessFile(partial, "rw")) {
            output.setLength(0);
            byte[] bytes = new byte[64 * 1024];
            long position = 0;
            int count;
            while ((count = input.read(bytes)) != -1) {
                if (position + count > DISK_SIZE) throw new IOException("Invalid Alpine disk size");
                boolean zero = true;
                for (int index = 0; index < count && zero; index++) zero = bytes[index] == 0;
                if (zero) output.seek(position + count);
                else output.write(bytes, 0, count);
                position += count;
            }
            if (position != DISK_SIZE) throw new IOException("Incomplete Alpine disk image");
            output.setLength(DISK_SIZE);
            output.getFD().sync();
        }
        replace(partial, disk);
    }

    private static long copy(InputStream input, OutputStream output, long limit) throws IOException {
        byte[] bytes = new byte[64 * 1024];
        long total = 0;
        int count;
        while ((count = input.read(bytes)) != -1) {
            total += count;
            if (total > limit) throw new IOException("Alpine artifact exceeds its size limit");
            output.write(bytes, 0, count);
        }
        return total;
    }

    private static void cpioHeader(OutputStream output, int inode, String name, int mode, long size) throws IOException {
        byte[] path = (name + "\0").getBytes(StandardCharsets.US_ASCII);
        long[] fields = {inode, mode, 0, 0, 1, 0, size, 0, 0, 0, 0, path.length, 0};
        output.write("070701".getBytes(StandardCharsets.US_ASCII));
        for (long field : fields) output.write(String.format(Locale.ROOT, "%08x", field).getBytes(StandardCharsets.US_ASCII));
        output.write(path);
        pad(output, 110L + path.length);
    }

    private static void pad(OutputStream output, long position) throws IOException {
        for (long padding = (4 - position % 4) % 4; padding > 0; padding--) output.write(0);
    }

    private static void replace(File from, File to) throws IOException {
        Files.move(from.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
    }

    public static final class Console implements AutoCloseable {
        private Process process;
        private final ProcessBuilder builder;
        final MachineOptions options;
        private final DiskGuard guard;

        final DesktopCheckpoint archive;

        private Console(ProcessBuilder builder, DiskGuard guard, MachineOptions options, DesktopCheckpoint archive,
                        boolean restoring) throws IOException {
            this.builder = builder;
            this.options = options;
            this.guard = guard;
            this.archive = archive;
            if (restoring) {
                if (archive == null) throw new IOException("Non-restorable machine");
                archive.extract(builder.command());
                try {
                    restore();
                } catch (IOException | RuntimeException failure) {
                    if (process != null) close();
                    else Files.deleteIfExists(file("alr.state").toPath());
                    throw failure;
                }
            } else process = builder.start();
        }

        public InputStream input() { return process.getInputStream(); }

        public OutputStream output() { return process.getOutputStream(); }

        MachineControl monitor() throws IOException {
            if (options == null) throw new IOException("Managed offline session required");
            return new MachineControl(builder.directory(), process);
        }

        File file(String name) { return new File(builder.directory(), name); }

        void persist() throws IOException {
            archive.save(builder.command());
        }

        long save() throws IOException {
            try (MachineControl monitor = monitor()) {
                monitor.save();
            }
            try {
                if (!awaitExit() || waitFor() != 0) throw new IOException("Cannot stop checkpointed engine");
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                throw new IOException(e);
            }
            long size = file("alr.state").length();
            if (size <= 0) throw new IOException("Empty VM state");
            return size;
        }

        void restore() throws IOException {
            Files.deleteIfExists(file("alr.qmp").toPath());
            List<String> arguments = new ArrayList<>(builder.command());
            Collections.addAll(arguments, "-incoming", "file:alr.state");
            try {
                process = builder.command(arguments).start();
            } finally {
                builder.command(new ArrayList<>(arguments.subList(0, arguments.size() - 2)));
            }
            try (MachineControl monitor = monitor()) {
                monitor.waitForRestore();
            }
            Files.delete(file("alr.state").toPath());
        }

        void abort() { process.destroyForcibly(); }

        boolean awaitExit() throws InterruptedException { return process.waitFor(10, TimeUnit.SECONDS); }

        public void stop() { process.destroy(); }

        public int waitFor() throws InterruptedException { return process.waitFor(); }

        @Override
        public synchronized void close() throws IOException {
            boolean interrupted = false;
            try {
                if (process.isAlive()) {
                    stop();
                    try {
                        if (!process.waitFor(2, TimeUnit.SECONDS)) process.destroyForcibly();
                    } catch (InterruptedException failure) {
                        interrupted = true;
                        process.destroyForcibly();
                    }
                }
                while (process.isAlive()) {
                    try {
                        process.waitFor();
                    } catch (InterruptedException failure) {
                        interrupted = true;
                    }
                }
            } finally {
                try {
                    try {
                        if (options != null) {
                            Files.deleteIfExists(file("alr.state").toPath());
                            Files.deleteIfExists(file("alr.qmp").toPath());
                            Files.deleteIfExists(file("alr.gpu").toPath());
                            Files.deleteIfExists(file("alr.x11").toPath());
                            Files.deleteIfExists(file("alr.pixels").toPath());
                            Files.deleteIfExists(file("graphics.initramfs").toPath());
                        }
                    } finally {
                        guard.close();
                    }
                } finally {
                    if (interrupted) Thread.currentThread().interrupt();
                }
            }
        }
    }

    private static final class DiskGuard implements AutoCloseable {
        private final RandomAccessFile file;
        private final FileLock lock;

        private DiskGuard(RandomAccessFile file, FileLock lock) {
            this.file = file;
            this.lock = lock;
        }

        @Override
        public void close() throws IOException {
            try {
                if (lock.isValid()) lock.release();
            } finally {
                file.close();
            }
        }
    }
}
