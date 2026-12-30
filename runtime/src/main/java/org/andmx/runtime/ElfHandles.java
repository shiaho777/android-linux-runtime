package org.andmx.runtime;

import android.net.LocalSocket;
import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructStat;
import java.io.Closeable;
import java.io.File;
import java.io.FileDescriptor;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;

public final class ElfHandles implements Closeable {
    private static final int SET_LEASE = 1024;
    private static final int GET_LEASE = 1025;
    private static final int BASE = 512;
    private static final String LOADER = "ld-linux-aarch64.so.1";
    private static final java.util.concurrent.atomic.AtomicBoolean planned = new java.util.concurrent.atomic.AtomicBoolean();
    private static volatile long capacityMicros;

    public static void prepareCapacity() {
        if (!planned.compareAndSet(false, true)) return;
        Thread prepare = new Thread(() -> {
            long start = System.nanoTime();
            try {
                FileDescriptor source = Os.open("/dev/null", OsConstants.O_RDONLY | OsConstants.O_CLOEXEC, 0);
                try {
                    int temporary = Os.fcntlInt(source, OsConstants.F_DUPFD_CLOEXEC, 255);
                    ParcelFileDescriptor.adoptFd(temporary).close();
                } finally {
                    Os.close(source);
                }
                capacityMicros = (System.nanoTime() - start) / 1000;
                android.util.Log.d("ElfCold", "capacity_us=" + capacityMicros);
            } catch (ErrnoException | IOException error) {
                android.util.Log.w("ElfCold", "Descriptor reservation unavailable, opening normally", error);
            }
        }, "ELF descriptor capacity");
        prepare.start();
    }

    private final Map<String, ParcelFileDescriptor> files = new HashMap<>();
    private final Map<String, File> paths = new HashMap<>();
    private final Map<String, String> measurements = new HashMap<>();
    private Map<String, String> trusted = Collections.emptyMap();
    private final Map<String, Long> lengths = new HashMap<>();
    private int verityHits;
    private File installed;
    private int[] layout;
    private Thread reader;

    public synchronized byte[] packageLayout(List<String> names) throws IOException {
        if (installed != null || closed || active == null || names.size() != files.size() ||
            !new java.util.HashSet<>(names).equals(files.keySet()) || !"@".equals(names.get(0)) ||
            !LOADER.equals(names.get(1))) throw new IOException("Invalid ELF layout order");
        int[] fds = new int[names.size()];
        for (int i = 0; i < names.size(); ++i) fds[i] = files.get(names.get(i)).getFd();
        int[] plan = FileIntegrity.packageLayout(fds);
        java.nio.ByteBuffer bytes = java.nio.ByteBuffer.allocate(plan.length * 4);
        bytes.order(java.nio.ByteOrder.LITTLE_ENDIAN).asIntBuffer().put(plan);
        return bytes.array();
    }

    public synchronized void useInstalledPackage(File directory, byte[] plan) throws IOException {
        if (plan == null || plan.length < 24 || plan.length > 129 * 12 || plan.length % 12 != 0)
            throw new IOException("Invalid package layout");
        int[] values = new int[plan.length / 4];
        java.nio.ByteBuffer.wrap(plan).order(java.nio.ByteOrder.LITTLE_ENDIAN).asIntBuffer().get(values);
        useInstalledPackage(directory);
        layout = values;
    }

    public synchronized void useInstalledPackage(File directory) throws IOException {
        if (closed || active != null || !files.isEmpty() || installed != null || !protectedCopies.isEmpty() ||
                !directory.getPath().startsWith("/data/app/") || !directory.getPath().endsWith("/lib/arm64") ||
                !directory.equals(directory.getCanonicalFile()) || directory.canWrite() || !directory.isDirectory())
            throw new IOException("Unsafe installed library directory");
        installed = directory;
    }

    public synchronized int verifiedByPackage() {
        return closed || installed == null || active == null ? 0 : order.size();
    }

    boolean usingPackage() {
        return installed != null;
    }

    private boolean readAhead;
    private boolean background;
    private static final java.util.concurrent.atomic.AtomicBoolean warming = new java.util.concurrent.atomic.AtomicBoolean();

    public synchronized void enableBackgroundReadAhead() {
        if (closed || active != null || installed != null || !files.isEmpty() || readAhead)
            throw new IllegalStateException("Cannot change read-ahead on active handles");
        background = true;
    }

    private void warmInstalled(int[] fds) {
        if (!warming.compareAndSet(false, true)) return;
        boolean started = false;
        try {
            reader = new Thread(() -> {
                try {
                    long start = System.nanoTime();
                    long[] counters = FileIntegrity.adviseObjects(fds, layout, grouped == null ? 0 : WIDTH);
                    advice = counters == null ? new long[]{0, 1, 0, 0} : counters;
                    android.util.Log.d("ElfCold", "background_bytes=" + advice[0] + " background_errors=" + advice[1] +
                        " ranges=" + advice[2] + " priority=" + advice[3] + " read_ahead_us=" + (System.nanoTime()-start)/1000);
                } finally {
                    warming.set(false);
                }
            }, "ELF read-ahead");
            reader.start();
            started = true;
        } finally {
            if (!started) warming.set(false);
        }
    }

    private void awaitReader() {
        boolean interrupted = false;
        while (reader != null && reader.isAlive()) {
            try {
                reader.join();
            } catch (InterruptedException e) {
                interrupted = true;
            }
        }
        reader = null;
        if (interrupted) Thread.currentThread().interrupt();
    }

    public synchronized void enablePackageReadAhead() {
        if (closed || active != null || installed != null || !files.isEmpty() || background)
            throw new IllegalStateException("Cannot change read-ahead on active handles");
        readAhead = true;
    }

    private volatile long[] advice = new long[3];
    public synchronized long advisedBytes() { return advice[0]; }
    public synchronized long adviceErrors() { return advice[1]; }

    private int batches;
    private int batched;

    public synchronized int batchCount() { return batches; }
    public synchronized int batchFiles() { return batched; }

    synchronized boolean canBatchRestore() {
        return pages != null && loaderPages != null && retained.isEmpty() && protectedCopies.isEmpty() &&
            trusted.isEmpty() && installed == null;
    }

    synchronized void acquireBatch(File base, List<String> nodes, Map<String, String> sources,
                                   Map<String, String> sums) throws IOException {
        int n = nodes.size();
        if (closed || active != null || n == 0 || files.size() + n > 129 || installed != null)
            throw new IOException("Invalid ELF verification batch");
        String[] pathsToOpen = new String[n];
        String[] hashes = new String[n];
        long[] sizes = new long[n];
        String prefix = base.getPath() + "/";
        for (int i = 0; i < n; i++) {
            String node = nodes.get(i);
            if (files.containsKey(node)) throw new IOException("Duplicate ELF descriptor");
            pathsToOpen[i] = new File(base, sources.get(node)).getPath();
            if (!pathsToOpen[i].startsWith(prefix)) throw new IOException("Redirected ELF source");
            hashes[i] = sums.get(node);
        }
        long start = System.nanoTime();
        int[] fds = FileIntegrity.verifyBatchUnder(prefix, pathsToOpen, hashes, sizes, Runtime.getRuntime().availableProcessors());
        try {
            for (int i = 0; i < n; i++) {
                String node = nodes.get(i);
                ParcelFileDescriptor input = ParcelFileDescriptor.adoptFd(fds[i]);
                fds[i] = -1;
                files.put(node, input);
                lengths.put(node, sizes[i]);
                String actual = pathsToOpen[i];
                if (actual == null) {
                    try {
                        actual = Os.readlink("/proc/self/fd/" + input.getFd());
                    } catch (ErrnoException e) {
                        throw new IOException("Unreadable ELF descriptor path", e);
                    }
                }
                if (!actual.startsWith(prefix)) throw new IOException("Redirected ELF source");
                paths.put(node, new File(actual));
            }
            batches++;
            batched += n;
            long total = 0;
            for (long length : sizes) total += length;
            android.util.Log.d("ElfCold", "rehash_nodes=" + n + " rehash_bytes=" + total +
                " rehash_us=" + (System.nanoTime()-start)/1000);
        } finally {
            for (int fd : fds) if (fd >= 0) ParcelFileDescriptor.adoptFd(fd).close();
        }
    }

    static byte[] encodeTable(Map<String, String> catalog) throws IOException {
        StringBuilder table = new StringBuilder(catalog.size() * 128);
        for (Map.Entry<String, String> item : catalog.entrySet()) {
            String key = item.getKey(), hash = item.getValue();
            if (hash.length() != 64 || key.isEmpty() || key.length() >= 4096 || key.indexOf('\n') >= 0 ||
                    hash.indexOf('\n') >= 0 || table.length() > (32 << 20)) throw new IOException("Invalid ELF record");
            if (table.length() != 0) table.append('\n');
            table.append(hash).append('\t').append(key);
        }
        return table.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8);
    }

    synchronized String[] discover(File base, Set<String> initial, Map<String, String> plugins, Arm64Engine.UbuntuCatalog snapshot) throws IOException {
        if (closed || active != null || installed != null || files.size() != 2 ||
            !files.containsKey("@") || !files.containsKey(LOADER)) throw new IOException("Invalid ELF discovery state");
        long[] sizes = new long[127];
        String[] rows = new String[3 * sizes.length];
        long start = System.nanoTime();
        byte[] encoded = snapshot.encodedTable();
        long built = System.nanoTime();
        String[] roots = initial.toArray(new String[0]);
        for (int i = 0; i < roots.length; i++) roots[i] = plugins.getOrDefault(roots[i], roots[i]);
        long[] cost = new long[6];
        int[] fds = FileIntegrity.resolveLibraries(base.getPath(), roots,
            encoded, snapshot.catalogSize(), rows, sizes, Runtime.getRuntime().availableProcessors(), cost);
        long resolved = System.nanoTime();
        try {
            for (int i = 0; i < fds.length; i++) {
                String name = rows[3 * i];
                if (files.containsKey(name)) throw new IOException("Duplicate ELF descriptor");
                ParcelFileDescriptor input = ParcelFileDescriptor.adoptFd(fds[i]);
                fds[i] = -1;
                files.put(name, input);
                lengths.put(name, sizes[i]);
                paths.put(name, new File(base, rows[3 * i + 1]));
                String measurement = FileIntegrity.measurement(input);
                if (measurement != null) measurements.put(name, measurement);
            }
            batches++;
            batched += fds.length;
            android.util.Log.d("ElfCold", "catalog_rows=" + snapshot.catalogSize() + " table_us=" + (built-start)/1000 +
                " native_us=" + (resolved-built)/1000 + " adopt_us=" + (System.nanoTime()-resolved)/1000 +
                " worker_read_us=" + cost[0] + " worker_hash_us=" + cost[1] +
                " worker_pin_us=" + cost[2] + " worker_bytes=" + cost[3] + " mapped_bytes=" + cost[4] + " opened_first=" + cost[5]);
            return java.util.Arrays.copyOf(rows, 3 * fds.length);
        } finally {
            for (int fd : fds) if (fd >= 0) ParcelFileDescriptor.adoptFd(fd).close();
        }
    }

    private byte[] objectIds;

    public synchronized void requireInstalledIdentities(byte[] identities) throws IOException {
        if (closed || installed == null || active != null || !files.isEmpty() || pending != null ||
            objectIds != null || layout == null || identities.length != (layout.length / 3) * 64)
            throw new IOException("Invalid installed identity set");
        objectIds = identities.clone();
    }

    private static final int WIDTH = 6;
    private final List<ParcelFileDescriptor> packets = new ArrayList<>(2);
    private List<String> grouped;

    private static final class Group implements Closeable {
        final int[] fds;
        final List<ParcelFileDescriptor> borrowed = new ArrayList<>();

        Group(int socket, int count) throws IOException {
            fds = FileIntegrity.takeObjects(socket, count);
        }

        ParcelFileDescriptor take(int i) {
            ParcelFileDescriptor fd = ParcelFileDescriptor.adoptFd(fds[i]);
            fds[i] = -1;
            return fd;
        }

        public void close() throws IOException {
            IOException failure = null;
            for (int i = 0; i < fds.length; i++) if (fds[i] >= 0) borrowed.add(take(i));
            for (ParcelFileDescriptor fd : borrowed) {
                try { fd.close(); }
                catch (IOException e) {
                    if (failure == null) failure = e;
                    else failure.addSuppressed(e);
                }
            }
            if (failure != null) throw failure;
        }
    }

    private static boolean orderedNames(List<String> names) {
        if (names.size() < 2 || !names.get(0).equals("@") || !names.get(1).equals(LOADER)) return false;
        for (int i = 3; i < names.size(); i++)
            if (names.get(i - 1).compareTo(names.get(i)) >= 0) return false;
        return true;
    }

    private static final class Batch {
        final byte[] hashes;
        final java.util.concurrent.FutureTask<int[]> task;
        long elapsed;

        final List<String> original, sorted;
        final int[] plan;
        final boolean ordered;

        Batch(Map<String, String> graph, byte[] hashes, File directory, int[] layout, byte[] identities,
              boolean readAhead, long[] advice, boolean compact) {
            this.hashes = hashes;
            original = new ArrayList<>(graph.keySet());
            sorted = compact ? new ArrayList<>(original) : null;
            ordered = compact && orderedNames(sorted);
            boolean reorder = compact && !ordered;
            plan = reorder ? new int[layout.length] : layout;
            byte[] names = reorder ? new byte[hashes.length] : hashes;
            byte[] proof = reorder ? new byte[identities.length] : identities;
            if (reorder) {
                Collections.sort(sorted.subList(2, sorted.size()));
                Map<String, Integer> index = new HashMap<>();
                for (int i = 0; i < sorted.size(); i++) index.put(sorted.get(i), i);
                int i = 0;
                for (String node : graph.keySet()) {
                    int to = index.get(node);
                    System.arraycopy(layout, i * 3, plan, to * 3, 3);
                    System.arraycopy(hashes, i * 64, names, to * 64, 64);
                    System.arraycopy(identities, i * 64, proof, to * 64, 64);
                    i++;
                }
            }
            task = new java.util.concurrent.FutureTask<>(() -> {
                long start = System.nanoTime();
                int[] fds = FileIntegrity.openObjects(directory.getPath(), names, plan, proof, readAhead, advice, compact ? WIDTH : 0);
                elapsed = System.nanoTime() - start;
                return fds;
            });
        }

        int[] await() throws IOException {
            boolean interrupted = false;
            try {
                for (;;) {
                    try {
                        return task.get();
                    } catch (InterruptedException e) {
                        interrupted = true;
                    } catch (java.util.concurrent.ExecutionException e) {
                        if (e.getCause() instanceof IOException) throw (IOException)e.getCause();
                        throw new IOException("Cannot open installed objects", e.getCause());
                    }
                }
            } finally {
                if (interrupted) Thread.currentThread().interrupt();
            }
        }
    }

    private Batch pending;

    public synchronized void prepareInstalled(Map<String, String> graph) throws IOException {
        if (closed || installed == null || active != null || !files.isEmpty() || pending != null ||
            layout == null || graph.size() * 3 != layout.length) throw new IOException("Invalid installed batch");
        StringBuilder hashes = new StringBuilder(graph.size() * 64);
        for (String row : graph.values()) {
            if (row.length() < 64) throw new IOException("Missing installed digest");
            hashes.append(row, 0, 64);
        }
        Batch batch = new Batch(graph, hashes.toString().getBytes(java.nio.charset.StandardCharsets.US_ASCII),
            installed, layout, objectIds, readAhead, advice, background && objectIds != null && graph.size() >= 24);
        new Thread(batch.task, "ELF objects").start();
        pending = batch;
    }

    synchronized void acquireInstalled(Map<String, String> sums) throws IOException {
        if (closed || installed == null || !files.isEmpty() || sums.isEmpty() || sums.size() > 129)
            throw new IOException("Invalid installed ELF set");
        List<String> nodes = new ArrayList<>(sums.keySet());
        if (layout != null && (nodes.size() < 2 || !"@".equals(nodes.get(0)) || !LOADER.equals(nodes.get(1)) ||
                layout.length != nodes.size() * 3)) throw new IOException("Inconsistent package layout");
        StringBuilder hashes = new StringBuilder(nodes.size() * 64);
        for (String node : nodes) {
            String hash = sums.get(node);
            if (hash.length() != 64) throw new IOException("Invalid package digest");
            hashes.append(hash);
        }
        long start = System.nanoTime();
        byte[] expected = hashes.toString().getBytes(java.nio.charset.StandardCharsets.US_ASCII);
        Batch batch = pending;
        pending = null;
        int[] fds = batch == null ? FileIntegrity.openInstalled(installed.getPath(), expected, layout, objectIds, readAhead, advice)
                                  : batch.await();
        long opened = System.nanoTime();
        try {
            if (batch != null && (!java.util.Arrays.equals(expected, batch.hashes) || !nodes.equals(batch.original)))
                throw new IOException("Changed installed digest order");
            if (batch != null && batch.sorted != null) {
                grouped = batch.sorted;
                layout = batch.plan;
                nodes = grouped;
                if (fds.length != 4)
                    throw new IOException("Missing installed descriptor groups");
            }
            int[] borrowed = background ? fds.clone() : null;
            for (int i = 0; i < fds.length; i++) {
                ParcelFileDescriptor input = ParcelFileDescriptor.adoptFd(fds[i]);
                fds[i] = -1;
                if (grouped != null && i >= 2) packets.add(input);
                else files.put(nodes.get(i), input);
            }
            if (layout != null) for (int i = 0; i < nodes.size(); i++) lengths.put(nodes.get(i), (long)layout[i*3]);
            if (borrowed != null) warmInstalled(borrowed);
            android.util.Log.d("ElfCold", "installed_fds=" + nodes.size() + " planned=" + (layout != null) +
                " ordered_pack=" + (batch != null && batch.ordered) + " identities=" + (objectIds == null ? 0 : nodes.size()) + " open_batch_us=" + (batch == null ? opened-start : batch.elapsed)/1000 +
                " parent_fds=" + fds.length + " fd_queues=" + packets.size() +
                " batch_wait_us=" + (opened-start)/1000 + " capacity_us=" + capacityMicros + " overlapped=" + (batch != null) + " handoff_us=" + (System.nanoTime()-opened)/1000);
        } finally {
            for (int fd : fds) if (fd >= 0) ParcelFileDescriptor.adoptFd(fd).close();
        }
    }

    private File sealedDirectory;
    private Map<String, String> protectedCopies = Collections.emptyMap();

    public synchronized Map<String, String> protectLibraries(File parent) throws IOException {
        if (closed || active == null) throw new IOException("No active ELF");
        if (FileIntegrity.unavailable()) return Collections.emptyMap();
        Map<String, String> result = SealedLibraries.create(parent, files, active);
        checkHeld();
        return result;
    }

    public synchronized Map<String, Long> verifiedSizes() {
        if (installed != null && lengths.isEmpty())
            for (Map.Entry<String, ParcelFileDescriptor> row : files.entrySet())
                lengths.put(row.getKey(), row.getValue().getStatSize());
        return new HashMap<>(lengths);
    }

    public synchronized void useProtectedLibraries(File parent, Map<String, String> copies) throws IOException {
        if (closed || installed != null || !files.isEmpty())
            throw new IOException("Invalid sealed library catalog");
        for (String digest : copies.values()) {
            if (!UbuntuProgram.DIGEST.matcher(digest).matches()) throw new IOException("Invalid verity digest");
        }
        sealedDirectory = SealedLibraries.directory(parent);
        protectedCopies = new HashMap<>(copies);
    }
    private int leasedHits;
    private Map<String, ParcelFileDescriptor> retained = Collections.emptyMap();
    private byte[] loaderPages;

    public synchronized int verifiedByLease() {
        return leasedHits;
    }

    public synchronized List<ParcelFileDescriptor> grant() throws IOException {
        checkHeld();
        if (grouped != null && files.size() != grouped.size()) {
            try {
                for (int i = 2; i < grouped.size(); i += WIDTH) {
                    try (Group group = packet(i)) {
                        for (int k = 0; k < group.fds.length; k++) {
                            ParcelFileDescriptor fd = group.take(k);
                            files.put(grouped.get(i + k), fd);
                            ordered.add(fd.getFileDescriptor());
                        }
                    }
                }
            } catch (IOException error) {
                close();
                throw error;
            }
        }
        List<ParcelFileDescriptor> result = new ArrayList<>();
        for (String key : new java.util.TreeSet<>(files.keySet())) result.add(files.get(key));
        return result;
    }

    public synchronized void borrow(Set<String> nodes, List<ParcelFileDescriptor> leases) throws IOException {
        if (!retained.isEmpty() || !files.isEmpty() || closed || leases.size() != nodes.size())
            throw new IOException("Invalid lease batch");
        Map<String, ParcelFileDescriptor> references = new HashMap<>();
        int index = 0;
        for (String key : new java.util.TreeSet<>(nodes)) references.put(key, leases.get(index++));
        retained = references;
    }

    public static boolean validLease(ParcelFileDescriptor source) {
        try {
            checkLease(source.getFileDescriptor());
            return true;
        } catch (ErrnoException | IOException e) {
            return false;
        }
    }

    private boolean continuous(String name, StructStat current, FileDescriptor fd) throws ErrnoException, IOException {
        ParcelFileDescriptor prior = retained.get(name);
        if (prior == null) return false;
        StructStat old = Os.fstat(prior.getFileDescriptor());
        if (old.st_dev != current.st_dev || old.st_ino != current.st_ino || old.st_size != current.st_size ||
                !validLease(prior)) return false;
        checkLease(fd);
        return true;
    }

    public synchronized int verifiedByKernel() {
        return verityHits;
    }

    void restoreMeasurements(Map<String, String> authenticated) {
        trusted = new HashMap<>(authenticated);
    }

    private final List<FileDescriptor> ordered = new ArrayList<>();
    private final Map<String, Integer> modules = new HashMap<>();
    private UbuntuProgram active;
    private boolean closed;

    public static final class Unsupported extends IOException {
        Unsupported(ErrnoException error) {
            super("Read leases unavailable", error);
        }
    }
    private String installation;

    private static void checkLease(FileDescriptor fd) throws ErrnoException, IOException {
        if (Os.fcntlInt(fd, GET_LEASE, 0) != OsConstants.F_RDLCK)
            throw new IOException("ELF source is being modified");
    }

    Set<String> acquire(File source, File target, String expected, boolean executable,
                        List<String> search, boolean inspect) throws IOException {
        String name = executable ? "@" : target.getName();
        String copy = inspect ? null : protectedCopies.get(name);
        if (copy != null) {
            File object = SealedLibraries.object(sealedDirectory, expected);
            if (java.nio.file.Files.notExists(object.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS)) {
                copy = null;
            } else {
                if (!object.equals(object.getCanonicalFile())) throw new IOException("Redirected sealed library");
                source = object;
            }
        }
        ParcelFileDescriptor held = null;
        try {
            FileDescriptor fd = Os.open(source.getPath(), OsConstants.O_RDONLY | OsConstants.O_NOFOLLOW |
                OsConstants.O_CLOEXEC | OsConstants.O_NONBLOCK, 0);
            try {
                StructStat before = Os.fstat(fd);
                if (before.st_uid != Os.getuid() || !OsConstants.S_ISREG(before.st_mode) ||
                    before.st_size <= 0 || before.st_size > 512L << 20) throw new IOException("Invalid local ELF source");
                try {
                    Os.fcntlInt(fd, SET_LEASE, OsConstants.F_RDLCK);
                } catch (ErrnoException e) {
                    if (e.errno == OsConstants.EOPNOTSUPP || e.errno == OsConstants.EINVAL ||
                        e.errno == OsConstants.ENOSYS || e.errno == OsConstants.EACCES ||
                        e.errno == OsConstants.EPERM) throw new Unsupported(e);
                    throw e;
                }
                Os.fcntlInt(fd, OsConstants.F_SETOWN, 0);
                held = ParcelFileDescriptor.dup(fd);
                String prior = inspect ? null : (copy != null ? copy : trusted.get(name));
                String measurement = inspect || prior != null ? FileIntegrity.measurement(held) : null;
                boolean loader = name.equals(LOADER);
                boolean makePages = (executable && (inspect || pages == null)) || (loader && (inspect || loaderPages == null));
                byte[] blocks = makePages ? new byte[(int)((before.st_size + 16383) / 16384) * 32] : null;
                if (prior != null && !prior.equals(measurement))
                    throw new IOException("Ubuntu fs-verity measurement mismatch");
                boolean continuous = !makePages && !inspect && prior == null && continuous(name, before, fd);
                if ((makePages || (prior == null && !continuous)) &&
                    !FileIntegrity.matches(held, before.st_size, expected, blocks))
                    throw new IOException("Ubuntu ELF digest mismatch");
                Set<String> needed = inspect ? FileIntegrity.inspect(held, target.getName(), executable, search)
                    : Collections.emptySet();
                StructStat after = Os.lstat(source.getPath());
                checkLease(fd);
                if (after.st_dev != before.st_dev || after.st_ino != before.st_ino ||
                    after.st_mode != before.st_mode || after.st_size != before.st_size)
                    throw new IOException("ELF source changed during verification");
                synchronized (this) {
                    if (closed || files.size() >= 129 || files.containsKey(name))
                        throw new IOException("Invalid ELF handle set");
                    if (measurement != null) measurements.put(name, measurement);
                    if (prior != null && !makePages) ++verityHits;
                    if (continuous) ++leasedHits;
                    if (executable && makePages) pages = blocks;
                    if (loader && makePages) loaderPages = blocks;
                    lengths.put(name, before.st_size);
                    paths.put(name, source);
                    files.put(name, held);
                    held = null;
                }
                return needed;
            } finally {
                Os.close(fd);
            }
        } catch (ErrnoException e) {
            throw new IOException("Cannot pin Ubuntu ELF " + name + ": " + e.getMessage(), e);
        } finally {
            if (held != null) held.close();
        }
    }

    static final class Links implements AutoCloseable {
        final String directory;
        final String[] aliases;
        final List<String> names;
        private final java.util.concurrent.FutureTask<Boolean> ready;
        private long elapsed;
        private final boolean parallel;
        private boolean reused;

        Links(File libs, Set<String> dependencies, boolean parallel, boolean installed) {
            this(libs, dependencies, parallel, installed, null);
        }

        Links(File libs, Set<String> dependencies, boolean parallel, boolean installed, List<String> grouped) {
            this.parallel = parallel;
            directory = libs.getPath();
            if (grouped != null) {
                if (!orderedNames(grouped) || dependencies.size() + 1 != grouped.size() ||
                        !dependencies.containsAll(grouped.subList(1, grouped.size())))
                    throw new IllegalArgumentException("Invalid ELF alias order");
                names = grouped;
                aliases = grouped.subList(2, grouped.size()).toArray(new String[0]);
            } else {
                names = new ArrayList<>(dependencies);
                names.remove("@");
                names.remove(LOADER);
                Collections.sort(names);
                aliases = names.toArray(new String[0]);
                names.add(0, LOADER);
                names.add(0, "@");
            }
            ready = new java.util.concurrent.FutureTask<>(() -> {
                long start = System.nanoTime();
                reused = installed && aliases.length != 0 && FileIntegrity.descriptorAliases(directory, aliases, BASE + 2, false);
                boolean result = reused || aliases.length == 0 || FileIntegrity.descriptorAliases(directory, aliases, BASE + 2, true);
                elapsed = (System.nanoTime() - start) / 1000;
                return result;
            });
            if (parallel) new Thread(ready, "ELF links").start();
            else ready.run();
        }

        boolean await() throws IOException {
            boolean interrupted = false;
            try {
                for (;;) {
                    try {
                        return ready.get();
                    } catch (InterruptedException e) {
                        interrupted = true;
                    } catch (java.util.concurrent.ExecutionException e) {
                        throw new IOException("Cannot prepare ELF links", e.getCause());
                    }
                }
            } finally {
                if (interrupted) Thread.currentThread().interrupt();
            }
        }

        public void close() throws IOException {
            if (!ready.isDone()) await();
        }
    }

    synchronized UbuntuProgram bind(UbuntuProgram program, File libs) throws IOException {
        return bind(program, libs, null);
    }

    synchronized UbuntuProgram bind(UbuntuProgram program, File libs, Links prepared) throws IOException {
        Set<String> held = grouped == null ? files.keySet() : lengths.keySet();
        if (closed || installation != null || !held.equals(program.graph.keySet()) ||
            !files.containsKey("@") || !files.containsKey(LOADER)) throw new IOException("Incomplete ELF handles");
        Links links = prepared == null ? new Links(libs, program.dependencies, false, installed != null, grouped) : prepared;
        List<String> names = links.names;
        if (!links.directory.equals(libs.getPath()) || names.size() != held.size() || !held.containsAll(names) ||
            (grouped != null && !grouped.equals(names)))
            throw new IOException("Mismatched ELF link plan");
        aliasDirectory = links.directory;
        aliasNames = links.aliases;
        long waiting = System.nanoTime();
        boolean linked = links.await();
        long wait = (System.nanoTime() - waiting) / 1000;
        if (installed != null && !linked) throw new IOException("Redirected installed ELF binding");
        if (linked && links.parallel && aliasNames.length > 0 &&
            !FileIntegrity.descriptorAliases(aliasDirectory, aliasNames, BASE + 2, false))
            throw new IOException("ELF descriptor links changed during verification");
        for (int index = 0; index < names.size(); index++) {
            String name = names.get(index);
            if (index >= 2) {
                if (!linked) {
                    File target = moduleFile(name);
                    File alias = descriptor(index);
                    if (!FileIntegrity.descriptorAlias(alias.getPath(), target.getPath())) UbuntuProgram.publishLink(alias, target);
                }
                modules.put(program.sources.get(name), index);
            }
            if (grouped == null || index < 2) ordered.add(files.get(name).getFileDescriptor());
        }
        if (!linked) checkBindings();
        android.util.Log.d("ElfCold", "bound_aliases=" + aliasNames.length + " batched_links=" + linked +
            " links_reused=" + links.reused + " links_parallel=" + links.parallel + " links_us=" + links.elapsed + " links_wait_us=" + wait);
        order = names;
        program.recordMeasurements(measurements);
        active = program;
        installation = program.installationId();
        program.descriptorCount = names.size();
        return program;
    }

    private byte[] pages;

    public synchronized void setLoaderPages(byte[] table) {
        loaderPages = table.clone();
    }

    public synchronized byte[] loaderPages() {
        return loaderPages == null ? null : loaderPages.clone();
    }

    public synchronized void setEntryPages(byte[] table) {
        pages = table.clone();
    }

    public synchronized byte[] entryPages() {
        return pages == null ? null : pages.clone();
    }

    public synchronized ParcelFileDescriptor entry() throws IOException {
        if (closed || active == null) throw new IOException("No active ELF");
        checkHeld();
        return ParcelFileDescriptor.dup(ordered.get(0));
    }

    public synchronized void checkHeld() throws IOException {
        if (closed || active == null) throw new IOException("No active ELF");
        try {
            if (installed == null) for (FileDescriptor fd : ordered) checkLease(fd);
        } catch (ErrnoException e) {
            throw new IOException("Cannot confirm ELF leases", e);
        }
    }

    public synchronized UbuntuProgram renewInto(ElfHandles target) throws IOException {
        if (installed != null || target == this || target.closed || target.active != null || !target.files.isEmpty())
            throw new IOException("Invalid ELF recipient");
        if (closed || active == null || order == null || !paths.keySet().equals(files.keySet()) ||
                target.installed != null || !target.protectedCopies.isEmpty()) throw new IOException("Invalid lease set");
        int n = order.size();
        String[] names = new String[n];
        int[] previous = new int[n];
        for (int i = 0; i < n; i++) {
            names[i] = paths.get(order.get(i)).getPath();
            previous[i] = files.get(order.get(i)).getFd();
        }
        int[] fds = FileIntegrity.renewLeases(previous, names);
        if (fds == null) throw new IOException("Cannot renew verified ELF");
        boolean complete = false;
        try {
            for (int i = 0; i < n; i++) {
                ParcelFileDescriptor input = ParcelFileDescriptor.adoptFd(fds[i]);
                fds[i] = -1;
                target.files.put(order.get(i), input);
            }
            target.leasedHits = n;
            target.lengths.putAll(lengths);
            target.paths.putAll(paths);
            target.aliasDirectory = aliasDirectory;
            target.aliasNames = aliasNames;
            target.modules.putAll(modules);
            target.measurements.putAll(measurements);
            target.installation = installation;
            target.pages = pages;
            target.loaderPages = loaderPages;
            target.active = active;
            for (String key : order) target.ordered.add(target.files.get(key).getFileDescriptor());
            target.order = order;
            target.checkHeld();
            target.checkBindings();
            complete = true;
            return active;
        } finally {
            for (int fd : fds) if (fd >= 0) ParcelFileDescriptor.adoptFd(fd).close();
            if (!complete) target.close();
        }
    }

    private String aliasDirectory;
    private String[] aliasNames;
    private List<String> order;

    private void checkBindings() throws IOException {
        if (aliasNames == null || aliasNames.length + 2 != (grouped == null ? ordered.size() : grouped.size()) ||
            (aliasNames.length > 0 && !FileIntegrity.descriptorAliases(aliasDirectory, aliasNames, BASE + 2, false)))
            throw new IOException("Redirected ELF descriptor batch");
    }

    synchronized Set<String> preloaded(String id, Map<String, String> catalog) throws IOException {
        if (installation == null || !installation.startsWith(id + "/")) return Collections.emptySet();
        for (Map.Entry<String, String> row : active.sources.entrySet()) {
            if (!active.graph.get(row.getKey()).substring(0, 64).equals(catalog.get(row.getValue())))
                throw new IOException("Ubuntu module catalog changed");
        }
        return active.dependencies;
    }

    private File moduleFile(String name) {
        return new File(aliasDirectory, name.equals("libqxcb.so") ? "platforms/" + name : name);
    }

    private static File descriptor(int index) {
        return new File("/proc/self/fd/" + (BASE + index));
    }

    public synchronized String module(String id, String path) throws IOException {
        Integer index = modules.get(path);
        if (index == null || installation == null || !installation.startsWith(id + "/")) return null;
        File module = moduleFile(aliasNames[index - 2]);
        if (!UbuntuProgram.linked(descriptor(index), module)) throw new IOException("Redirected ELF alias");
        return module.getPath();
    }

    public synchronized ElfProcess startVerified(ProcessBuilder source, File output) throws IOException {
        ProcessBuilder copy = new ProcessBuilder(new ArrayList<>(source.command())).directory(source.directory());
        copy.environment().clear();
        copy.environment().putAll(source.environment());
        if (closed || active == null || pages == null || loaderPages == null || !active.matchesLaunch(copy) ||
                !Integer.toString(order.size()).equals(copy.environment().get("ALR_FD_COUNT")))
            throw new IOException("Command does not match authenticated ELF");
        return new ElfProcess(copy, output);
    }

    public void send(LocalSocket socket, String id) throws IOException {
        transmit(socket, id, false);
    }

    public int[] sendVerified(LocalSocket socket, String id) throws IOException {
        return transmit(socket, id, true);
    }

    private Group packet(int start) throws IOException {
        return new Group(packets.get(0).getFd(), Math.min(WIDTH, grouped.size() - start));
    }

    private void sendBlock(LocalSocket socket, int start, FileDescriptor[] block) throws IOException {
        socket.setFileDescriptorsForSend(block);
        try {
            socket.getOutputStream().write(block.length | (installed == null ? 0 : 128));
        } finally {
            socket.setFileDescriptorsForSend(null);
        }
        if (installed != null) {
            StringBuilder names = new StringBuilder(block.length * 64);
            for (int k = 0; k < block.length; k++) names.append(active.graph.get(order.get(start + k)), 0, 64);
            socket.getOutputStream().write(names.toString().getBytes(java.nio.charset.StandardCharsets.US_ASCII));
        }
    }

    private synchronized int[] transmit(LocalSocket socket, String id, boolean paged) throws IOException {
        if (closed || !id.equals(installation)) throw new IOException("No matching verified ELF handles");
        try {
            checkBindings();
            if (installed == null) for (FileDescriptor fd : ordered) checkLease(fd);
            if (paged && (pages == null || loaderPages == null ||
                    pages.length != ((files.get("@").getStatSize() + 16383) / 16384) * 32 ||
                    loaderPages.length != ((files.get(LOADER).getStatSize() + 16383) / 16384) * 32))
                throw new IOException("Invalid executable page table");
            if (installed != null && !paged) throw new IOException("Package requires page verification");
            for (int i = 0; i < ordered.size(); i += 16) {
                FileDescriptor[] block = ordered.subList(i, Math.min(i + 16, ordered.size())).toArray(new FileDescriptor[0]);
                sendBlock(socket, i, block);
            }
            if (grouped != null && ordered.size() == 2) for (int i = 2; i < grouped.size(); i += WIDTH) {
                try (Group group = packet(i)) {
                    FileDescriptor[] block = new FileDescriptor[group.fds.length];
                    for (int k = 0; k < block.length; k++) {
                        ParcelFileDescriptor fd = group.take(k);
                        group.borrowed.add(fd);
                        block[k] = fd.getFileDescriptor();
                    }
                    sendBlock(socket, i, block);
                }
            }
            if (!paged) return null;
            socket.getOutputStream().write(pages);
            socket.getOutputStream().write(loaderPages);
            java.io.DataInputStream response = new java.io.DataInputStream(socket.getInputStream());
            int total = response.readInt();
            int code = response.readInt();
            if (total != (pages.length + loaderPages.length) / 32 || code <= 0 || code > total)
                throw new IOException("Invalid ELF verification report");
            return new int[] {total, code};
        } catch (ErrnoException error) {
            throw new IOException("Cannot confirm ELF leases", error);
        } finally {
            close();
        }
    }

    @Override public synchronized void close() throws IOException {
        closed = true;
        awaitReader();
        IOException failure = null;
        if (pending != null) {
            Batch batch = pending;
            pending = null;
            try {
                for (int fd : batch.await()) {
                    try {
                        ParcelFileDescriptor.adoptFd(fd).close();
                    } catch (IOException e) {
                        if (failure == null) failure = e;
                        else failure.addSuppressed(e);
                    }
                }
            } catch (IOException e) {
                failure = e;
            }
        }
        for (ParcelFileDescriptor file : packets) {
            try { file.close(); }
            catch (IOException e) {
                if (failure == null) failure = e;
                else failure.addSuppressed(e);
            }
        }
        packets.clear();
        for (ParcelFileDescriptor file : files.values()) {
            try {
                file.close();
            } catch (IOException e) {
                if (failure == null) failure = e;
                else failure.addSuppressed(e);
            }
        }
        files.clear();
        ordered.clear();
        if (failure != null) throw failure;
    }
}
