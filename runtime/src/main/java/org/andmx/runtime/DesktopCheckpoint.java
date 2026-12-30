package org.andmx.runtime;

import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.StandardCopyOption;
import java.security.GeneralSecurityException;
import java.security.KeyStore;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.Arrays;
import java.util.List;
import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;
import javax.crypto.spec.SecretKeySpec;

final class DesktopCheckpoint {
    private static final String KEY = "alr.desktop.v1";
    private static final int BLOCK = 1 << 20;
    private final File saved, raw;
    private final File[] resources;

    DesktopCheckpoint(File dir, File... resources) {
        saved = new File(dir, "desktop.gcm");
        raw = new File(dir, "alr.state");
        this.resources = resources;
    }

    boolean pending() {
        return !Files.notExists(saved.toPath(), LinkOption.NOFOLLOW_LINKS);
    }

    void discard() throws IOException {
        Files.deleteIfExists(saved.toPath());
    }

    private SecretKey wrappingKey(boolean create) throws GeneralSecurityException, IOException {
        KeyStore store = KeyStore.getInstance("AndroidKeyStore");
        store.load(null);
        SecretKey key = (SecretKey)store.getKey(KEY, null);
        if (key != null) return key;
        if (!create) throw new IOException("Missing desktop checkpoint key");
        KeyGenerator generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore");
        generator.init(new KeyGenParameterSpec.Builder(KEY, KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .setKeySize(256).build());
        return generator.generateKey();
    }

    private byte[] binding(long size, List<String> args) throws GeneralSecurityException, IOException {
        if (size < 1 || size > 1536L * BLOCK) throw new IOException("Invalid desktop image size");
        MessageDigest hash = MessageDigest.getInstance("SHA-256");
        hash.update(KEY.getBytes(StandardCharsets.UTF_8));
        hash.update(ByteBuffer.allocate(8).putLong(size).array());
        for (String arg : args) {
            hash.update((byte)0);
            hash.update(arg.getBytes(StandardCharsets.UTF_8));
        }
        for (File resource : resources) hash.update(FileIntegrity.digest(resource));
        return hash.digest();
    }

    void save(List<String> args) throws IOException {
        if (pending()) throw new IOException("Desktop already suspended");
        File temp = new File(saved.getParentFile(), "desktop.partial");
        Files.deleteIfExists(temp.toPath());
        try {
            transform(true, raw, temp, args);
            Files.move(temp.toPath(), saved.toPath(), StandardCopyOption.ATOMIC_MOVE);
        } finally {
            Files.deleteIfExists(temp.toPath());
        }
    }

    void extract(List<String> args) throws IOException {
        Files.deleteIfExists(raw.toPath());
        try {
            transform(false, saved, raw, args);
        } catch (IOException | RuntimeException failure) {
            Files.deleteIfExists(raw.toPath());
            throw failure;
        }
    }

    private void transform(boolean save, File input, File output, List<String> args) throws IOException {
        if (!Files.isRegularFile(input.toPath(), LinkOption.NOFOLLOW_LINKS)) throw new IOException("Missing desktop image");
        byte[] bytes = new byte[32];
        try (DataInputStream in = new DataInputStream(Files.newInputStream(input.toPath(), LinkOption.NOFOLLOW_LINKS));
             FileOutputStream file = new FileOutputStream(Files.createFile(output.toPath()).toFile());
             DataOutputStream out = new DataOutputStream(file)) {
            long length = save ? input.length() : in.readLong();
            byte[] scope = binding(length, args);
            Cipher wrapping = Cipher.getInstance("AES/GCM/NoPadding");
            if (save) {
                new SecureRandom().nextBytes(bytes);
                wrapping.init(Cipher.ENCRYPT_MODE, wrappingKey(true));
                wrapping.updateAAD(scope);
                byte[] iv = wrapping.getIV();
                if (iv.length != 12) throw new IOException("Unexpected wrapping nonce");
                out.writeLong(length);
                out.write(iv);
                out.write(wrapping.doFinal(bytes));
            } else {
                byte[] iv = new byte[12], wrapped = new byte[48];
                in.readFully(iv);
                in.readFully(wrapped);
                wrapping.init(Cipher.DECRYPT_MODE, wrappingKey(false), new GCMParameterSpec(128, iv));
                wrapping.updateAAD(scope);
                bytes = wrapping.doFinal(wrapped);
            }
            SecretKeySpec secret = new SecretKeySpec(bytes, "AES");
            byte[] buffer = new byte[BLOCK + 16];
            Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
            for (long offset = 0; offset < length; offset += BLOCK) {
                int n = (int)Math.min(BLOCK, length - offset) + (save ? 0 : 16);
                in.readFully(buffer, 0, n);
                byte[] iv = ByteBuffer.allocate(12).putLong(offset).array();
                cipher.init(save ? Cipher.ENCRYPT_MODE : Cipher.DECRYPT_MODE, secret, new GCMParameterSpec(128, iv));
                cipher.updateAAD(scope);
                out.write(cipher.doFinal(buffer, 0, n));
            }
            if (in.read() != -1) throw new IOException("Trailing desktop data");
            file.getFD().sync();
        } catch (GeneralSecurityException failure) {
            throw new IOException("Desktop checkpoint authentication failed", failure);
        } finally {
            Arrays.fill(bytes, (byte)0);
        }
    }
}
