package org.andmx.runtime;

import java.io.EOFException;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

final class ElfDependencies {
    static final java.util.regex.Pattern LIBRARY = java.util.regex.Pattern.compile("[a-zA-Z0-9_+][a-zA-Z0-9_.+-]*");
    private static ByteBuffer read(RandomAccessFile file, long offset, int count) throws IOException {
        if (offset < 0 || offset > file.length() - count) throw new EOFException("ELF table outside file");
        byte[] bytes = new byte[count];
        file.seek(offset);
        file.readFully(bytes);
        return ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
    }

    static Set<String> needed(Path path) throws IOException {
        return inspect(path, null);
    }

    static Set<String> inspect(Path path, String library) throws IOException {
        return inspect(path, library, null);
    }

    static Set<String> inspect(Path path, String library, List<String> search) throws IOException {
        try (RandomAccessFile file = new RandomAccessFile(path.toFile(), "r")) {
            ByteBuffer header = read(file, 0, 64);
            if (header.getInt(0) != 0x464c457f || header.get(4) != 2 || header.get(5) != 1 ||
                header.getShort(18) != 183 || header.getShort(54) != 56) throw new IOException("Invalid AArch64 ELF");
            int count = Short.toUnsignedInt(header.getShort(56));
            if (count == 0 || count > 96) throw new IOException("Invalid ELF program header count");
            ByteBuffer segments = read(file, header.getLong(32), 56 * count);
            return inspect(file, segments, library, search);
        }
    }

    static Set<String> inspect(RandomAccessFile file, ByteBuffer segments, String library, List<String> search) throws IOException {
        ByteBuffer dynamic = null;
        for (int pos = 0; pos < segments.limit(); pos += 56) {
            if (segments.getInt(pos) != 2) continue;
            long length = segments.getLong(pos + 32);
            if (dynamic != null || length < 16 || length > 1048576 || length % 16 != 0)
                throw new IOException("Invalid ELF dynamic table");
            dynamic = read(file, segments.getLong(pos + 8), (int)length);
        }
        if (dynamic == null) throw new IOException("Missing ELF dynamic table");
        List<Long> offsets = new ArrayList<>();
        long strings = -1, length = -1, soname = -1, runpath = -1;
        boolean ended = false;
        while (dynamic.hasRemaining()) {
            long tag = dynamic.getLong(), value = dynamic.getLong();
            if (tag == 0) {
                ended = true;
                break;
            }
            if (tag == 1) offsets.add(value);
            if (tag == 14) soname = value;
            if (library != null && tag == 0x6ffffffbL && (value & 0x08000000) != 0)
                throw new IOException("PIE used as library " + library);
            if (tag == 5) strings = value;
            if (tag == 10) length = value;
            if (tag == 15 || (tag == 29 && (search == null || runpath != -1)))
                throw new IOException("Unsupported ELF search path");
            if (tag == 29) runpath = value;
        }
        if (!ended || strings < 0 || length < 1 || offsets.size() > 256) throw new IOException("Invalid ELF dependency records");
        long table = -1;
        for (int pos = 0; pos < segments.limit(); pos += 56) {
            if (segments.getInt(pos) != 1) continue;
            long address = segments.getLong(pos + 16);
            long size = segments.getLong(pos + 32), start = segments.getLong(pos + 8);
            if (address < 0 || strings < address || size < length || strings - address > size - length) continue;
            if (start < 0 || start > file.length() - size) throw new IOException("Invalid ELF load range");
            table = start + (strings - address);
            break;
        }
        if (table < 0) throw new IOException("ELF string table is not file backed");
        if (runpath != -1) {
            if (runpath < 0 || runpath >= length) throw new IOException("Invalid RUNPATH offset");
            ByteBuffer data = read(file, table + runpath, (int)Math.min(4096, length - runpath));
            int end = 0;
            while (end < data.limit() && data.get(end) != 0) end++;
            if (end == data.limit()) throw new IOException("Unterminated RUNPATH");
            String paths = new String(data.array(), 0, end, java.nio.charset.StandardCharsets.US_ASCII);
            for (String folder : paths.split(":", -1)) {
                if (!folder.matches("/usr/lib/(aarch64-linux-gnu/)?[A-Za-z0-9_+][A-Za-z0-9_+.-]*") || search.size() >= 16)
                    throw new IOException("Untrusted RUNPATH directory");
                search.add(folder.substring(1) + "/");
            }
        }
        if (library != null) {
            byte[] expected = (library + "\0").getBytes(java.nio.charset.StandardCharsets.US_ASCII);
            if (soname < 0 || soname > length - expected.length ||
                !java.util.Arrays.equals(expected, read(file, table + soname, expected.length).array()))
                throw new IOException("Unexpected ELF SONAME for " + library);
        }
        Set<String> result = new LinkedHashSet<>();
        long first = length, last = 0;
        for (long offset : offsets) {
            if (offset < 0 || offset >= length) throw new IOException("Invalid DT_NEEDED offset");
            first = Math.min(first, offset);
            last = Math.max(last, offset);
        }
        if (offsets.isEmpty()) return result;
        long span = last - first + Math.min(256, length - last);
        byte[] names = span <= 65536 ? read(file, table + first, (int)span).array() : null;
        for (long offset : offsets) {
            int limit = (int)Math.min(256, length - offset);
            byte[] bytes = names == null ? read(file, table + offset, limit).array() : names;
            int begin = names == null ? 0 : (int)(offset - first);
            int end = begin;
            while (end < begin + limit && bytes[end] != 0) end++;
            String name = new String(bytes, begin, end - begin, java.nio.charset.StandardCharsets.US_ASCII);
            if (end == begin + limit || !LIBRARY.matcher(name).matches())
                throw new IOException("Invalid DT_NEEDED name");
            result.add(name);
        }
        return result;
    }
}
