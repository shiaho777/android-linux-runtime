package org.andmx.runtime;

import android.content.Context;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Set;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.ExecutorCompletionService;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.ExecutionException;

public final class Arm64Engine {
    private final File directory;
    private final File objects;
    private final PackageObjects packaged;
    private final ElfHandles handles;
    private final Map<String, String[]> programs = new LinkedHashMap<>();
    private final File entry;
    private final File lib;

    public enum Tool {
        JQ, ICONV
    }

    public Arm64Engine(Context app) throws IOException {
        this(app, null);
    }

    public Arm64Engine(Context app, ElfHandles handles) throws IOException {
        this(app, handles, false);
    }

    public static Arm64Engine descriptorLaunch(Context app, ElfHandles handles) throws IOException {
        return new Arm64Engine(app, java.util.Objects.requireNonNull(handles), true);
    }

    private static final java.util.regex.Pattern MANIFEST_NAME = java.util.regex.Pattern.compile("[A-Za-z0-9_+][A-Za-z0-9_.+-]*");
    private static final java.util.regex.Pattern LIB_FILE = java.util.regex.Pattern.compile("libalr_[a-z0-9_]+[.]so");

    private Arm64Engine(Context app, ElfHandles handles, boolean direct) throws IOException {
        this.handles = handles;
        lib = new File(app.getApplicationInfo().nativeLibraryDir);
        packaged = new PackageObjects(lib);
        directory = new File(app.getNoBackupFilesDir(), "arm64/" + lib.getParentFile().getParentFile().getName());
        Files.createDirectories(directory.toPath());
        objects = privateFolder(directory, "objects");
        entry = new File(lib, "libalr_entry.so");
        if (!entry.canExecute()) throw new IOException("Missing packaged ARM64 entry");
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(
                app.getAssets().open("linux-runtime/arm64.tsv"), StandardCharsets.US_ASCII))) {
            String line;
            while ((line = reader.readLine()) != null) {
                String[] fields = line.split("\t");
                if (fields.length < 3 || !MANIFEST_NAME.matcher(fields[1]).matches())
                    throw new IOException("Invalid ARM64 manifest");
                File image = installed(fields[2]);
                if ("library".equals(fields[0]) && fields.length == 3) {
                    if (!direct || fields[1].equals("libgcompat.so.0")) link(image, fields[1]);
                } else if ("program".equals(fields[0]) && fields.length == 5) {
                    String loader = fields[3].equals("-") ? "-" : installed(fields[3]).getAbsolutePath();
                    if (programs.put(fields[1], new String[]{image.getAbsolutePath(), loader, fields[4]}) != null)
                        throw new IOException("Duplicate ARM64 program");
                } else throw new IOException("Unexpected ARM64 manifest record");
            }
        }
    }

    private File installed(String name) throws IOException {
        File source = new File(lib, name);
        if (!LIB_FILE.matcher(name).matches() || !source.isFile()) throw new IOException("Invalid packaged ELF " + name);
        return source;
    }

    private static File privateFolder(File parent, String leaf) throws IOException {
        Path path = parent.toPath().resolve(leaf);
        if (!Files.isDirectory(path, LinkOption.NOFOLLOW_LINKS)) {
            try {
                Files.createDirectory(path);
            } catch (java.nio.file.FileAlreadyExistsException e) {
                if (!Files.isDirectory(path, LinkOption.NOFOLLOW_LINKS)) throw new IOException("Installation path redirected", e);
            }
        }
        return path.toFile();
    }

    public static void enrollBindings(Context app, String digest, Map<String, String> records) throws IOException {
        if (!digest.matches("[0-9a-f]{64}") || records.size() < 2 || records.size() > 129)
            throw new IOException("Invalid binding plan");
        Map<String, String> graph = new LinkedHashMap<>();
        for (Map.Entry<String, String> row : records.entrySet()) {
            int column = row.getValue().indexOf('\t');
            if (column < 64) throw new IOException("Missing binding source");
            graph.put(row.getKey(), row.getValue().substring(0, column));
        }
        if (!FileIntegrity.validGraph(graph.keySet().toArray(new String[0]), graph.values().toArray(new String[0])))
            throw new IOException("Invalid binding graph");
        String build = new File(app.getApplicationInfo().nativeLibraryDir).getParentFile().getParentFile().getName();
        File base = privateFolder(privateFolder(app.getNoBackupFilesDir().getCanonicalFile(), "arm64"), build);
        File folder = privateFolder(privateFolder(base, "installed"), digest);
        File libs = privateFolder(folder, "lib");
        if (graph.containsKey("libqxcb.so")) privateFolder(libs, "platforms");
        try (ElfHandles.Links links = new ElfHandles.Links(libs, graph.keySet(), false, true)) {
            if (!links.await()) throw new IOException("Cannot enroll installed ELF links");
        }
    }

    private File installation(String name, String digest) throws IOException {
        if (!name.matches("[a-zA-Z0-9_+][a-zA-Z0-9_+.-]{0,126}") || digest == null || !digest.matches("[0-9a-f]{64}"))
            throw new IllegalArgumentException("Invalid installation request");
        if (!new File(directory, "libgcompat.so.0").isFile()) throw new IOException("Missing Ubuntu compatibility layer");
        File destination = privateFolder(privateFolder(directory, "installed"), digest);
        return new File(destination, name);
    }

    public UbuntuProgram installUbuntu(String name, java.io.InputStream input, String sha256) throws IOException {
        File image = installation(name, sha256);
        UbuntuProgram.copy(input, image, sha256, true);
        return new UbuntuProgram(installed("libalr_musl.so"), directory, image);
    }

    public static final class UbuntuCatalog {
        private static boolean validDigest(String value) {
            if (value == null || value.length() != 64) return false;
            for (int i = 0; i < 64; ++i) {
                char c = value.charAt(i);
                if ((c < '0' || c > '9') && (c < 'a' || c > 'f')) return false;
            }
            return true;
        }

        private static final java.util.regex.Pattern PATH = java.util.regex.Pattern.compile("[A-Za-z0-9_+./-]+");
        private final Map<String, String> files;
        private final byte[] identity;
        private final ElfOrder order;
        private final ArchiveVerifier verifier;
        private final java.util.concurrent.FutureTask<byte[]> encoding =
            new java.util.concurrent.FutureTask<>(this::encode);

        private byte[] encode() throws IOException {
            return ElfHandles.encodeTable(files);
        }

        int catalogSize() {
            return files.size();
        }

        byte[] encodedTable() throws IOException {
            encoding.run();
            try {
                return encoding.get();
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                throw new IOException("Interrupted encoding Ubuntu catalog", e);
            } catch (ExecutionException e) {
                throw new IOException("Cannot encode Ubuntu catalog", e.getCause());
            }
        }

        public interface ArchiveVerifier {
            void require(String key) throws IOException;
        }

        private void verify(String key) throws IOException {
            if (verifier == null) return;
            if (!validDigest(files.get(key)) || !PATH.matcher(key).matches())
                throw new IOException("Invalid catalog row");
            verifier.require(key);
        }

        public UbuntuCatalog(Map<String, String> trustedFiles) throws IOException {
            this(trustedFiles, null);
        }

        public UbuntuCatalog(Map<String, String> trustedFiles, java.io.InputStream index) throws IOException {
            this(trustedFiles, index, null);
        }

        public UbuntuCatalog(Map<String, String> trustedFiles, java.io.InputStream index, ArchiveVerifier verifier) throws IOException {
            this.verifier = verifier;
            order = index == null ? null : ElfOrder.read(index);
            files = Collections.unmodifiableMap(new java.util.HashMap<>(trustedFiles));
            if (verifier != null) {
                identity = null;
                return;
            }
            String[] keys = files.keySet().toArray(new String[0]);
            Arrays.sort(keys);
            java.security.MessageDigest hash = UbuntuProgram.hash();
            StringBuilder rows = new StringBuilder();
            java.util.regex.Matcher path = PATH.matcher("");
            for (String key : keys) {
                String value = files.get(key);
                if (!validDigest(value) || !path.reset(key).matches())
                    throw new IOException("Invalid catalog row");
                rows.append(key).append('=').append(value).append('\n');
                if (rows.length() >= 32768) {
                    hash.update(rows.toString().getBytes(StandardCharsets.US_ASCII));
                    rows.setLength(0);
                }
            }
            identity = hash.digest(rows.toString().getBytes(StandardCharsets.US_ASCII));
        }
    }

    public UbuntuProgram installFromRoot(File root, String path, UbuntuCatalog catalog) throws IOException {
        return resolveUbuntu(root.getCanonicalFile(), null, path, catalog, false);
    }

    public UbuntuProgram installFromRoot(File root, String path, Map<String, String> trustedFiles) throws IOException {
        return resolveUbuntu(root.getCanonicalFile(), null, path, trustedFiles);
    }

    public UbuntuProgram importFromGuest(ExecSession guest, String path, Map<String, String> trustedFiles) throws IOException {
        return resolveUbuntu(null, java.util.Objects.requireNonNull(guest), path, trustedFiles);
    }

    public UbuntuProgram installGlibc(File root, String path, Map<String, String> trustedFiles) throws IOException {
        return installGlibc(root, path, new UbuntuCatalog(trustedFiles));
    }

    public UbuntuProgram installGlibc(File root, String path, UbuntuCatalog catalog) throws IOException {
        return resolveUbuntu(root.getCanonicalFile(), null, path, catalog, true);
    }

    private UbuntuProgram resolveUbuntu(File base, ExecSession guest, String path, Map<String, String> trustedFiles) throws IOException {
        return resolveUbuntu(base, guest, path, new UbuntuCatalog(trustedFiles), false);
    }

    private UbuntuProgram resolveUbuntu(File base, ExecSession guest, String path, UbuntuCatalog snapshot, boolean glibc) throws IOException {
        if (!path.matches("/(usr/)?s?bin/[A-Za-z0-9_+][A-Za-z0-9_+.-]{0,126}") && !(base != null && path.matches("/usr/lib/([A-Za-z0-9_+][A-Za-z0-9_+.-]*/)*[A-Za-z0-9_+][A-Za-z0-9_+.-]{0,126}")) && !path.matches("/usr/lib/apt/methods/(file|store)"))
            throw new IllegalArgumentException("Invalid executable path");
        Map<String, String> catalog = snapshot.files;
        String entry = path.substring(1);
        if (!catalog.containsKey(entry)) throw new IOException("No trusted digest for " + path);
        boolean selective = snapshot.verifier != null;
        File image;
        File libs;
        if (selective) {
            if (!glibc || handles == null || base == null) throw new IOException("Selective catalog requires descriptor launch");
            image = new File(path);
            libs = null;
        } else {
            java.security.MessageDigest hash = UbuntuProgram.hash();
            hash.update(snapshot.identity);
            if (glibc) hash.update((byte)(handles == null ? 1 : 2));
            hash.update(entry.getBytes(StandardCharsets.US_ASCII));
            image = installation(new File(path).getName(), UbuntuProgram.hex(hash.digest()));
            libs = privateFolder(image.getParentFile(), "lib");
        }
        long started = System.nanoTime();
        java.util.concurrent.FutureTask<Void> entryArchive = new java.util.concurrent.FutureTask<>(() -> {
            snapshot.verify(entry);
            return null;
        });
        if (selective) {
            new Thread(() -> {
                if (catalog.size() <= 65536) snapshot.encoding.run();
                entryArchive.run();
            }, "ELF catalog").start();
        }
        Map<String, String> graph = glibc ? new java.util.concurrent.ConcurrentHashMap<>() : null;
        Map<String, String> sources = glibc ? new java.util.concurrent.ConcurrentHashMap<>() : null;
        Set<String> loaded;
        long mainReady, scheduled, archiveWait;
        try {
            List<String> search = new ArrayList<>();
            Set<String> direct = copyTrusted(base, guest, entry, image, catalog, true, base == null ? null : search, glibc);
            java.util.Deque<String> pending = new java.util.ArrayDeque<>(direct);
            if (glibc) {
                pending.add("ld-linux-aarch64.so.1");
                pending.add("libgcc_s.so.1");
            }
            Map<String, String> plugins = new LinkedHashMap<>();
            if (base != null && entry.equals("usr/bin/mousepad")) {
                for (String pathName : Arrays.asList("gio/modules/libdconfsettings.so",
                        "mousepad/plugins/libmousepad-plugin-gspell.so", "mousepad/plugins/libmousepad-plugin-shortcuts.so")) {
                    String plugin = "usr/lib/aarch64-linux-gnu/" + pathName;
                    if (catalog.containsKey(plugin) && new File(base, plugin).isFile()) {
                        String name = new File(plugin).getName();
                        plugins.put(name, plugin);
                        pending.addLast(name);
                    }
                }
            }
            if (sources != null) sources.put("@", entry);
            if (graph != null) graph.put("@", catalog.get(entry) + ":" + String.join(",", pending));
            mainReady = System.nanoTime();
            Map<String, ElfOrder.Hint> plan = Collections.emptyMap();
            if (glibc && base != null && snapshot.order != null && search.isEmpty()
                    && new File(base, "lib").getCanonicalFile().equals(new File(base, "usr/lib")))
                plan = snapshot.order.prioritize(base, catalog, pending);
            boolean batch = selective && search.isEmpty() && catalog.size() <= 65536 &&
                new File(base, "lib").getCanonicalFile().equals(new File(base, "usr/lib"));
            scheduled = System.nanoTime();
            loaded = batch
                ? batchDependencies(base, entry, snapshot, pending, plugins, graph, sources, plan)
                : dependencies(base, guest, entry, snapshot, libs, glibc, direct, search, pending, plugins, graph, sources, plan, Collections.emptySet());
            archiveWait = System.nanoTime();
            if (selective) entryArchive.get();
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
            throw new IOException("Interrupted verifying entry archive", interrupted);
        } catch (ExecutionException failure) {
            throw new IOException("Cannot verify entry archive", failure.getCause());
        } finally {
            if (selective) entryArchive.cancel(true);
        }
        long libraries = System.nanoTime();
        if (selective) {
            java.security.MessageDigest hash = UbuntuProgram.hash();
            hash.update((byte)3);
            for (String node : new java.util.TreeSet<>(graph.keySet())) {
                String row = node + "\t" + sources.get(node) + "\t" + graph.get(node) + "\n";
                hash.update(row.getBytes(StandardCharsets.US_ASCII));
            }
            image = installation(image.getName(), UbuntuProgram.hex(hash.digest()));
            libs = privateFolder(image.getParentFile(), "lib");
            if (loaded.contains("libqxcb.so")) privateFolder(libs, "platforms");
        }
        if (graph != null) {
            UbuntuProgram program = new UbuntuProgram(installed("libalr_musl.so"), directory, image, base, loaded, graph, sources);
            UbuntuProgram ready = handles == null ? program : handles.bind(program, libs);
            if (selective) android.util.Log.d("ElfCold", "main_us=" + (mainReady-started)/1000 +
                " order_us=" + (scheduled-mainReady)/1000 + " libraries_us=" + (archiveWait-scheduled)/1000 +
                " entry_wait_us=" + (libraries-archiveWait)/1000 +
                " bind_us=" + (System.nanoTime()-libraries)/1000);
            return ready;
        }
        return new UbuntuProgram(installed("libalr_musl.so"), directory, image, base, loaded);
    }

    private boolean validInterpreter(File file, Map<String, String> catalog) throws IOException {
        if (Files.isRegularFile(file.toPath(), LinkOption.NOFOLLOW_LINKS)) return true;
        String digest = catalog.get("usr/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1");
        return digest != null && file.getCanonicalFile().equals(packaged.find(digest));
    }

    public String installModule(File root, String id, String path, UbuntuCatalog snapshot) throws IOException {
        return installModule(root, id, path, snapshot, null);
    }

    public String installModule(File root, String id, String path, UbuntuCatalog snapshot, ElfHandles session) throws IOException {
        if (snapshot.verifier != null) throw new IOException("Selective catalog cannot publish modules");
        if (!id.matches("[0-9a-f]{64}") || !path.startsWith("usr/lib/") ||
                !path.matches("[a-zA-Z0-9_+./-]+[.]so([.][0-9]+)*") ||
                Arrays.asList(path.split("/")).contains(".."))
            throw new IOException("Invalid module request");
        File base = root.getCanonicalFile();
        File file = new File(base, path).getCanonicalFile();
        if (!file.toPath().startsWith(base.toPath())) throw new IOException("Redirected module");
        String key = base.toPath().relativize(file.toPath()).toString();
        String digest = snapshot.files.get(key);
        if (digest == null || !key.startsWith("usr/lib/")) throw new IOException("Missing trusted module");
        File app = new File(new File(directory, "installed"), id);
        File libs = new File(app, "lib");
        File expected = new File(directory.getCanonicalFile(), "installed/" + id + "/lib");
        File interpreter = new File(libs, "ld-linux-aarch64.so.1");
        Set<String> pinned = session == null ? Collections.emptySet() : session.preloaded(id, snapshot.files);
        if (!libs.getCanonicalFile().equals(expected) || (pinned.isEmpty() && !validInterpreter(interpreter, snapshot.files)))
            throw new IOException("Missing glibc installation");
        File modules = privateFolder(privateFolder(app, "modules"), digest);
        File target = new File(modules, file.getName());
        List<String> search = new ArrayList<>();
        Set<String> direct = copyTrusted(base, null, key, target, snapshot.files, false, search, true);
        dependencies(base, null, key, snapshot, libs, true, direct, search,
                new java.util.ArrayDeque<>(direct), Collections.emptyMap(), null, null, Collections.emptyMap(), pinned);
        return target.getAbsolutePath();
    }

    private static boolean needsXcb(String name, Map<String, String> catalog) {
        return name.equals("libQt6Gui.so.6") && (catalog.containsKey("lib/aarch64-linux-gnu/libqxcb.so") ||
            catalog.containsKey("usr/lib/aarch64-linux-gnu/qt6/plugins/platforms/libqxcb.so"));
    }

    private static String libraryKey(File base, String entry, Map<String, String> catalog, Map<String, String> plugins,
            Set<String> direct, List<String> search, boolean merged, String name) throws IOException {
        String key = plugins.get(name);
        String qt = "usr/lib/aarch64-linux-gnu/qt6/plugins/platforms/";
        List<String> folders = new ArrayList<>();
        if (direct.contains(name)) folders.addAll(search);
        folders.addAll(Arrays.asList("lib/aarch64-linux-gnu/", "usr/lib/aarch64-linux-gnu/", "lib/", "usr/lib/", qt));
        for (String folder : folders) {
            if (key != null) break;
            if (folder.equals(qt) && !name.equals("libqxcb.so")) continue;
            if (catalog.containsKey(folder + name)) {
                key = folder + name;
                break;
            }
            if (merged && folder.startsWith("lib/")) continue;
            if (base != null) {
                File raw = new File(base, folder + name);
                String file = FileIntegrity.resolveSource(raw.getPath());
                if (file == null) file = raw.getCanonicalPath();
                if (!file.startsWith(base.getPath() + "/")) continue;
                String resolved = file.substring(base.getPath().length() + 1);
                if (catalog.containsKey(resolved)) {
                    key = resolved;
                    break;
                }
            }
        }
        if (key == null) throw new IOException("Missing trusted dependency " + name + " for " + entry);
        return key;
    }

    private Set<String> batchDependencies(File base, String entry, UbuntuCatalog snapshot, java.util.Deque<String> pending,
            Map<String, String> plugins, Map<String, String> graph, Map<String, String> sources, Map<String, ElfOrder.Hint> plan) throws IOException {
        String loader = "ld-linux-aarch64.so.1";
        Map<String, String> catalog = snapshot.files;
        String key = libraryKey(base, entry, catalog, Collections.emptyMap(), Collections.emptySet(),
            Collections.emptyList(), true, loader);
        Set<String> initial = new java.util.LinkedHashSet<>(pending);
        java.util.concurrent.FutureTask<Set<String>> early = new java.util.concurrent.FutureTask<>(() -> {
            Set<String> checked = new java.util.HashSet<>();
            for (String name : initial) {
                if (loader.equals(name)) continue;
                String source = libraryKey(base, entry, catalog, plugins, Collections.emptySet(),
                    Collections.emptyList(), true, name);
                snapshot.verify(source);
                checked.add(source);
            }
            return checked;
        });
        long begin = System.nanoTime(), discovered, checkedAt, loaderReady;
        Thread archive = new Thread(early, "Ubuntu archives");
        archive.start();
        String[] rows;
        Set<String> checked;
        try {
            snapshot.verify(key);
            Set<String> needed = copyTrusted(base, null, key, new File(loader), catalog, false, null, true);
            sources.put(loader, key);
            graph.put(loader, catalog.get(key) + ":" + String.join(",", needed));
            Set<String> roots = new java.util.LinkedHashSet<>(initial);
            roots.addAll(needed);
            loaderReady = System.nanoTime();
            rows = handles.discover(base, roots, plugins, snapshot);
            discovered = System.nanoTime();
            checked = early.get();
            checkedAt = System.nanoTime();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            throw new IOException("Interrupted checking Ubuntu archives", e);
        } catch (ExecutionException e) {
            throw new IOException("Cannot verify Ubuntu archive", e.getCause());
        } finally {
            early.cancel(true);
        }
        Set<String> loaded = new java.util.LinkedHashSet<>();
        loaded.add(loader);
        for (int i = 0; i < rows.length; i += 3) {
            String name = rows[i], source = rows[i+1], children = rows[i+2];
            if (!checked.contains(source)) snapshot.verify(source);
            String digest = catalog.get(source);
            ElfOrder.Hint hint = plan.get(name);
            if (hint != null) hint.check(digest, new java.util.HashSet<>(Arrays.asList(children.split(","))));
            if (needsXcb(name, catalog)) children = children.isEmpty() ? "libqxcb.so" : children + ",libqxcb.so";
            sources.put(name, source);
            graph.put(name, digest + ":" + children);
            loaded.add(name);
        }
        if (!FileIntegrity.validGraph(graph.keySet().toArray(new String[0]), graph.values().toArray(new String[0])))
            throw new IOException("Incomplete verified ELF dependency graph");
        android.util.Log.d("ElfCold", "discover_us=" + (discovered-loaderReady)/1000 + " loader_us=" + (loaderReady-begin)/1000 +
            " wait_us=" + (checkedAt-discovered)/1000 + " remaining_us=" + (System.nanoTime()-checkedAt)/1000);
        return loaded;
    }

    private Set<String> dependencies(File base, ExecSession guest, String entry, UbuntuCatalog snapshot,
            File libs, boolean glibc, Set<String> direct, List<String> search, java.util.Deque<String> pending,
            Map<String, String> plugins, Map<String, String> graph, Map<String, String> sources,
            Map<String, ElfOrder.Hint> plan, Set<String> pinned) throws IOException {
        Map<String, String> catalog = snapshot.files;
        Set<String> loaded = new java.util.LinkedHashSet<>();
        int concurrency = Math.min(4, Runtime.getRuntime().availableProcessors());
        ExecutorService pool = base != null && direct.size() >= 4 && concurrency > 1
            ? Executors.newFixedThreadPool(concurrency) : null;
        ExecutorCompletionService<Set<String>> finished = pool == null ? null : new ExecutorCompletionService<>(pool);
        boolean merged = base != null && new File(base, "lib").getCanonicalFile().equals(new File(base, "usr/lib"));
        int inFlight = 0;
        try {
            while (!pending.isEmpty() || inFlight > 0) {
                if (pending.isEmpty() || inFlight >= 2 * concurrency) {
                    pending.addAll(awaitDependencies(finished));
                    --inFlight;
                    continue;
                }
                String name = pending.removeFirst();
                if (loaded.contains(name) || pinned.contains(name)) continue;
                if (!glibc && java.util.Arrays.asList("libc.so.6", "libm.so.6", "libdl.so.2", "libpthread.so.0",
                        "libresolv.so.2", "librt.so.1", "libutil.so.1", "ld-linux-aarch64.so.1").contains(name)) continue;
                if (!glibc && new File(directory, name).exists()) throw new IOException("Runtime SONAME collision " + name);
                if (loaded.size() == 128) throw new IOException("ELF dependency limit exceeded");
                java.util.concurrent.Callable<Set<String>> task = () -> {
                    String key = libraryKey(base, entry, catalog, plugins, direct, search, merged, name);
                    boolean xcb = needsXcb(name, catalog);
                    String source = key;
                    snapshot.verify(source);
                    File target = libs == null ? new File(name) : libraryTarget(libs, name);
                    Set<String> next = copyTrusted(base, guest, source, target, catalog, false, null, glibc);
                    ElfOrder.Hint hint = plan.get(name);
                    if (hint != null) hint.check(catalog.get(source), next);
                    if (xcb) {
                        next = new java.util.LinkedHashSet<>(next);
                        next.add("libqxcb.so");
                    }
                    if (sources != null) sources.put(name, source);
                    if (graph != null) graph.put(name, catalog.get(source) + ":" + String.join(",", next));
                    return next;
                };
                if (pool == null) {
                    try {
                        pending.addAll(task.call());
                    } catch (Exception e) {
                        if (e instanceof IOException) throw (IOException)e;
                        throw new IOException("Cannot prepare " + name, e);
                    }
                } else {
                    finished.submit(task);
                    ++inFlight;
                }
                loaded.add(name);
            }
        } finally {
            if (pool != null) pool.shutdownNow();
        }
        return loaded;
    }

    private File libraryTarget(File libs, String name) throws IOException {
        return new File(name.equals("libqxcb.so") ? privateFolder(libs, "platforms") : libs, name);
    }

    public UbuntuProgram restoreGlibc(File root, String name, String id, Map<String, String> signedGraph) throws IOException {
        return restoreGlibc(root, name, id, signedGraph, Collections.emptyMap());
    }

    public UbuntuProgram restoreGlibc(File root, String name, String id, Map<String, String> signedGraph,
            Map<String, String> signedSources) throws IOException {
        return restoreGlibc(root, name, id, signedGraph, signedSources, null);
    }

    public String packageStamp(UbuntuProgram program) throws IOException {
        return packaged.stamp(program.graph);
    }

    public UbuntuProgram restoreGlibc(File root, String name, String id, Map<String, String> signedGraph,
            Map<String, String> signedSources, String signedStamp) throws IOException {
        return restoreGlibc(root, name, id, signedGraph, signedSources, signedStamp, Collections.emptyMap());
    }

    public UbuntuProgram restoreGlibc(File root, String name, String id, Map<String, String> signedGraph,
            Map<String, String> signedSources, String signedStamp, Map<String, String> signedMeasurements) throws IOException {
        if (!signedGraph.keySet().containsAll(signedMeasurements.keySet())) throw new IOException("Unknown fs-verity node");
        if (handles != null) handles.restoreMeasurements(signedMeasurements);
        Map<String, String> graph = new LinkedHashMap<>(signedGraph);
        Map<String, String> sources = new LinkedHashMap<>(signedSources);
        if (handles != null && sources.isEmpty()) return null;
        if (!sources.isEmpty() && (!sources.keySet().equals(graph.keySet()) ||
            !("usr/bin/" + name).equals(sources.get("@")))) return null;
        if (graph.size() > 129 || !graph.containsKey("ld-linux-aarch64.so.1")) return null;
        long start = System.nanoTime();
        File image = installation(name, id);
        File libs = privateFolder(image.getParentFile(), "lib");
        String[] keys = graph.keySet().toArray(new String[0]);
        if (!FileIntegrity.validGraph(keys, graph.values().toArray(new String[0]))) return null;
        Map<String, String> sums = new LinkedHashMap<>();
        for (String node : keys) sums.put(node, graph.get(node).substring(0, 64));
        long validated = System.nanoTime();
        if (handles != null && sums.containsKey("libqxcb.so")) privateFolder(libs, "platforms");
        boolean parallel = handles != null && !handles.usingPackage() && handles.canBatchRestore();
        try (ElfHandles.Links links = parallel ? new ElfHandles.Links(libs, graph.keySet(), true, false) : null) {
            if (handles != null && handles.usingPackage()) {
                handles.acquireInstalled(sums);
            } else if (handles != null && handles.canBatchRestore()) {
                handles.acquireBatch(root.getCanonicalFile(), new ArrayList<>(sums.keySet()), sources, sums);
            } else if (!verifySources(root, graph, sources, sums, signedStamp, image, libs)) return null;
            long opened = System.nanoTime();
            File base = root.getCanonicalFile();
            sums.remove("@");
            UbuntuProgram program = new UbuntuProgram(installed("libalr_musl.so"), directory, image, base, sums.keySet(), graph, sources);
            UbuntuProgram bound = handles == null ? program : handles.bind(program, libs, links);
            if (handles != null) android.util.Log.d("ElfCold", "validate_us=" + (validated-start)/1000 +
                " open_us=" + (opened-validated)/1000 + " bind_us=" + (System.nanoTime()-opened)/1000);
            return bound;
        }
    }

    private boolean verifySources(File root, Map<String, String> graph, Map<String, String> sources,
            Map<String, String> sums, String signedStamp, File image, File libs) throws IOException {
        File base = root.getCanonicalFile();
        boolean authenticated = signedStamp != null && signedStamp.equals(packaged.stamp(graph));
        if (signedStamp != null) android.util.Log.d("ElfObjects", "authenticated=" + authenticated + " nodes=" + graph.size());
        int workers = authenticated ? 1 : Math.min(graph.size(), Math.min(4, Runtime.getRuntime().availableProcessors()));
        java.util.Deque<String> queue = new java.util.ArrayDeque<>(graph.keySet());
        java.util.concurrent.Callable<Boolean> verify = () -> {
            boolean valid = true;
            while (true) {
                String node;
                synchronized (queue) {
                    node = queue.pollFirst();
                }
                if (node == null) return valid;
                String digest = sums.get(node);
                boolean main = node.equals("@");
                File target = main ? image : (handles != null ? new File(node) : libraryTarget(libs, node));
                if (handles != null) {
                    File file = new File(base, sources.get(node)).getCanonicalFile();
                    if (!file.toPath().startsWith(base.toPath())) throw new IOException("Redirected ELF source");
                    handles.acquire(file, target, digest, main, null, false);
                    continue;
                }
                File shared = main || node.equals("ld-linux-aarch64.so.1") ? null : new File(objects, digest);
                File bundled = authenticated ? packaged.file(digest) : packaged.find(digest);
                valid &= bundled == null ? UbuntuProgram.restore(base, sources.get(node), target, shared, digest, main)
                    : UbuntuProgram.restoreObject(bundled, target, digest, authenticated, sources.containsKey(node));
            }
        };
        List<java.util.concurrent.FutureTask<Boolean>> tasks = new ArrayList<>(workers);
        for (int i = 0; i < workers; i++) {
            java.util.concurrent.FutureTask<Boolean> task = new java.util.concurrent.FutureTask<>(verify);
            tasks.add(task);
            if (i + 1 < workers) new Thread(task, "ELF-check").start();
            else task.run();
        }
        boolean valid = true;
        boolean interrupted = false;
        IOException failure = null;
        for (java.util.concurrent.FutureTask<Boolean> task : tasks) {
            while (true) {
                try {
                    valid &= task.get();
                    break;
                } catch (InterruptedException e) {
                    interrupted = true;
                } catch (ExecutionException e) {
                    if (failure == null) failure = new IOException("Cannot verify Ubuntu graph", e.getCause());
                    break;
                }
            }
        }
        if (interrupted) Thread.currentThread().interrupt();
        if (failure != null) throw failure;
        if (interrupted) throw new IOException("Interrupted verifying Ubuntu graph");
        return valid;

    }

    private static Set<String> awaitDependencies(ExecutorCompletionService<Set<String>> finished) throws IOException {
        try {
            return finished.take().get();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            throw new IOException("Interrupted while preparing Ubuntu libraries", e);
        } catch (ExecutionException e) {
            Throwable cause = e.getCause();
            if (cause instanceof IOException) throw (IOException)cause;
            if (cause instanceof RuntimeException) throw (RuntimeException)cause;
            if (cause instanceof Error) throw (Error)cause;
            throw new IOException("Cannot prepare Ubuntu library", cause);
        }
    }

    private Set<String> copyTrusted(File root, ExecSession guest, String key, File dest, Map<String, String> catalog,
                                    boolean executable, List<String> search, boolean glibc) throws IOException {
        if (guest != null) {
            try (java.io.InputStream in = readUbuntu(guest, "/" + key)) {
                UbuntuProgram.copy(in, dest, catalog.get(key), executable);
            }
            return ElfDependencies.inspect(dest.toPath(), null, search);
        }
        File file = new File(root, key).getCanonicalFile();
        if (!file.toPath().startsWith(root.toPath()) || !file.isFile()) throw new IOException("Missing or redirected " + key);
        String digest = catalog.get(key);
        if (handles != null) return handles.acquire(file, dest, digest, executable, search, true);
        File object = glibc ? packaged.find(digest) : null;
        if (object != null) return UbuntuProgram.installObject(object, dest, digest, executable, search);
        File shared = executable || dest.getName().equals("ld-linux-aarch64.so.1") ? null : new File(objects, digest);
        return UbuntuProgram.copyLocal(file, dest, digest, executable, search, shared);
    }

    public UbuntuProgram importUbuntu(ExecSession source, String path, String sha256,
                                      Map<String, String> sonames) throws IOException {
        if (!path.matches("/(usr/)?(s?bin)/[A-Za-z0-9_+][A-Za-z0-9_+.-]{0,126}") ||
                !sha256.matches("[a-f0-9]{64}") || sonames.size() > 128)
            throw new IllegalArgumentException("Invalid Ubuntu executable");
        java.security.MessageDigest identity = UbuntuProgram.hash();
        identity.update(sha256.getBytes(StandardCharsets.US_ASCII));
        Map<String, String> deps = new java.util.TreeMap<>(sonames);
        for (Map.Entry<String, String> item : deps.entrySet()) {
            String name = item.getKey();
            if (!name.matches("lib[A-Za-z0-9_+.-]{1,120}[.]so([.][0-9]+)*") ||
                    new File(directory, name).exists() || !item.getValue().matches("[a-f0-9]{64}"))
                throw new IllegalArgumentException("Invalid or reserved SONAME");
            identity.update((name + "=" + item.getValue() + "\n").getBytes(StandardCharsets.US_ASCII));
        }
        File image = installation(new File(path).getName(), UbuntuProgram.hex(identity.digest()));
        File libs = privateFolder(image.getParentFile(), "lib");
        for (Map.Entry<String, String> item : deps.entrySet()) {
            String location = "/usr/lib/aarch64-linux-gnu/" + item.getKey();
            UbuntuProgram.copy(readUbuntu(source, location), new File(libs, item.getKey()), item.getValue(), false);
        }
        UbuntuProgram.copy(readUbuntu(source, path), image, sha256, true);
        return new UbuntuProgram(installed("libalr_musl.so"), directory, image);
    }

    private static java.io.InputStream readUbuntu(ExecSession session, String path) throws IOException {
        ExecSession.Result file = session.execute(20000, new byte[0], "/bin/busybox", "chroot", "/ubuntu", "/usr/bin/cat", path);
        if (file.timedOut || file.outputLimited || file.exitCode != 0)
            throw new IOException("Cannot import " + path + " exit=" + file.exitCode + " limited=" + file.outputLimited);
        return new java.io.ByteArrayInputStream(file.stdout);
    }

    public Set<String> programs() {
        return Collections.unmodifiableSet(programs.keySet());
    }

    private void link(File source, String name) throws IOException {
        Path target = new File(directory, name).toPath();
        if (!source.isFile()) throw new IOException("Missing packaged library " + name);
        if (!Files.exists(target, LinkOption.NOFOLLOW_LINKS)) {
            try {
                Files.createSymbolicLink(target, source.toPath());
            } catch (java.nio.file.FileAlreadyExistsException race) {
                if (!Files.isSymbolicLink(target)) throw race;
            }
        }
        if (!Files.readSymbolicLink(target).equals(source.toPath())) throw new IOException("Incorrect ARM64 library " + name);
    }

    public Process startJq(String... args) throws IOException {
        return start(Tool.JQ, args);
    }

    public Process start(Tool tool, String... args) throws IOException {
        return start(tool.name().toLowerCase(java.util.Locale.ROOT), args);
    }

    public Process start(String name, String... args) throws IOException {
        if (args.length > 63) throw new IllegalArgumentException("Too many arguments");
        String[] files = programs.get(name);
        if (files == null) throw new IllegalArgumentException("Not an installed ARM64 program " + name);
        List<String> command = new ArrayList<>(Arrays.asList(entry.getAbsolutePath(), files[0], files[1], name));
        command.addAll(Arrays.asList(args));
        ProcessBuilder builder = new ProcessBuilder(command).directory(directory);
        builder.environment().clear();
        builder.environment().put("LANG", "C");
        return builder.start();
    }
}
