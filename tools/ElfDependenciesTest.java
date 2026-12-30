package org.andmx.runtime;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

public final class ElfDependenciesTest {
    private static final int TABLE = 256;

    private static byte[] sample(int distance) {
        int size = distance + 16;
        var elf = ByteBuffer.allocate(TABLE + size).order(ByteOrder.LITTLE_ENDIAN);
        elf.putInt(0, 0x464c457f).put(4, (byte)2).put(5, (byte)1);
        elf.putShort(18, (short)183).putLong(32, 64).putShort(54, (short)56).putShort(56, (short)2);
        elf.putInt(64, 1).putLong(96, elf.capacity());
        elf.putInt(120, 2).putLong(128, 176).putLong(152, 80);
        elf.position(176);
        elf.putLong(5).putLong(TABLE).putLong(10).putLong(size);
        elf.putLong(1).putLong(distance).putLong(1).putLong(1);
        elf.position(TABLE + 1).put("libone.so".getBytes(java.nio.charset.StandardCharsets.US_ASCII));
        elf.position(TABLE + distance).put("libtwo.so".getBytes(java.nio.charset.StandardCharsets.US_ASCII));
        return elf.array();
    }

    private static void reject(Path file, byte[] elf) throws IOException {
        Files.write(file, elf);
        try {
            ElfDependencies.needed(file);
            throw new AssertionError("Invalid ELF accepted");
        } catch (IOException expected) {
            if (expected.getMessage() == null) throw expected;
        }
    }

    public static void main(String[] args) throws IOException {
        Path file = Files.createTempFile("elf-dependencies", ".so");
        try {
            for (int distance : List.of(16, 65521, 65522, 100000)) {
                byte[] elf = sample(distance);
                Files.write(file, elf);
                if (!List.copyOf(ElfDependencies.needed(file)).equals(List.of("libtwo.so", "libone.so")))
                    throw new AssertionError("Dependency order changed");
                elf[TABLE + 1] = '/';
                reject(file, elf);
                elf = sample(distance);
                java.util.Arrays.fill(elf, TABLE + distance, elf.length, (byte)'x');
                reject(file, elf);
                reject(file, ByteBuffer.wrap(sample(distance)).order(ByteOrder.LITTLE_ENDIAN).putLong(216, -1L).array());
                reject(file, ByteBuffer.wrap(sample(distance)).order(ByteOrder.LITTLE_ENDIAN).putLong(32, Long.MAX_VALUE).array());
            }
        } finally {
            Files.deleteIfExists(file);
        }
    }
}
