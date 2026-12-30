package org.andmx.runtime;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Deque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.regex.Pattern;

final class ElfOrder {
    private static final Pattern SHA = Pattern.compile("[0-9a-f]{64}");
    private static final String DIR = "usr/lib/aarch64-linux-gnu/";
    private final Map<String, Map<String, Hint>> byName = new HashMap<>();

    static final class Hint {
        final String digest;
        final long size;
        final List<String> children;

        Hint(String digest, long size, List<String> children) {
            this.digest = digest;
            this.size = size;
            this.children = children;
        }

        void check(String actual, Set<String> needed) throws IOException {
            if (!digest.equals(actual) || !needed.containsAll(children))
                throw new IOException("ELF scheduling index disagrees with verified dependencies");
        }
    }

    static ElfOrder read(InputStream input) throws IOException {
        ElfOrder order = new ElfOrder();
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(input, StandardCharsets.US_ASCII))) {
            String line;
            while ((line = reader.readLine()) != null) {
                String[] row = line.split("\t", -1);
                if (row.length != 4 || !ElfDependencies.LIBRARY.matcher(row[0]).matches() || !SHA.matcher(row[1]).matches())
                    throw new IOException("Invalid ELF order record");
                long size;
                try {
                    size = Long.parseLong(row[2]);
                } catch (NumberFormatException bad) {
                    throw new IOException("Invalid ELF size", bad);
                }
                List<String> children = row[3].isEmpty() ? Collections.emptyList() : Arrays.asList(row[3].split(",", -1));
                if (size < 1 || size > 512L << 20 || children.size() > 256)
                    throw new IOException("Invalid ELF order limits");
                for (String child : children)
                    if (!ElfDependencies.LIBRARY.matcher(child).matches()) throw new IOException("Invalid dependency name");
                if (order.byName.computeIfAbsent(row[0], k -> new HashMap<>())
                        .put(row[1], new Hint(row[1], size, children)) != null)
                    throw new IOException("Duplicate ELF order record");
            }
        }
        return order;
    }

    Map<String, Hint> prioritize(File root, Map<String, String> catalog, Deque<String> pending) throws IOException {
        Map<String, Hint> selected = new HashMap<>();
        Set<String> seen = new HashSet<>();
        Deque<String> queue = new ArrayDeque<>(pending);
        while (!queue.isEmpty()) {
            String name = queue.removeFirst();
            Map<String, Hint> hints = byName.get(name);
            if (hints == null || !seen.add(name) || catalog.containsKey("lib/aarch64-linux-gnu/" + name)) continue;
            String digest = catalog.get(DIR + name);
            if (digest == null) {
                File file = new File(root, DIR + name).getCanonicalFile();
                if (!file.toPath().startsWith(root.toPath())) continue;
                digest = catalog.get(root.toPath().relativize(file.toPath()).toString());
            }
            Hint hint = hints.get(digest);
            if (hint == null) continue;
            if (selected.size() == 128) throw new IOException("ELF dependency limit exceeded");
            selected.put(name, hint);
            queue.addAll(hint.children);
        }
        List<String> first = new ArrayList<>(selected.keySet());
        first.sort((a, b) -> Long.compare(selected.get(a).size, selected.get(b).size));
        pending.removeAll(selected.keySet());
        for (String name : first) pending.addFirst(name);
        return selected;
    }
}
