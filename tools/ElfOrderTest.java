package org.andmx.runtime;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayDeque;
import java.util.List;
import java.util.Map;

public final class ElfOrderTest {
    public static void main(String[] args) throws IOException {
        var root = Files.createTempDirectory("elf-order").toRealPath();
        var libs = root.resolve("usr/lib/aarch64-linux-gnu");
        Files.createDirectories(libs);
        var a = "1".repeat(64);
        var b = "2".repeat(64);
        var rows = "liba.so\t"+a+"\t1200000\tlibb.so\nlibb.so\t"+b+"\t8000000\tliba.so\n";
        var files = Map.of("usr/lib/aarch64-linux-gnu/liba.so.2", a, "usr/lib/aarch64-linux-gnu/libb.so", b);
        try {
            Files.createFile(libs.resolve("liba.so.2"));
            Files.createSymbolicLink(libs.resolve("liba.so"), java.nio.file.Path.of("liba.so.2"));
            var order = ElfOrder.read(new ByteArrayInputStream(rows.getBytes()));
            var queue = new ArrayDeque<>(List.of("libother.so","liba.so"));
            var plan = order.prioritize(root.toFile(), files, queue);
            if (!List.copyOf(queue).equals(List.of("libb.so","liba.so","libother.so"))) throw new AssertionError(queue);
            plan.get("liba.so").check(a, java.util.Set.of("libb.so"));
            try {
                plan.get("liba.so").check(a, java.util.Set.of());
                throw new AssertionError("Undeclared dependency accepted");
            } catch (IOException expected) {
                if (expected.getMessage() == null) throw expected;
            }
            var stale = new ArrayDeque<>(List.of("liba.so"));
            if (!order.prioritize(root.toFile(), Map.of("usr/lib/aarch64-linux-gnu/liba.so.2", b), stale).isEmpty())
                throw new AssertionError("Stale digest used");
            try {
                ElfOrder.read(new ByteArrayInputStream(rows.replace("libb.so","../libb.so").getBytes()));
                throw new AssertionError("Invalid path accepted");
            } catch (IOException expected) {
                if (expected.getMessage() == null) throw expected;
            }
        } finally {
            Files.delete(libs.resolve("liba.so"));
            Files.delete(libs.resolve("liba.so.2"));
            for (var dir = libs; dir.startsWith(root); dir = dir.getParent()) Files.delete(dir);
        }
    }
}
