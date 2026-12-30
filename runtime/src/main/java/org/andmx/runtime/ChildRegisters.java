package org.andmx.runtime;

import java.io.IOException;

public final class ChildRegisters {
    static {
        System.loadLibrary("alr_integrity");
    }

    private ChildRegisters() {}

    public static native byte[] readSocketQueue(int fd, int guest, int flags) throws IOException;

    public static native int idleEndpoint(int pid, int guest, long inode, int kind);

    public static native byte[] readStoppedChild(int pid, int[] tids) throws IOException;
}
