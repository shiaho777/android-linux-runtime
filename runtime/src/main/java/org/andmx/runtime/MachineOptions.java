package org.andmx.runtime;

import java.util.Objects;

public final class MachineOptions {
    public enum Cpu { TCG, TCG_SINGLE, KVM }
    public enum Storage { WRITETHROUGH, WRITEBACK, RAM_SCRATCH }

    public final Cpu cpu;
    public final Storage storage;
    public final boolean graphics;
    public final boolean virgl;
    final String ubuntu;
    final boolean editor;
    public enum Desktop { SEQUENTIAL, PARALLEL, SHARED_GPU, FRONT_GPU, NATIVE_X11, PACKAGES, READ_ONLY_USR }
    final Desktop desktop;

    public MachineOptions(Cpu cpu, Storage storage, boolean graphics) {
        this(cpu, storage, graphics, false, null, false, Desktop.SEQUENTIAL);
    }

    MachineOptions(Cpu cpu, Storage storage, boolean graphics, boolean virgl, String ubuntu, boolean editor, Desktop desktop) {
        this.desktop = Objects.requireNonNull(desktop);
        this.editor = editor;
        this.virgl = virgl;
        this.ubuntu = ubuntu;
        this.cpu = Objects.requireNonNull(cpu);
        this.storage = Objects.requireNonNull(storage);
        this.graphics = graphics;
    }

    String accelerator() {
        switch (cpu) {
            case TCG_SINGLE: return "tcg,thread=single,tb-size=64";
            case KVM: return "kvm";
            default: return "tcg";
        }
    }
}
