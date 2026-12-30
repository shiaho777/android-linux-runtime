package org.andmx.runtime;

import java.io.IOException;

public final class PortableTools {
    private PortableTools() {}

    static {
        System.loadLibrary("alr_wasi");
    }

    public static native byte[] countLines(byte[] input) throws IOException;
}
