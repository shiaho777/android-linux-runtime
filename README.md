# Android Linux Runtime

Run ARM64 Alpine packages and an optional Ubuntu XFCE desktop from a regular Android APK. The packaged tools also support [direct ARM64 execution](#packaged-arm64-execution). The runtime library hosts a headless QEMU ARM64 machine with TCG, a guest Linux kernel, a persistent virtual disk, a serial console and a binary execution channel. Alpine handles its own ELF loading and package installation.

The Android host requires no root, KVM, or separate runtime app. The demo targets API 36. The guest starts offline unless its caller enables networking for the session. Initial setup downloads the SHA-256-pinned Alpine minirootfs over HTTPS. Guest offline mode applies after setup and leaves the guest without a network adapter.

## Build the demo and SDK

Use JDK 17 or later, Python 3.9 or later, Android SDK 36, Android NDK 28.2.13676358, and `mke2fs` from Android platform tools or e2fsprogs. Set `ANDROID_HOME` to the local SDK root. The preparation step verifies the Android QEMU port, Alpine kernel, static BusyBox, musl development package and modules against exact hashes. It also pins the wasm3 source archive, compiles a built-in WASI module with the NDK toolchain and builds a minimal initramfs containing the required kernel drivers and the ARM64 guest execution agent.

```sh
python3 -m venv .venv
.venv/bin/pip install -r tools/requirements.txt
.venv/bin/python tools/prepare.py
./gradlew :demo:assembleDebug :runtime:assembleRelease
adb install -r demo/build/outputs/apk/debug/demo-debug.apk
```

Open **Android Linux Runtime**, start with network, and run these commands from a fresh disk.

```sh
test ! -e /usr/bin/jq && echo FRESH_ALPINE
apk add --no-cache jq
apk info -W /usr/bin/jq
echo 42 | jq -M .
sync
exit
```

The result is `42`. Start the same disk offline and repeat the final two checks without reinstalling.

The debug demo also verifies that terminating Alpine immediately after its first startup leaves a bootable disk. Run the sequence on a clean test disk. Substitute the serial shown by `adb devices`.

```sh
.venv/bin/python tools/smoke.py emulator-5592 first-stop
.venv/bin/python tools/smoke.py emulator-5592 install
.venv/bin/python tools/smoke.py emulator-5592 persist
```

## Integrate with an Android app

Use the `:runtime` AAR. The work in `LinuxRuntime.prepare` and `openConsole` belongs on a background thread. Configure native library extraction for the APK so Android installs the bundled launcher as an executable. The console exposes byte streams, process exit status, an asynchronous stop signal, and `close` to release the disk lock. Keep one active console per disk.

For the AndMX development checkout, build the optional `vm` variant and install it. Its package ID is `com.andmx.vm`, which lets the development build coexist with an existing AndMX installation. Open **Terminal → Experimental Alpine** and choose the network policy for the session.

```sh
./gradlew :app:assembleVmDebug -PandroidLinuxRuntimeDir=../android-linux-runtime
adb install -r app/build/outputs/apk/vm/debug/app-vm-debug.apk
```

## Run several programs in one guest

Use `openSession(false)` on a worker thread after `prepare`. This starts one single-vCPU machine for sequential jobs. The interactive console keeps its two-vCPU configuration. Both use the same disk lock and persist changes to the same guest filesystem. The guest agent receives length-prefixed messages on a dedicated virtio serial port. It calls `execv` with the supplied absolute guest path and argument vector. This API does not interpret shell syntax. Each command runs as root **inside Alpine**. The Android app keeps its regular app UID. Only run trusted programs on a disk whose contents they may change.

```java
try (ExecSession session = runtime.openSession(false)) {
    ExecSession.Result result = session.execute(5000, new byte[0], "/bin/uname", "-r");
    if (result.exitCode != 0 || result.outputLimited || result.timedOut) throw new IOException("uname failed");
    String kernel = new String(result.stdout, StandardCharsets.UTF_8);
    try (ExecSession.LineFilter jq = session.openLineFilter(5000, "/usr/bin/jq", "--unbuffered", "-c", ".n+1")) {
        String first = jq.request("{\"n\":41}");
        String second = jq.request("{\"n\":99}");
    }
}
```

Install jq before running the second example. Each execute call accepts up to 256 arguments totaling 64 KiB with terminators. Standard input, output and error each have a 2 MiB limit. Input is a seekable memory file. Exceeding an output cap or a 1–300,000 ms deadline terminates the foreground process group and marks the result. Programs that detach into separate sessions are outside that guarantee. The host also stops a stalled machine if a reply exceeds its deadline by ten seconds. A transport failure closes the session and can lose unsynced changes. Reopen the disk before issuing more work.

A line filter starts on the first request and holds the session until closed. The program must flush exactly one UTF-8 line per input line, keep stderr silent and exit successfully on EOF. Requests are limited to 4,095 UTF-8 bytes plus a newline. This mode suits a stateful filter such as jq with a single result per input. Arbitrary shell commands, prompts and background services need a different interface.

## Reproduce the offline and performance tests

Use a disposable ARM64 emulator and a clean demo disk. Set `SERIAL` to its adb serial. These commands use the debug APK, copy hash-verified fixtures to its private storage and run Alpine's package manager with signature checks and no network adapter. The package case requires jq to be absent. The last two checks reopen the installed disk through the console and the execution API.

```sh
.venv/bin/python tools/smoke.py "$SERIAL" first-stop --cached
.venv/bin/python tools/smoke.py "$SERIAL" packages
.venv/bin/python tools/smoke.py "$SERIAL" persist
.venv/bin/python tools/smoke.py "$SERIAL" exec
```

The optional comparison builds a debug APK with the ARM64 PRoot, loader and talloc libraries from a local PocketLinux checkout. It replaces only the test fixture in the demo cache and uses the existing VM disk. Install the normal build again after measuring. The normal demo and release AAR exclude all three comparison libraries.

```sh
.venv/bin/python tools/compare.py "$SERIAL" ../pocket-linux
./gradlew :demo:assembleDebug :runtime:assembleRelease
adb -s "$SERIAL" install -r demo/build/outputs/apk/debug/demo-debug.apk
```

See [the paired measurements and limitations](BENCHMARKS.md).

## Managed offline machines

Call `prepare` first. Run the following on a background thread with jq installed. A session owns a single guest disk and handles one command or line filter at a time. Prewarming runs the supplied request and verifies its exact reply. Choose a warm-up that is safe for the program to execute once.

```java
MachineOptions options = new MachineOptions(
    MachineOptions.Cpu.TCG, MachineOptions.Storage.WRITETHROUGH, false);
try (ExecSession session = runtime.openOfflineSession(options);
     ExecSession.LineFilter worker = session.prewarm(5000, "{\"n\":0}", "1",
         "/usr/bin/jq", "--unbuffered", "-c", ".n+1")) {
    session.pause();
    session.resume();
    String first = worker.request("{\"n\":41}");
    long stateBytes = session.suspendToDisk();
    session.resume();
    String second = worker.request("{\"n\":42}");
}
```

- `pause()` stops virtual CPU execution and retains the process and guest RAM. `suspendToDisk()` syncs the guest and saves a stopped QEMU migration stream before releasing the VM process. Both preserve the live worker. A request cannot run while suspended.
- The checkpoint belongs to one open SDK session and keeps the disk lock. Resume uses the same configuration and disk. Closing discards an unconsumed checkpoint. The transient state file lives in the app's private no-backup directory. If Android terminates the app, the next launch discards stale state and boots from disk. Allow free space for guest RAM and device state. This mechanism has no cross-version restore contract.
- `TCG_SINGLE` selects single-threaded TCG with a 64 MiB translation buffer. `translationStatistics()` exposes QEMU's current translation statistics. `KVM` requires access to /dev/kvm and a compatible QEMU and host. It fails explicitly if the Android process cannot open that device. Check `kvmEnabled()` to verify active acceleration. `engineSupportsKvm()` reports the engine build capability only. AVF integration is not included.
- `WRITETHROUGH` remains the default for the console and regular execution API. `WRITEBACK` enables writeback, discard, zero detection and noatime for the guest filesystem. Unsynced writes can be lost on interruption. `RAM_SCRATCH` keeps disk writethrough and sets guest TMPDIR to a 64 MiB tmpfs for disposable work. Programs that hardcode /tmp continue to use the guest disk.
- Setting the graphics flag attaches virtio-gpu-pci and a separate 4 MiB ivshmem device. Load the matching DRM modules only for this configuration. Use `session.openDisplay()` as a scoped worker. `capture()` copies the guest framebuffer to the shared plane. `present()` writes the plane to the guest framebuffer. `renderTo(surface)` posts a 640 × 480 image to an Android Surface using a NEON channel conversion and a CPU blit. `grayscale(true)` runs the fixed operation on Android following a guest control message. `grayscale(false)` runs the reference operation inside Linux. The shared plane is single-buffered, so serialize producers. Disk suspension is available on the offline Ubuntu software desktop. VirGL and the standalone graphics lab reject suspension.
- `PortableTools.countLines(bytes)` calls a built-in Wasm tool with a minimal WASI stream adapter. It counts newline bytes and returns decimal ASCII followed by a newline. At most 2 MiB is accepted. The only host functions are single-vector fd_read on standard input and fd_write on standard output. No guest boot, module loading API, host file path or networking capability is exposed to this module.

With the normal debug APK installed and the offline package checks complete, run the additional experiments in this order.

```sh
for test in translation checkpoint graphics portable profiles; do
    .venv/bin/python tools/smoke.py "$SERIAL" "$test" || exit 1
done
```

## Packaged ARM64 execution

Use `new Arm64Engine(context).start(Arm64Engine.Tool.JQ, "-n", "6*7")` or `Tool.ICONV` on a worker thread. Drain stdout and stderr, close stdin, set a deadline and check the process exit code. Up to 63 arguments are accepted. The Android application must extract its native libraries and retain the original `libalr_*.so` files when packaging. The build uses verified Alpine ARM64 binaries. The entry program checks the APK installation directory, loads the selected program and packaged musl, prepares the initial stack and auxiliary vector, then transfers control to the ARM64 entry point.

The process runs as the Android app UID with the app's permissions and filesystem visibility. Supply only trusted arguments, jq filters and file paths. There is no guest root, virtual filesystem, guest package search or additional security boundary on this path. Leave downloaded binaries, commands from the guest and tools needing Linux-specific syscalls in `ExecSession`. An app process killed by a syscall policy is a failure. A caller must never automatically replay a command that could have side effects.

After the Alpine package tests above, the following commands validate the two packaged programs and run the comparison on a disposable emulator. The final two steps restore a regular demo without the comparison libraries.

```sh
.venv/bin/python tools/smoke.py "$SERIAL" arm64
.venv/bin/python tools/compare.py "$SERIAL" ../pocket-linux --arm64
./gradlew :demo:assembleDebug :runtime:assembleRelease
adb -s "$SERIAL" install -r demo/build/outputs/apk/debug/demo-debug.apk
```

### Bundle an existing ARM64 program

The optional bundle builder reads a digest-pinned rootfs tarball. Its command names come from `--program`. The loader and Java API consume a generated list and require no application-specific source edits. For the Ubuntu comparison use the original PocketLinux 25.04 XFCE .tar.zst archive. The derived SquashFS desktop disk is a separate file.

```bash
tools=()
for name in cat wc sort uniq tr cut base64 gzip head seq mawk; do
    tools+=(--program "/usr/bin/$name")
done
.venv/bin/python tools/prepare.py --rootfs "$UBUNTU_TAR" \
    --sha256 5df841cd8b0cd9c4b93332a76fa28390288c80a1953a2a42fbe3e6754382de2d "${tools[@]}"
./gradlew :demo:assembleDebug :runtime:assembleRelease
.venv/bin/python tools/verify_elf.py
adb -s "$SERIAL" install -r demo/build/outputs/apk/debug/demo-debug.apk
.venv/bin/python tools/smoke.py "$SERIAL" arm64
.venv/bin/python tools/compare.py "$SERIAL" ../pocket-linux --elf
.venv/bin/python tools/compare.py "$SERIAL" ../pocket-linux --long-mawk
./gradlew :demo:assembleDebug :runtime:assembleRelease
adb -s "$SERIAL" install -r demo/build/outputs/apk/debug/demo-debug.apk
```

Use `Arm64Engine.programs()` to enumerate installed names and `engine.start("sort", "-n")` to open a process. The demo's ELF comparison expects the eleven programs in the command above. Re-running the ordinary prepare command removes the optional bundle. Only package trusted redistributable programs. Metadata and executable identities are fixed at build time. Symbols, file names, the interpreter and architecture are checked before packaging. GNU ABI programs use packaged Alpine musl with gcompat and a small C23 adapter. The GNU loader and its original libraries remain in the local comparison tar. The two runtime environments have different libc implementations.

This interface targets standalone CLI executables, especially filters consuming stdin. It supports a subset of the ARM64 Linux ABI. Library search paths embedded in ELF files, modules opened through dlopen, a distribution's filesystem layout, spawning external programs, GNU regex extensions and system calls outside Android app policy all need separate validation. An application-specific data path must resolve inside the Android app's accessible files. Source changes to the selected programs and privileged Android facilities are unnecessary in the tested cases. Keep arbitrary new packages and desktop sessions inside the VM. The loader does not automatically retry failed commands elsewhere.

### Install a trusted Ubuntu executable after Android installation

The normal build includes the musl loader, gcompat, its dependencies and the C23 adapter. It does not embed Ubuntu executables by default. On a worker thread, use `engine.installUbuntu(name, stream, trustedSha256)` for one Ubuntu ARM64 PIE executable. The returned `UbuntuProgram` supports `start(args...)`. Installation copies into private storage, sets the file read-only, checks its digest, validates ELF segment bounds and the interpreter, then publishes the file atomically. The application must supply the trusted digest independently of the bytes being installed.

To import from a booted Ubuntu VM, close the display worker first and pass the session, the binary path, a trusted program digest and trusted library digests. The example targets the pinned Ubuntu 25.04 image.

```java
UbuntuProgram term = new Arm64Engine(context).importUbuntu(session, "/usr/bin/tput",
    "79fc79ca3de31fad09e9cff2023d2c3f642de6517ae5c50ac257e90c3fa58e9a",
    java.util.Collections.singletonMap("libtinfo.so.6",
        "1c21b88a0241e5d039861ac01d3f0fbcc72136007e0db55b55901a8d684fc6be"));
Process child = term.start("-V");
```

The caller supplies the extra SONAMEs including transitive dependencies from /usr/lib/aarch64-linux-gnu. Each file read through the guest command channel is limited to 2 MiB. The host UID and Android filesystem apply to the process and dependencies. Only import reviewed code. A compromised guest must never choose a digest for code running under the host UID. GNU symbol versions, Linux-specific syscalls, subprocesses, desktop resources and glibc behavior can still prevent applications from working. Keep untrusted programs inside the VM. No automatic retry executes a failed command a second time.

For the post-install comparison use the stock prepare command and the original Ubuntu tarball. The benchmark uses a dedicated debug build, the same executable files on all paths and an external PRoot reference directory. The helper also stages the paste fixture for the ordinary APK.

```sh
.venv/bin/python tools/ubuntu_abi.py "$UBUNTU_TAR" --serial "$SERIAL"
.venv/bin/python tools/smoke.py "$SERIAL" installed
.venv/bin/python tools/compare.py "$SERIAL" ../pocket-linux --installed
.venv/bin/python tools/compare.py "$SERIAL" ../pocket-linux --installed --long-mawk
./gradlew :demo:assembleDebug :runtime:assembleRelease
.venv/bin/python tools/verify_elf.py
adb -s "$SERIAL" install -r demo/build/outputs/apk/debug/demo-debug.apk
```

### Run Ubuntu X11 clients with the Android app UID

Use a trusted Ubuntu 25.04 ARM64 root archive and the matching Ubuntu SquashFS desktop described below. The local tool requires ar, zstd and the NDK. It checks the root archive, three Ubuntu packages and the resulting file catalog. The demo receives the files separately from its APK. Only maintainers updating reviewed inputs should regenerate the catalog with `--write-catalog`.

```sh
python tools/ubuntu_x11.py "$ROOTFS" --serial "$SERIAL"
python tools/smoke.py "$SERIAL" filesystem
python tools/smoke.py "$SERIAL" gui --cached --ubuntu-image ubuntu.sqfs --sha256 "$UBUNTU_SHA256"
adb -s "$SERIAL" shell am start -S -W -n org.andmx.runtime.demo/.MainActivity --es smoke app-xcalc
```

For a separate dependency export from a trusted ARM64 root archive, run `python tools/ubuntu_x11.py "$ROOTFS" --sha256 "$SOURCE_SHA256" --program mousepad --program xset --output new-directory`. The tool writes root.tar and catalog.tsv for selected /usr/bin programs without updating the demo. Inspect the results before trusting them. A complete ELF graph alone does not establish ABI compatibility. To run the local PRoot comparison after provisioning the demo, use `python tools/compare.py "$SERIAL" ../pocket-linux --gui`. Rebuild and reinstall the standard demo afterwards.

The other interactive modes are `app-xeyes` and `app-ico`. The `NATIVE_X11` profile runs Xvfb in the VM. QEMU restricts the guest network and forwards a private Android Unix socket to guest port 6001. The client connects to display :1. Android renders the shared BGRX desktop through GLES. Each changed frame still needs a texture upload. Network restrictions apply to the guest. Direct clients have the permissions of the Android app.

`Arm64Engine.installFromRoot(root, path, trustedFiles)` resolves the ELF dependency graph from a private tree. `importFromGuest(session, path, trustedFiles)` reads the selected ELF files from Ubuntu over the execution channel with a 2 MiB per-file limit. The catalog maps relative paths to trusted SHA-256 values and can cover multiple applications. Supply it independently from the files being installed. The resolver walks DT_NEEDED entries, checks each imported file and rejects unsupported search paths or missing hashes. The GNU runtime aliases use musl and gcompat. Call `startX11(session, args)` on the resulting program. The tree variant also supports `startX11WithDefaults` for an installed X resource file.

This experiment supports trusted programs only. Resource files and dynamic plug-ins need separate provisioning. The libc path wrappers map selected absolute prefixes for tree-based launches. They do not intercept every libc internal call or direct syscall, isolate files, reproduce a mount namespace or implement the full GNU ABI. Keep other applications inside the Linux guest.

## Native GTK and Qt editors

The optional PocketLinux `:native-lab` module runs Ubuntu Mousepad (GTK 3) and FeatherPad (Qt 6) with the Android app UID. The Lorie server stays in its private :xserver process. The SDK launches the pinned ARM64 binaries through its own entry, musl and a limited GNU ABI layer. No virtual machine or PRoot is required by the ordinary lab APK. Keep this build local and review THIRD_PARTY.md before redistribution.

Start from the standard preparation above, set ANDROID_NDK_HOME and put the PocketLinux checkout next to this repository. ROOTFS must point to the Ubuntu 25.04 ARM64 tar archive with the digest in tools/ubuntu.py. The SDK and fixture build needs ar and zstd.

```sh
python tools/gtk_bundle.py "$ROOTFS" runtime/build/gtk
python tools/qt_bundle.py "$ROOTFS" runtime/build/qt
./gradlew :runtime:assembleRelease
(cd ../pocket-linux && ./gradlew -PnativeRuntime=../android-linux-runtime :native-lab:assembleDebug)
APK=../pocket-linux/native-lab/build/outputs/apk/debug/native-lab-debug.apk
python tools/verify_lab.py "$APK"
adb -s "$SERIAL" install -r "$APK"
adb -s "$SERIAL" shell am start -S -W -n dev.pocketlinux.lab/.EditorActivity
adb -s "$SERIAL" shell am start -S -W -n dev.pocketlinux.lab/.FeatherPad
```

Launch one editor at a time and save before switching. Each editor opens a separate Notes.txt in private app storage. The lab extracts its checked application data on first launch. It checks the catalog again on later launches. A fresh X server, extraction and dependency installation add latency beyond the process measurements.

For the comparison, build with the additional Gradle argument `-PcompareProot=true`, reinstall the resulting debug APK, then run `python tools/compare_editors.py "$SERIAL" editors.csv`. Rebuild without that property and reinstall afterwards. The comparison uses a dedicated directory per editor and temporary documents.

The ARM64 shim implements selected large-file interfaces, checked string operations, atomic operations and C++ unwind table lookup. The loader accepts a dual-purpose DSO with an interpreter only when the SONAME matches and the PIE flag is absent. The Qt XCB platform plug-in and its dependency graph are installed explicitly. The Qt test uses software X11 drawing. Mousepad optional plug-ins, session services and full input method integration are outside this fixture. Some interfaces, including System V shared memory, mount operations, pidfds and FTS, report ENOSYS. The compatibility layer has limited locale, DNS and pthread semantics. Unsupported raw system calls can still terminate a program. Use only code trusted to hold the Android application's permissions.

### Retain a live VirGL desktop

For the SHARED_GPU profile use `SharedDisplay.openVirglDisplay(surface)` on the render thread. Call `pause()` and `detach()` before losing the surface, then `attach(replacement)` and `resume()` on the same thread. Keep the session, QEMU process and GPU alive. Reattachment creates a new Android EGL renderer and reacquires the shared VirGL scanout. The QEMU migration restriction remains in place for disk snapshots. A process exit or device reset loses the retained state.

With the standard runtime demo installed and Ubuntu provisioned, run `python tools/smoke.py "$SERIAL" glresume --timeout 400`. This requires Ubuntu and the VirGL backend. The editor APK runs independently of this experiment.

## Ubuntu XFCE desktop

The optional offline desktop uses the exact PocketLinux Ubuntu 25.04 XFCE ARM64 reference image. Set `UBUNTU_TAR` to the local .tar.zst file. The host needs `zstd`, `ar` and `mksquashfs` with tar input support. The image builder checks the source digest and the pinned Ubuntu packages, then streams the image into a new read-only SquashFS file. The extra X server files are a test overlay outside the original dpkg inventory. Use a new output path on each build. Keep the resulting SHA-256 with the image.

```sh
.venv/bin/python tools/ubuntu.py "$UBUNTU_TAR" ubuntu.sqfs
.venv/bin/python tools/smoke.py "$SERIAL" virgl --ubuntu-image ubuntu.sqfs --sha256 "$UBUNTU_SHA256" --cached
.venv/bin/python tools/smoke.py "$SERIAL" ubuntu
adb -s "$SERIAL" shell am start -S -W -n org.andmx.runtime.demo/.MainActivity --es smoke desktop
```

Set `UBUNTU_SHA256` to the digest printed by the first command. The smoke installer stops the test app and replaces the demo's private image after verifying the transfer. The `virgl` test checks Xorg, desktop input and GLX under both VirGL and llvmpipe. The `ubuntu` test runs Xvfb without VirGL. The last command starts a debug-only interactive SurfaceView with touch and a basic hardware keyboard. The first desktop can take tens of seconds. Back closes the session. The demo requests a blank Mousepad window. The title bar's root warning refers to the isolated Linux guest. Android remains unprivileged.

For SDK integration, put the verified image in `context.getFilesDir()/ubuntu.sqfs`, call `prepare` and then `openUbuntu(expectedSha256, true)` on a worker thread. Use a trusted expected digest. The second argument selects Xorg with VirGL or Xvfb when false. The machine has two virtual CPUs, 1 GiB of RAM and no NIC. Its Alpine control environment mounts a second VirtIO disk and starts Ubuntu under chroot with a per-image overlay on the existing 512 MiB writable disk. The overlay shares free space with Alpine. Changing image digest creates a separate overlay. This does not boot Ubuntu systemd or copy existing PRoot user data. The execution channel starts commands in Alpine. Use `/bin/busybox chroot /ubuntu /usr/bin/env DISPLAY=:1 ...` for commands inside the desktop root.

Wait for X11 readiness before opening the exclusive `SharedDisplay`. Call `captureDesktop()` once, then `captureChangedDesktop()` and `renderTo(surface)` when pixels change. The path uses XDamage, XGetImage, a shared ivshmem plane and an Android native window. It still copies each changed frame at 640 × 480. Input uses XTest. Close the display before issuing another command. See [measurements](BENCHMARKS.md) for timing boundaries.

### Resume an XFCE session

Prepare the desktop image as above. Run `python tools/smoke.py "$SERIAL" resume` to open the software desktop, edit a document, suspend to disk and restore three times, check visible changes, compare the guest boot ID and process IDs, then import tput and its library. To test Android task switching run

```sh
adb -s "$SERIAL" shell am start -S -W -n org.andmx.runtime.demo/.MainActivity --es smoke desktop-resume
```

After the first frame, leave the activity with Home. Wait for SUSPENDED_BYTES in the LinuxRuntimeDemo log. Return via Recents to consume the checkpoint. Back closes the session. The Android app process, SDK session and disk lock must survive. The first launch remains a full boot. The Xvfb profile disables GLX and Composite. The [ivshmem migration configuration](https://www.qemu.org/docs/master/system/devices/ivshmem.html) includes the shared plane in QEMU state. Do not copy this state to another machine or reuse it with a modified disk.

For a software Ubuntu desktop, open a `DesktopGpu` from `SharedDisplay` on the render thread. Its `suspendToDisk()` saves the machine and releases the renderer. Pass the new Surface to `resume(surface)` on the same thread to rebuild EGL, shaders and textures and draw the saved plane. The `resume` smoke test uses an offscreen surface, overwrites the stopped machine's shared pixels, compares GLES readback before another desktop capture and verifies fresh text after each restore. Live native X11 connections and guest VirGL contexts cannot be checkpointed.

### Direct SurfaceControl display experiments

On API 33 or later replace desktop-resume in the command above with desktop-direct or desktop-front. Both use the shared VirGL resource, XDamage polling and input batching. The modes are explicit. Unsupported configurations fail visibly.

* desktop-direct renders the VirGL image into one of three Android hardware buffers. One GLES draw remains. SurfaceControl receives the output directly and each slot waits for its own release callback and fence. Backpressure retains a pending redraw.
* desktop-front uses a front-buffer allocation with composer overlay usage. The producer waits for rendering fences and sends the original handle to Android. SurfaceControl receives the same storage. This experimental mode allows subsequent writes while the buffer is visible. It can tear and requires driver support. It provides no assurance about internal compositor copies or physical scanout.

The log separates submission, commit and release. On API 35 and later [transaction completion](https://developer.android.com/reference/android/view/SurfaceControl.TransactionStats) also exposes present fences. Invalid or unresolved fences and duplicate timestamps cannot prove a frame was dropped. Closing a layer releases its buffers. These experimental profiles retain the producer timeout described below.

### Compare startup and shared GPU scanout

Use the same prepared Ubuntu image and writable disk for both boot profiles. Each invocation starts a new QEMU process. The sequential profile starts two virtual CPUs and waits for the panel before launching the editor. The parallel profile starts four virtual CPUs and launches the editor alongside XFCE. It retains the full session, panel, desktop and window manager readiness checks.

```sh
for test in cold parallel parallel cold scanout; do
    .venv/bin/python tools/smoke.py "$SERIAL" "$test" || break
done
adb -s "$SERIAL" shell am start -S -W -n org.andmx.runtime.demo/.MainActivity --es smoke desktop-gpu
```

The first desktop test on a fresh installation also accepts `--ubuntu-image ubuntu.sqfs --sha256 "$UBUNTU_SHA256" --cached`. Use `openUbuntu(digest, true, true, MachineOptions.Desktop.SHARED_GPU)` for the opt-in GPU experiment. The other profiles are `SEQUENTIAL` and `PARALLEL`. The GPU demo uses the parallel launch profile. It consumes XDamage notifications without XGetImage. On a dedicated worker thread, use `screen.openGpuScanout(surface)`, call `render()` for the initial frame and whenever `screen.consumeGpuDamage()` succeeds, and close the renderer on the same thread before closing the display. The Surface must have a 640 × 480 buffer. A null Surface selects offscreen validation. The explicit validation method reads pixels back. Keyboard and pointer events can share a single `SharedDisplay.InputBatch`.

The renderer imports an Android hardware buffer as the VirGL scanout's EGLImage. The Android display process acquires that same storage via a private Unix socket and samples it with GLES. The guest sees a VirtIO resource. No guest file descriptor crosses the kernel boundary. The producer waits on rendering fences before handoff. The consumer finishes sampling before releasing the resource. This single-buffer prototype temporarily blocks the QEMU display thread. A failed release after handoff terminates the VM to prevent unsafe reuse. Save work before testing. An unsupported scanout configuration raises an error. The standard `desktop` demo retains XGetImage capture. Neither path directly hands a guest buffer to SurfaceFlinger.

## Run the optional native policy experiment

The separate debug probe tests Android's file-backed RX mapping and direct `execve` on BusyBox from the same Alpine release. It then attempts to start the original static and dynamic BusyBox fixtures with a minimal executable loader while logging Android syscall denials. The probe tracer observes a child it creates and forwards signals and syscalls without changes.

```sh
.venv/bin/python tools/prepare_probe.py
./gradlew :demo:assembleDebug -PenableNativeProbe=true
adb install -r demo/build/outputs/apk/debug/demo-debug.apk
.venv/bin/python tools/smoke.py emulator-5592 policy
```

The API 35 and API 36 enforcing emulators allowed file-backed RX and returned `EACCES` from direct `execve`. Both original BusyBox builds hit `SIGSYS` at AArch64 syscall 144, `setgid`, when started by the minimal loader. The CLI reports that as a blocked native run. The native probe is excluded from the VM AAR and the standard APK.

## Validation

The package-install and offline-restart checks passed on ARM64 Android 15 (4 KB pages) and Android 16 (16 KB pages), both with SELinux enforcing. The AndMX development build installed and ran the same package through its interactive terminal. The test used the original Alpine `jq` package and confirmed `/usr/bin/jq` was absent before installation.

## Contributing

Build the Demo and SDK before opening a pull request. For boot or lifecycle changes, run the three-step smoke test on an ARM64 Android image with SELinux enforcing. Include the Android API level, page size, and the first failing step when reporting a problem. See the [issue tracker](https://github.com/shiaho777/android-linux-runtime/issues).

## Distribution

This is a source-only development preview. The VM integration uses the same guest execution path for a sideloaded APK and an Android App Bundle. Publishing requires validating the actual bundle against the store's policy and completing the [third-party source and license requirements](THIRD_PARTY.md).

### Installed applications and cooperative VirGL snapshots

PocketLinux can select the ARM64 engine from the release AAR for its own debug build. The integration and APT test procedure live in PocketLinux under `scripts/apt/README.md`. The loader accepts a verified root tree, resolves versioned library aliases inside the tree, and prepares a ProcessBuilder for the existing X display. The installed application runs with the Android app UID. The native ABI layer still uses musl and gcompat.

After preparing the Ubuntu desktop image for the demo, run these commands with the same emulator and installed debug APK.

```sh
python tools/smoke.py "$SERIAL" glsave
python tools/smoke.py "$SERIAL" glload
```

Each command starts a fresh Android process and boots a new VM. The debug workload in `demo/src/debug/assets/virgl_resources.py` reads back a random RGBA texture, a vertex buffer and two GLES shader sources. ResourceSnapshot saves a versioned, size-limited payload bound to the image digest in app-private storage. On load the workload recompiles the shaders, recreates both GPU objects, draws again and checks the output digest. SHA-256 here detects corruption. Only use trusted snapshots. Applications must supply their own resource serialization and restore logic. Pending commands, opaque drivers, arbitrary GL contexts and guest process memory are outside this experiment.

On the Android 16 ARM64 emulator with 16 KiB pages and enforcing SELinux, save and restore used different Android PIDs, 7171 and 7328. Both returned the same 4,369 bytes, including the frame digest. The measured workload was 4.253 s for save and 2.806 s for restore. Desktop boot took another 40.759 s and 34.789 s respectively. The renderer reported VirGL on the Android Emulator OpenGL ES Translator.

### Ubuntu package sessions in PocketLinux

The optional PocketLinux standalone debug build uses `LinuxRuntime.openPackageSession(digest, network)` after `prepare`. It verifies the app-private ubuntu.sqfs, opens a persistent writable overlay keyed by that image, and runs a Linux kernel under TCG without a desktop. Ubuntu commands run under chroot via ExecSession. Network access is opt-in. Wait for /ubuntu/run/alr/ready, check the command exit status, and close the session before opening another one. A package command has a maximum time budget of 900 seconds. The Alpine disk also holds the Ubuntu writable layer and package cache.

On the enforcing Android 16 ARM64 emulator, Ubuntu ld.so and glibc 2.41, apt 3.0.0, and dpkg 1.22.18 ran in the guest. The original Android GUI experiment used musl and gcompat. The standalone native installer now defaults to the Ubuntu glibc adapter. Before the optional syscall handling change, the separate installGlibc diagnostic failed on stock Ubuntu printf with exit 139. The app child recorded SIGSYS at AArch64 syscall 99 (set_robust_list) followed by SIGSEGV. Current results are recorded below. The regular demo APK passed first-stop, packages, persist and exec with cached fixtures on the same emulator.

### Native package commands

UbuntuProgram.prepareCommand takes a collection of verified programs installed from the same local root. The ARM64 entry preserves the working directory and uses absolute library directories for these commands. The compatibility library implements bounded exec argument forwarding, registered command lookup, a legacy signal mask interface and an access check using the Android UID. The dpkg status-old backup has a regular-file copy path when the Android filesystem denies hard links. It does not emulate general hard-link semantics. The child receives selected environment variables. Unknown programs return a launch error.

PocketLinux nativeInstall attaches a per-session resolver to package tools and standalone GUI processes. The compatibility layer forwards exec and posix_spawn requests to a same-UID Unix socket. The app resolves canonical paths against a SHA-256 catalog, checks execute bits and imports the verified ELF and dependencies on demand. The previous explicit list remains available for callers without a resolver. The Ubuntu tests use an empty list and exercise dynamic shell commands, pipelines, background jobs, wait status, Python fork and spawn file actions.

The Ubuntu glibc path returns ENOSYS for unavailable set_robust_list and rseq notifications. It retains the Android application UID and system policy. On the API 36 ARM64 emulator the original Ubuntu 2.41 loader and libc run Python, apt-get simulation, dpkg-deb, dpkg and dpkg-query with a separate libalr_gnu.so adapter. The adapter intercepts dynamically linked fork and _Fork from both the initial thread and workers. It validates the glibc thread descriptor against the current TID and uses CLONE_CHILD_SETTID and CLONE_CHILD_CLEARTID. It restores the inherited kernel signal mask after clone. An incompatible thread layout returns ENOTSUP. The child resets adapter locks, the worker registry and the glibc thread count. Up to 256 registrations through __register_atfork run in reverse prepare and forward parent or child order. _Fork omits these callbacks. Use exec or _exit promptly after multithreaded fork. Concurrent unloading of callback owners, hidden libc locks and robust mutex recovery remain unsupported. The resolver prepares verified executables and libraries for each child, and glibc handles posix_spawn file actions. Filesystem wrappers only cover selected paths and libc interfaces. They provide no security boundary. Unsupported SysV shared memory operations return ENOSYS. The app can use musl and gcompat when explicitly selected.

The stock Ubuntu 2.41 worker startup failed with status 159 in Python, Mousepad and FeatherPad. In the standalone glibc path, native/ubuntu_threads.c supplies a separate implementation of thread creation and joining for this AArch64 ABI. The original Ubuntu loader allocates each TLS block. The adapter checks the exact glibc and loader build IDs and thread debug metadata, maps guarded stacks or uses an aligned caller-owned stack, propagates signal masks, runs TLS and pthread key destructors and waits for kernel TID clearing before freeing stacks. Joinable workers are freed on join, detached workers on subsequent collection. The adapter uses private glibc symbols. Other layouts, arbitrary late TLS modules, explicit scheduler attributes and general NPTL semantics remain unsupported. The GNU adapter registers a worker unwind boundary, unblocks the glibc cancellation signal after registration and uses Ubuntu libgcc_s for forced unwinding. The probes cover cancellation in read and join, deferred cancellation, explicit exit and asynchronous cancellation of a C spin loop. Asynchronous cancellation inside arbitrary C++ code can still abort. The adapter tracks nested pthread_once calls in thread-local frames, resets interrupted initialization on explicit pthread_exit and uses a fork generation with private futex waits. The probe exercises 320 nested calls. C++ exceptions and cancellation during initialization now allow another attempt. Arbitrary non-local jumps remain unverified. The fork child resets glibc 2.41 automatic FILE locks while the parent retains ownership. For Ubuntu ARM64 2.41-6ubuntu1, native/ubuntu_glibc.c checks the loaded GNU build IDs and symbol anchors before using private glibc functions. It frees worker caches on exit. The regular fork wrapper synchronizes the loader, calls the glibc allocator preparation and parent or child completion routines, and rebuilds recursive loader locks in the child. Unsupported layouts return ENOTSUP on fork. Loader contention can return EAGAIN after bounded retries. _Fork omits these steps. Applications must still respect the restrictions on calls after a multithreaded fork. Run python tools/check_glibc_layout.py LIB_DIRECTORY DEBUG_DEB with ANDROID_NDK_HOME set and the matching libc6-dbg_2.41-6ubuntu1_arm64.deb to verify build IDs, input hashes, symbols and DWARF offsets before changing this ABI. The system wrapper reaps its direct child when the waiting worker is cancelled. When a worker is initializing a control during fork, the child can reclaim the unfinished control on its next call. The ABI probe checks that case, then creates and joins four workers in the child and starts another program. These probes do not guarantee arbitrary library state after fork. The original ARM64 loop uses 64 multithreaded forks, 32 _Fork calls, four execs, posix_spawnp and a caller-owned stack. For local Ubuntu installations the engine stores verified read-only libraries by SHA-256 within each APK installation and links per-program library names to those objects. It checks the object digest before reuse. Filesystem AF_UNIX addresses are translated for bind, connect, sendto, recvfrom, sendmsg, recvmsg, getsockname and getpeername. Abstract names remain unchanged. The path wrappers also translate getxattr, listxattr, setxattr, removexattr, their no-follow variants, mkdtemp, mkostemps, timeval timestamps and inotify_add_watch. The GNU adapter can ask the application resolver to prepare a verified module under usr/lib and its dependencies when dlopen is called. ALR_DIAGNOSTICS=1 opts into a local SIGSEGV and SIGBUS report. It is disabled by default.

Before transferring control to the guest glibc loader, the entry clears Android startup signal handlers and the alternate signal stack. It preserves ignored dispositions and the inherited mask, then installs its SIGSYS handler. A child process with a failed assertion now terminates with SIGABRT in the probe. This result does not establish the cause of an earlier FeatherPad crash. The GNU file wrappers now cover creat, creat64, mknod, mknodat, mkfifo and mkfifoat with the Android application's existing permissions.

Local ELF installation creates a read-only temporary file with exclusive creation, checks SHA-256 and validates the program headers and dynamic dependencies before atomic publication. Merged /lib and /usr/lib directories share dependency lookup where both resolve to the same tree.

The API 36 emulator displayed Mousepad and FeatherPad using the original Ubuntu dynamic loader and libc with libalr_gnu.so. The PocketLinux test fixture scripts/apt/thread_probe.c exercises 128 workers, 128 directed signals, timed joins, 5120 thread-specific destructors, process creation and exit status. This is application-side evidence, independent of the Alpine guest regression.

For verified AArch64 ET_EXEC programs, the launcher reserves the requested addresses without replacing any existing mapping. The alternative musl build initializes the global guard before sealing RELRO, then copies the same guard into the thread control block during libc startup. Building requires make, tar and the NDK compiler. The Ubuntu CPython 3.13.3 instrumentation case exercises fork, execv, waitpid, a pipe, descriptor actions, a signal mask and posix_spawnp. The separate stock glibc probe is unchanged.

PocketLinux supplies private read-only script copies for one dpkg transaction in ALR_HOOK_DIR. The adapter checks the dpkg package, phase and script path before passing the selected copy to a verified interpreter. Separate snapshots cover old scripts during removal and upgrade. ALR_SCRIPTS is retained for trusted base triggers. Android hard-link errors during same-directory dpkg backups can use an exclusive, synced copy within the private root. Root-specific updates run the original systemd-hwdb with an explicit root and a native AArch64 ld.so.cache writer for the reference Ubuntu library directories. This limited writer requires existing SONAME paths and does not create links or parse arbitrary ld.so.conf trees. Unsupported system administration operations such as filesystem mounts continue to report errors.

## Ubuntu program graphs and runtime layouts

Arm64Engine records each verified executable, interpreter, shared object and plugin with its SHA-256 digest and outgoing dependencies. The caller authenticates the graph and binds it to the installation, executable and package revision. Pass only authenticated records to restoreGlibc. It checks reachability, symlink destinations, read-only permissions and file digests before reuse. The overload with a source map accepts only authenticated, complete node-to-path mappings for /usr/bin programs. It checks each cached object against its signed digest. A missing or damaged object is rebuilt from the corresponding regular file inside the canonical Ubuntu root, with digest and ELF checks before atomic publication. Incorrect library links are replaced separately. Workers finish before the caller can use the program or receive a failure. A legacy graph without sources still needs a trusted resolution on a miss. Never use package timestamps alone to authenticate executable contents.

For a new local glibc installation, the optional UbuntuCatalog input stream supplies scheduling hints for large libraries. Each ASCII TSV row contains a SONAME, SHA-256, size in bytes and a comma-separated subset of DT_NEEDED. Only hints matching the current trusted catalog can enqueue work. The loader still verifies the entire file, inspects the real dependency table and rejects an inconsistent hint before returning a program. The hints do not participate in graph authentication or replace the trusted catalog. Pass only an index from the application build.

For local Ubuntu glibc programs, construct an Arm64Engine with a fresh ElfHandles per launch. The caller authenticates the graph, binds it to the root, application, package revision and runtime, and supplies a resolver socket in ALR_RESOLVER. On a graph miss the engine verifies and inspects each source. On a hit it reopens each source under a read lease. For mutable files it always recomputes the full SHA-256. A previously authenticated SHA-256 fs-verity measurement must still match the same node. Missing or mismatching measurements fail closed. A graph never conveys a reusable file descriptor. Close the handles after staging. A launch consumes the handles once.

The resolver checks peer UID and the installation identifier before sending groups of up to 16 descriptors over SCM_RIGHTS. The entry point verifies its peer is its parent under the same UID and checks each regular file, read mode and lease. Slots 512 and 513 hold the program and interpreter, followed by sorted libraries accessible through process-local descriptor links. The graph is limited to 129 files. A writer conflict or verification failure aborts launch. Unsupported read leases can select the existing verified-copy backend in the caller. Keep package files stable during execution. Leases can break and provide no permanent immutability or isolation from code sharing the Android UID. Child programs and additional dlopen modules may still require private copies.

Descriptor launches can supply an UbuntuCatalog.ArchiveVerifier. The resolver authenticates the entry archive first. On the parallel descriptor path an archive worker authenticates each selected dependency while the ELF workers check the full file digests against the trusted catalog and parse dependencies. Every archive check must succeed before binding the program or publishing an installation. Installation IDs in this mode cover the actual dependency closure, including the canonical sources and digests. The caller must authenticate the graph and its verity measurements together before calling restoreGlibc. Graphs must never come from a caller-controlled file without that verification.

FileIntegrity uses the Mbed TLS SHA-256 backend compiled by tools/elf_integrity.py. Workers hash independent files using pread on the pinned descriptors. The legacy copy path attempts to seal newly created private ELF copies of at least 1 MiB. The descriptor path can seal private library copies at install time. Neither modifies the Ubuntu sources. A system allowing FS_IOC_MEASURE_VERITY may still deny FS_IOC_ENABLE_VERITY. On a first graph build an existing kernel measurement is paired with a separately verified full file digest. On Android images that deny enablement, mutable inputs always require full verification.

PocketLinux may supply an optional collection of content-addressed ELF objects as extracted APK native libraries. The application cannot write to these files. For a matching catalog digest the installer checks the packaged bytes against the full SHA-256 and inspects the ELF before publishing links. The caller may store packageStamp alongside the authenticated graph only after that verification. The stamp binds the package directory, ordered digests and system file identities. Supply it to restoreGlibc only from the same authenticated record, with an unchanged installation and package revision. Without that binding the loader hashes the files again. Missing coverage retains the private verified copy path. Installation directories other than protected /data/app locations do not qualify.

The entry opens the program and interpreter with O_NOFOLLOW, checks the descriptor and uses it for both pread and MAP_PRIVATE segments. Package references must resolve lexically to a digest-named object next to the entry. Direct commands additionally bind the expected entry and loader names. glibc loads its dependencies from the application-specific link tree. This design protects the packaged file contents from the application UID. Other code with the same UID can still modify the private link tree, so only run trusted software. A system update or APK replacement can remove the package objects.

Starting with Android API 28, local regular ELF inputs of at least 1 MiB can be copied with sendfile. The loader closes the writer, hashes the entire private read-only temporary file and inspects it before atomic publication. Older systems, smaller files and filesystems that decline sendfile before any transfer use the streaming SHA-256 path. Errors after partial transfer abort the installation.

The adapter matches paired AArch64 libc and ld-linux build IDs for Ubuntu 2.41-6ubuntu1 and 2.42-0ubuntu3. Run `python tools/check_glibc_layout.py LIB_DIRECTORY DEBUG_DEB --version VERSION` using the matching extracted libraries and libc6-dbg archive. The default version is 2.41-6ubuntu1. The tool verifies pinned SHA-256 values and derives private symbol addresses, loader mutex offsets and the NPTL descriptor size, TID and key table offsets. It checks the matching row of native/ubuntu_layouts.h. Use --emit to print a row. Unknown pairs are unsupported. The second build has only been tested with a temporary root, the original thread probe and nine unwind and allocator modes. This does not validate a complete distribution upgrade.

To regenerate all supported layouts, put libc.so.6, ld-linux-aarch64.so.1 and debug.deb in one subdirectory per version under INPUTS. Run `python tools/check_glibc_layout.py --generate-all INPUTS`. Each version directory must match a pinned PACKAGES entry. No header is published until every row passes validation. Rebuild the adapter after regeneration. An unknown libc or loader build remains unsupported.

The adapter calls exit when the last managed thread finishes. The regression forks a child whose initial thread calls pthread_exit and whose remaining worker returns. A registered exit handler must run. The process keeps the Android application UID. File ownership operations go through the kernel permission checks.

### Authenticated ELF handoff

Use tools/prepare.py to build the AArch64 entry loader and libalr_integrity.so together. Both use the same pinned Mbed TLS SHA-256 sources. The descriptor path parses ELF metadata from the verified open file in native/elf_dependencies.c. Java checks search directories and closes the package dependency graph. Arm64Engine.descriptorLaunch skips creating unused compatibility links for this launch mode.

PocketLinux signs the ordered graph, source identities, page tables and optional lease ticket as one installation receipt. Normal installation starts no separate lease process. The optional bridge test uses a private Android provider to keep a single set of descriptors for up to 60 seconds. Borrow only from that provider, using the ticket and exact node set from the same authenticated receipt. Keep borrowed descriptors open through restoreGlibc. Each new lease must overlap the old lease on the same device and inode. Absent that proof the loader requires full SHA-256 on mutable sources. An authenticated fs-verity measurement retains its existing path. The receipt alone cannot establish that a writable file has stayed unchanged across a restart.

For a descriptor launch the runtime sends 16 KiB SHA-256 tables for the executable and its interpreter over the same authenticated parent socket. The entry loader checks every block through a read-only mapping of the leased file before mapping that image for execution. It reports total and executable block counts to the parent. The main executable and interpreter use eager verification at load time. Libraries with an authenticated kernel measurement use fs-verity for file-backed page faults. Other libraries need full SHA-256 or a continuous verified lease. It requires neither a FUSE proxy nor a guest signal handler.

### Persistent library verification

After installGlibc succeeds, call ElfHandles.protectLibraries with the private no-backup directory while the verified handles are still open. Store the resulting node-to-measurement map inside the same authenticated transaction as the graph. Pass it to useProtectedLibraries on a fresh handle set before restoreGlibc. Never accept measurements from the object store itself as proof of identity. The 192 MiB store reserves 64 MiB of free space. Objects survive process exit and are shared by digest. There is no automatic eviction. If a copy is missing, the original source needs full verification. A present copy with the wrong measurement fails closed. If the filesystem or Android policy denies enabling verity on the probe, installation issues a normal receipt and skips the copies.

The kernel regression uses a disposable ARM64 Alpine environment with QEMU TCG. It checks the same native/elf_verity.h calls used by JNI. Inside that environment, install qemu-system-aarch64, linux-virt, busybox-static, e2fsprogs, gcc, musl-dev, linux-headers, fsverity-utils, cpio and binutils. From the repository root run the following command as a regular user.

```sh
sh tools/verity/run.sh
```

The script creates a temporary ext4 image with verity enabled and boots the kernel three times. The first boot checks the full library SHA-256, enables protection and compares the kernel digest against fsverity-utils. The second loads the library via a descriptor and checks the page table before and after calling its function. The final boot uses a damaged copy of the code page on the test disk. Calling the function must raise SIGBUS and reading the page must return EIO. This checks the Linux kernel path only. Verify Android policy separately from inside the app.

### System-installed ELF code packs

For a separately installed, authenticated package on Android 9 or later, the host application can use ElfHandles.useInstalledPackage before restoreGlibc. The caller must authenticate the package signer, installation, revision, graph, source hashes and page tables as a single authorization. A package name or filename alone does not authorize an ELF. PocketLinux binds this index to the current Android signing certificate with its own Keystore HMAC and checks the current Ubuntu revision. It generates an optional APK from the installed program, with no guest programs embedded in PocketLinux itself.

The native reader opens the system library directory and then each digest-named object with openat and O_NOFOLLOW. It checks the owner, mode, file type and size of the files before handing out descriptors. The loader receives a distinct descriptor batch format and checks the system path and digest name for each descriptor. Regular mutable sources continue to require continuous read leases. Both paths verify all executable and interpreter blocks at load time. Use matching builds of libalr_entry.so and libalr_integrity.so from tools/prepare.py.

The operating system controls the installed package files. The package path assumes a trusted Android installation and does not provide per-page protection against disk corruption. The Android BlobStore probe accepted a read-only mapping but denied executable mappings. There is no BlobStore execution path.

### Ubuntu verification during unpack and startup

The GNU adapter can receive a transaction-specific list of ELF destinations and their expected SHA-256 digests through ALR_UNPACK. PocketLinux supplies the list only for the dpkg installation command. The adapter uses libmd already present in Ubuntu dpkg and counts completed writes. The parent checks completion records before it can commit. The stream digest provides no authority to skip verification after a file has been closed.

For a merged Ubuntu library tree with standard search paths, the descriptor engine sends the catalog to a native work queue. Up to four workers hash leased descriptors before parsing their dynamic metadata. A worker can schedule dependencies as soon as it authenticates a library. Entry and loader page checks remain mandatory. Explicit Mousepad plugin paths must resolve to the exact regular file in the catalog before joining the same work queue. Their owners pass the archive verifier. Custom search paths retain the general resolver. Restoring an authenticated graph checks its reachable nodes and their hashes. Ordinary mutable files require a fresh SHA-256 pass unless a continuous lease or an authenticated kernel measurement applies.

For inputs at least 512 KiB, the batch verifier tries a read-only private mapping on a leased descriptor. It feeds the entire file to SHA-256, rechecking the lease between chunks and the path, inode, mode, length and lease before accepting the digest. Smaller inputs and failed mapping requests use positional reads. A digest failure ends the launch. mapped_bytes reports the amount hashed through mappings. For this path worker_hash_us includes demand faults. worker_read_us counts explicit reads.

FileIntegrity.adviseData accepts up to 32 relative resource paths below the supplied canonical directory. It only advises regular app-owned files whose resolved path matches exactly. The total hint budget is 2 MiB per call. Callers must keep normal content and executable verification in place.

The timing probe is opt-in for instrumentation. The recorded interval from loader entry to the adapter constructor includes earlier library initialization. Prefetch counters record advisory requests accepted by the kernel. They do not measure physical reads or eliminate page faults.

The merged-library resolver accepts a length-bounded UTF-8 catalog in one JNI byte array. It rejects embedded NUL bytes and malformed rows. It still requires a matching full SHA-256 digest on a leased descriptor before parsing a new dependency. The ElfCold records separate catalog encoding, native resolution, descriptor adoption, and binding. Worker timings add up concurrent intervals across threads. Use elapsed launch and window times for comparisons. A signed Android copy can be produced from the descriptor set while the leases are held. The Android installer and its confirmation UI belong to the embedding app.

The native verifier reads at most 512 KiB per worker per step. On mutable files of at least 1 MiB it requests sequential access, then resets the hint after hashing. Both the batch and dependency-discovery paths use the same buffer size and verify the complete file. An unsupported hint does not change the verification result.

Call `ElfHandles.enableBackgroundReadAhead()` before binding to try limited asynchronous read-ahead on authenticated Android package objects. It duplicates the open descriptors for a single worker per process. Each request covers at most 128 KiB per file, split between its beginning and end for larger files. Do not combine it with `enablePackageReadAhead()`. Both modes are off by default. Hints cannot satisfy any digest or page check.

### Renewing a verified launch

The Android descriptor engine can prepare a single foreground launch while the user is choosing a program. A retained descriptor set is valid only while every read lease remains intact. The JNI renewal routine reopens each source with O_NOFOLLOW and compares its device, inode, size, type, and owner to the previously verified file. It acquires fresh leases and checks both sets before handing ownership to Java. A failed batch closes all new descriptors. The recipient also checks its leases and every descriptor alias before returning. Android-installed objects are excluded from this renewal API.

Without a retained set the resolver still reads all mutable sources required by the graph. It can encode the read-only catalog snapshot concurrently with entry and interpreter verification. File digests use a larger buffer for large inputs without a page table. Each entry and loader page still uses the original block size and digest checks. The read-ahead option for Android-managed objects uses the first 256 KiB and last 128 KiB of files of at least 1 MiB while an extra 6 MiB request budget remains. Smaller files and exhausted budgets use the original bounded hints. These hints are independent of verification.

Report elapsed time from the start of preflight separately from the interval between a ready user action and process creation. Do not compare a retained launch to a cold process without including its initial verification cost. The embedding app can publish the authenticated graph cache asynchronously after verification. Publication still checks package revision and pending transaction state.

### Installed ELF range plans

An embedding app may call ElfHandles.packageLayout while holding the verified mutable set for export. The ordered names begin with the executable and interpreter. Store the returned bytes inside the same authenticated record as the ordered graph, the source revision and the page digests. Each row encodes the size, prefix length and suffix length in three little-endian 32-bit fields. Layout hints come from the ELF section table and have a bounded default for stripped images. The exporter still checks the full object digest while writing the APK.

After checking the Android package, signer, authenticated index and revision, pass the plan to useInstalledPackage. The one-argument method supports older authenticated packages. The native batch uses a single checked directory and up to three workers. Failure closes every opened descriptor. The optional background reader borrows those descriptors until close joins it. It issues MADV_WILLNEED on short-lived, private, read-only mappings with a 32 MiB page-rounded budget. The child performs its own descriptor checks and page authentication. The dynamic loader retains control of executable mappings. Count successful advice separately from physical I/O.

For mutable files the native resolver can overlap reads with one ordered SHA-256 stream on objects of at least 16 MiB. If the extra buffer or reader thread is unavailable, the same digest runs synchronously. The path, identity, length and read lease checks still apply. FileIntegrity.digest uses a native no-follow open for compatible paths and retains the descriptor path for supplementary Unicode characters.

### Overlapping archive authentication with ELF discovery

During a selective descriptor launch, the catalog worker encodes the lookup table and checks the package that owns the entry point. The caller can verify the entry file against the trusted digest, authenticate the interpreter and resolve the graph concurrently. Executable descriptors cannot be bound until the archive check and all graph checks succeed. The entry_wait_us diagnostic measures only the residual wait at this barrier. Full file hashes, executable page hashes, read leases and file identity checks remain mandatory for the mutable cold path. The batch still computes one ordered SHA-256 digest per file.

FileIntegrity.adviseLaunch takes the application native library directory and an optional font tree. It requests the first 2 MiB of the native adapter at most. A caller with an empty font cache may request up to 192 KiB per eligible font, bounded to 20 MiB and 512 directory entries across the tree. It returns accepted font bytes, number of accepted fonts, reported errors and accepted adapter bytes. Advice confers no trust and cannot prove that any page was brought into memory.

### Cooperative ARM64 checkpoint experiment

The packaged libalr_filter.so is a standalone, single-threaded executable. The build links arm64_checkpoint.S with checkpoint_filter.c using arm64_checkpoint.ld. A worker must keep all mutable state within the fixed writable segment, including the 256 KiB stack. This ABI supports a normal AArch64 call to alr_checkpoint at a point with no outstanding external work. Calling the function writes the segment to standard output, including the saved stack pointer, call-preserved general and floating point registers, return address and floating point status and control registers. Exit status 75 signals a complete checkpoint. The supervisor must authenticate the entire image against the exact executable and instance before sending any bytes to a fresh worker. The worker checks stack bounds, alignment and the return address range, then returns from the original call. Never feed arbitrary input to the resume mode.

The example accepts an eight-byte seed, checkpoints after three image filter passes and completes five more after restoration. Its uninterrupted reference and restored output both include the worker IDs per pass followed by a 256 by 256 grayscale image. The checkpoint does not preserve the original PID, external mappings, libc state, other threads, kernel objects or display connections. It cannot suspend a stock Ubuntu editor. The experiment runs in the ordinary app sandbox and is independent of the Alpine VM.

### Cooperative checkpoint with four ARM64 threads

The build also links `checkpoint_parallel.c` with the parallel entry points in `arm64_checkpoint.S` as `libalr_parallel.so`. One coordinator starts four Linux threads with independent 64 KiB stacks and TLS records. The threads alternate between two shared pixel arrays and synchronize after every pass. After pass three, each thread saves its own call-preserved registers, FPCR, FPSR and stack pointer at the checkpoint call and exits. The coordinator waits for all four kernel clear-TID notifications before emitting the writable segment and exiting with status 75.

Use the same supervisor authentication and eight-byte input format as the single-threaded experiment. On resume, the worker checks the generation, stack slots and thread records. Fresh threads get new IDs and TLS pointers, validate the saved return addresses and continue for the remaining five passes. Output consists of the original 32-bit process ID, four records of eight 32-bit thread IDs and one 64-bit rolling checksum each, then 65,536 image bytes. PocketLinux runs `Arm64ProcessImageTest#parallel` across a reboot, compares each checksum and the entire image with an uninterrupted reference, and checks the thread histories on both sides of the checkpoint.

This is an explicit barrier protocol for a fixed-layout executable. It cannot freeze arbitrary glibc threads or recreate external descriptors and X11 sessions. Authenticate the entire image against the worker binary, instance and worker name before starting the resume process. Successful consumption removes the checkpoint. There is no rollback counter or exactly-once guarantee.

### Shared program graphs and font data

PocketLinux can install several verified Ubuntu entry points in one code pack. Each graph keeps its own authorization, loader, revision, layout and executable page digests. A shared library occupies a single digest-named file. The exporter holds all source leases until it has hashed the bytes it actually wrote and checked the leases again. The installed package remains optional. A new pack replaces the previous selection. Ordinary writable files still require full verification without a continuous trusted lease.

After authenticating the package index and checking its revision, use `ElfHandles.useInstalledPackage(directory, plan)` followed by `prepareInstalled(graph)` to overlap opening files with the remaining graph and page checks. Retain graph iteration order. Acquisition checks every ordered digest before taking ownership. Closing the handles joins pending work and closes unclaimed descriptors, including when restoration fails. The blocking path remains available for older callers.

The background read-ahead queue prioritizes the main executable, interpreter, library prefixes and tails ahead of the remaining library ranges. Up to two threads issue hints within a shared 32 MiB budget. `adviseInstalled` reports requested bytes, errors, total ranges and priority ranges. Accepted hints cannot guarantee residency. The time waiting for the descriptor batch is part of preparation and overlaps the open interval.

FileIntegrity.adviseLaunch returns six counters, in order, for font prefix bytes, files, failed hints, adapter bytes, TTC table ranges and table bytes. On an empty font cache it requests up to 20 MiB of prefixes and 12 MiB of additional TTC data, including character maps and names. It checks offsets against the file size, limits directory and table counts and skips repeated ranges. These counters measure accepted I/O hints. They cannot establish page residency or latency gains.

### Restarting an offline Ubuntu desktop after an Android reboot

Use a debug demo installation on a dedicated ARM64 test device with an initialized Alpine guest. Keep the APK, its data and the Keystore entry in place. Build the image from the pinned Ubuntu archive using tools/ubuntu.py. The --editors option adds the Qt packages pinned in tools/qt-arm64.tsv. Supply the SHA-256 printed by the build through a trusted channel. The smoke tool stages the image in the demo's private storage and verifies the transfer.

```bash
python3 tools/ubuntu.py --editors ubuntu-xfce.tar.zst editors.sqfs
python3 tools/smoke.py "$SERIAL" editors-save --ubuntu-image editors.sqfs --sha256 "$DIGEST" > save.log
adb -s "$SERIAL" shell am force-stop org.andmx.runtime.demo
adb -s "$SERIAL" reboot
```

Wait until Android has restarted and unlock the test device. Use the same APK and image. The policy check must reject the checkpoint under a different desktop configuration and leave it available for the real restore.

```bash
python3 tools/smoke.py "$SERIAL" editors-policy
python3 tools/smoke.py "$SERIAL" editors-resume --saved-log save.log
```

LinuxRuntime.openUbuntu with Desktop.READ_ONLY_USR uses a read-only virtio block device. A bind mount places the SquashFS /usr above the guest overlay. The guest test checks EROFS on both executables and glibc, launches unmodified Mousepad and FeatherPad under Xvfb and types independent random text. It checks the dynamically linked libraries, window IDs, boot identity, process start times, thread IDs and unsaved text across reboot. It then types and reads back one additional character per window. Only text digests are logged.

Call ExecSession.saveDesktop while the control channel is idle. The QEMU process exits and the session closes. LinuxRuntime.restoreUbuntu takes the same image digest, editor flag and desktop profile. A pending checkpoint blocks a fresh launch. The SDK removes the saved checkpoint once the restored command channel passes a probe. Call discardDesktopCheckpoint only to abandon the saved session.

This path uses offline TCG and software graphics. It restores a whole guest including its kernel and X server. The native Android ELF runner, Android windows, live external connections and VirGL resources are outside this experiment. The host rehashes the Ubuntu image on both opens. The checkpoint binds the engine arguments, launcher, emulator, kernel, initramfs and writable disk digests. Android Keystore wraps a fresh per-save AES key. Each 1 MiB chunk has an AES-GCM tag and a nonce determined by its offset. Restore verifies all chunks before booting the engine. The temporary migration file contains plaintext inside app-private storage during transfer. Budget space for both copies. There is no anti-rollback counter or guarantee of exactly-once execution after a crash.

### Cooperative dynamic ELF continuation

`native/glibc_checkpoint.h`, `glibc_checkpoint.c` and `glibc_dispatch.S` implement a cooperative AArch64 interface for a dynamically linked program. PocketLinux builds the fixture with `ALR_NATIVE_SRC` set to this native source directory when running `scripts/apt/thread_probe.sh`. These files are linked into the fixture, independently of the adapter used for stock applications.

A program supplies a private region, one stack per worker and a step callback. Every callback returns to the dispatcher before suspension. At this boundary the dispatcher owns the live cursor, stack pointer, resume label and preserved step count. A coordinator joins all threads before writing the private region. The supervisor must authenticate the entire image and bind it to the instance, exact executable graph, adapter, launcher and page size. Never pass an unverified image to the worker.

On resume the dynamic loader loads the authenticated PIE and libraries again. `alr_region` requests the exact old data address without replacing existing mappings. An occupied address causes failure. The owner explicitly registers executable references and supplies known current targets. `alr_rebind` checks the saved value, executable segment offset and layout against each target. Layout comparison is a compatibility check. The supervisor provides code integrity. The dispatcher also requires its exact resume label and stack slot.

Each worker uses a new pthread, TCB and DTV. The fixture reinstates its own TLS value, one thread-specific key into the region, errno, the signal mask, deferred cancellation settings and floating-point status. It checks the glibc TID field against the live kernel thread, the thread pointer relationship, destructors, per-thread histories and pixel equality with an uninterrupted execution. No external resource may be outstanding at the barrier. Unregistered raw pointers, arbitrary library stacks, allocator internals, pending signals, lock owners and X11 connections cannot be restored by this interface.

### Descriptor table capacity

Call `ElfHandles.prepareCapacity()` when starting a descriptor-based program. Once per Android process, a worker duplicates a read-only null descriptor with F_DUPFD_CLOEXEC at a minimum slot of 255, then closes both descriptors. This request can overlap package lookup and index authentication. It does not transfer a descriptor or make any ELF trusted. If capacity cannot be requested, Android logs a warning and the normal checked open path remains active. The slot request does not reserve particular descriptor numbers. Compare end-to-end preparation from before the call. The reported capacity interval and the batch wait can overlap.

### Registered heap objects and private mappings

The Ubuntu glibc checkpoint fixture can now carry a cyclic object graph across a process exit. The caller owns a stable schema of non-overlapping spans, each with a size and either ALR_HEAP or ALR_PRIVATE storage. Quiesce the writers before calling `alr_pack`. Provide a disjoint output buffer and authenticate the returned byte count and contents together with the executable, ABI and schema. Packing scans 16 KiB chunks and emits one flag for a zero chunk.

Call `alr_unpack` only after authentication. Pass the same sizes and storage kinds with null bases and a strictly ordered array of pointer locations by span and byte offset. Every registered non-null pointer must target a byte inside a saved span. The restore operation allocates fresh objects with calloc and fresh anonymous mappings, fixes interior pointers, and publishes all bases together. Release the new storage with free or munmap. A failure returns zero and leaves every base null. This supports at most 256 spans totaling 16 MiB. A single private mapping is limited to 4 MiB. The PocketLinux sealed image has its own 4 MiB limit.

The four-worker fixture keeps eight glibc allocations linked to one another and to four distinct blocks in a 4 MiB anonymous mapping. Each worker resumes with a new pthread, uses and resizes its objects, then frees them. The fixture compares its output with an uninterrupted run. Restoring arbitrary malloc arenas, tcache, lock owners and unregistered pointers remains out of scope for this format.

### Installed descriptor aliases

For an authenticated installed graph the JNI layer opens the library directory once and uses readlinkat and symlinkat to bind names to the ordered descriptors beginning at 514. The Qt platform plugin uses a separately checked directory. Both directories must be owned by the app, reject a final symlink and disallow group or other writes. An existing mismatched alias goes through the original per-file repair path. The alias itself provides no evidence of code integrity.

### Interrupted computation and fixed-address storage

The AArch64 test in `glibc_dispatch.S` runs a leaf loop with integer, SIMD and conditional branch state. An independently scheduled thread sends SIGUSR2 during computation. The handler saves the PC relative to this specific loop, the stack address, general registers, condition flags, FP status and SIMD state. The restore handler accepts only the designated wait instruction and an aligned offset inside the loop. It restores only the registers used by that computation. The destination pthread retains its stack, TLS, platform registers and return address. It has acquired a fresh recursive mutex at the recorded depth. The test requires a competing trylock to fail, both unlock operations to succeed, and a subsequent lock by the coordinator to succeed. The caller must not use this interface to resume an unknown instruction stream or infer that a kernel wait queue survived reboot.

The span format also accepts ALR_SAME_MAPPING and ALR_SAME_MALLOC. These modes reconstruct explicitly selected memory extents at their original addresses so interior references between those extents need no list of pointer fields. The latter is specific to the glibc AArch64 profile tested by PocketLinux. It requires an individually mmap-backed allocation of at least 256 KiB and at most 4 MiB minus 64 KiB. The runtime validates page geometry, usable size and the glibc mapping header. It allocates fresh storage and moves the new mapping only over a region it has exclusively reserved, failing on address conflicts. The caller must exclude other address-space changes during reconstruction. The format persists the requested payload and recreates the allocator metadata. It cannot capture the whole malloc heap by discovery or re-create other threads' internal locks.

### Writable ELF revalidation

The JNI `verifyBatchUnder` operation resolves each source inside a worker and verifies that the resolved path stays under the canonical root, including the trailing directory separator. Only the descriptor opened for that canonical path can be returned. Every item must pass a full digest check, a before/after file identity check and a final lease check. Any failure closes the batch. A persistent authenticated graph supplies expected digests across reboots. It does not confer immutability on the writable files. The reported rehash interval includes resolution, opens, verification and descriptor adoption.

### Installed ELF identities and the private mapping check

After PackageInstaller finishes, PocketLinux checks each distinct installed object against the expected SHA-256, requires the kernel to deny a write-only open and records its identity in a Keystore-authenticated catalog. FileIntegrity.enrollInstalled checks the same read descriptor before and after hashing. The native batch opener compares the authenticated records in graph order against the descriptors being handed to the runtime. When fs-verity was measurable at enrollment, it also requires that measurement on every launch. Android package ownership and permissions remain mandatory. This path assumes trust in Android and its protected installation directories. It does not establish protection from offline disk corruption on a device without verity. Writable sources still need full authentication. SealedLibraries now considers the program and its interpreter as well as the remaining dependencies on filesystems that allow enablement.

Rebuild with the normal engine preparation script. The integrity build also produces libalr_image.so, a static AArch64 verification worker. The PocketLinux experimental host supplies an authenticated stream of its own test child's private mappings. The worker accepts at most 4095 ordered, non-overlapping intervals. It requests each exact address with MAP_FIXED_NOREPLACE, preserves inaccessible reservations, and turns readable intervals into read-only, non-executable anonymous mappings before returning their bytes. It never enters the saved program. The host compares the complete readback with the authenticated image and waits for a successful worker exit. This covers address availability and byte preservation across boots. Kernel objects, shared mappings, thread registers, execution permissions and resumed application behavior require separate validation.

### ARM64 checkpoint with a pending X11 reply

The Android ARM64 build includes a freestanding test client, `libalr_xsession.so`. It opens a private Unix socket before entering the original computation or restoring its saved stack. A checkpoint occurs after reading exactly 13 bytes of a 40-byte GetProperty reply. The host stores the rest of that reply, a PropertyNotify event and the following reply alongside the authenticated checkpoint. The client resumes in the same C function, checks the two replies and the event, queries the rebuilt parent, updates the child property with its new PID and reads it back. A mismatch terminates the run.

This requires the PocketLinux debug harness and its restricted X11 bridge. It demonstrates a cooperative single-thread continuation with one reconstructed descriptor. The unmodified GTK and Qt programs are separate processes. Their saved private mappings are only verified, and their original threads and X11 connections are not resumed.

### Four-thread X11 checkpoint and ELF binding

The X11 client now uses the four-worker checkpoint engine. One worker owns a synchronization word and stops after consuming 13 bytes of an X11 reply. Three other workers reach the checkpoint with a pending wait. After the host authenticates the saved state and reconnects the client, the owner completes the X11 exchange, verifies the old owner ID, rebinds it to its new thread and releases the waiters. The test checks four independent stack histories, the worker digests and the output against uninterrupted execution. These are cooperative checkpoints. They do not restore kernel wait queues or arbitrary GTK or Qt processes.

Writable ELF batches prioritize pinned descriptors by file size while preserving the caller's index order. Every file still requires a matching SHA-256 digest and an active read lease. Dependency edges are parsed only after verification. The Android host verifies descriptor links with directory-relative lookups in one JNI call. Only initial binding may create links. Renewal and transmission reject missing or redirected aliases.

### ARM64 register capture for stopped editor threads

The Android checkpoint harness asks `ChildRegisters.readStoppedChild` for the thread set of its own stopped child. A short-lived reader collects the ARM64 general registers, floating-point and SIMD state, thread pointer and blocked signal mask. This keeps the debugger stop events away from the Java child reaper. The caller checks the thread set before and after capture and encrypts the records with the memory image reference. The API rejects the calling process, unrelated tasks, active tasks and existing tracers.

The image worker reserves private mappings at their original addresses and keeps restored pages non-executable. For each record it checks that the saved program counter belongs to an original executable mapping and that the stack and thread pointer belong to writable regions in the source. It creates a new verification thread and compares the hardware readback of x0–x30, SP, TPIDR_EL0, NZCV, FPSR, FPCR, the 32 vector registers and the signal mask. The worker exits after verification. It never branches to the saved application PC. A complete process restore still needs kernel resource rebinding, blocked syscall handling, shared mappings, libc synchronization and X11 transport state. SVE and SME state are outside this format.

### Bounded ARM64 continuation and X11 queue checks

The optional checkpoint harness can advance a private copy of the integer state from each saved PC for up to 64 instructions. The worker interprets a limited set of integer, branch and stack load instructions. It checks guest mapping bounds and stops at unhandled kernel calls, restart states, memory writes and unsupported instructions. Guest pages remain non-executable. The live editor still starts a new process after reboot.

Only the checkpoint relay uses the queue transport. The GNU adapter passes a duplicate of its connected X11 socket to the same-UID relay. The caller must check the stopped child PID and descriptor inode. The queue reader rejects truncated data and ancillary control messages. The image worker builds a new socket pair at the previous descriptor number and checks readiness and byte order across a translated GetGeometry round trip. This does not recreate the old kernel socket or the complete X11 session.

For authenticated graphs, descriptor link creation can overlap ELF acquisition. The binder rechecks the link targets before use. No file is accepted on the strength of a cached path or file timestamp.

The harness can retry an interrupted X11 ppoll in the disposable worker when the private poll table matches the saved thread, all other active descriptors are supported eventfds and there is no temporary signal mask. It rebuilds counters, asks the kernel for immediate readiness and requires a readable X11 socket. Subsequent supported loads see the returned event bits in an overlay. The original bytes stay unchanged. Unknown descriptors block this transition. Aligned 32-bit and 64-bit loads must lie within a readable guest mapping. The worker stops before return address authentication and records this in auth_stop.

### Native wait validation and installation bindings

The diagnostic image worker accepts bounded per-thread poll tables, checks them against the private image and shares reconstructed eventfds across tables. It admits futex waits only at aligned mapped words that still match the expected value. Fresh ARM64 threads run a compiled wait function with the saved SP, TLS, mask and vector state. The kernel reports how many waiters a diagnostic wake actually released. Idle polls and those wakeups never produce a successful guest syscall result. The validation deadlines are local to the experiment.

The new native call signs and authenticates its own return on PAC-capable hardware. The worker reports HWCAP_PACA separately. A saved return from the previous process still stops the bounded interpreter. No executable guest mapping or restored kernel identity is implied.

Installed graphs can enroll sorted descriptor aliases before publishing the authenticated receipt. A launch verifies existing targets in a batch and refuses redirects. Missing aliases can be created from the verified graph. Module paths are materialized on demand and checked again at lookup. The descriptor transfer still checks the entire batch.

### Cold ELF authentication and authenticated call frames

The descriptor launcher starts verification of direct dependency archives before it waits for the loader archive. It pins and checks the loader before using its dependency list. The batch worker hashes the entire leased file through a read-only mapping starting at 16 KiB. It keeps the buffered path for smaller files or failed mappings. Path, inode, mode, length, lease and SHA-256 checks remain mandatory. The host must wait for both archive checks and content checks before binding.

The cooperative glibc stream accepts a bounded call depth from two through eight. The checkpoint records an instruction offset within one fixed arithmetic loop, the live scalar and SIMD values, flags and frame depth. A fresh invocation rebuilds the nested calls. Each frame signs its own return on entry and authenticates it on exit. The signal handler validates the new leaf and restores only loop state. The stream record does not carry a saved stack pointer, frame pointer or return address. HWCAP_PACA must be reported separately because the instructions are compatible hints on cores without the feature.

The PocketLinux test checks the return sequence, compares resumed output with uninterrupted execution, and rejects wrong depth and misaligned offsets. Old probe images must be regenerated. This protocol requires known code and call structure. Unmodified GTK and Qt threads still stop at an unverified return.

### ABI49 installed objects and thread waits

When the host requests asynchronous prefetch for a graph with verified installation identities, the runtime holds the entry ELF, its interpreter and two private Unix packet queues. It checks each remaining object against the installed directory, file type, owner, permissions, layout, identity and recorded verity measurement where available. Each queue receives the same open file descriptions via SCM_RIGHTS in groups of six. Prefetch and launch have separate readers. Explicit grants expand the launch queue into a stable list. Closing or failing a batch releases both queues. The child still validates the ordered file set and the page tables. This reduces the number of simultaneous descriptors in the parent. It does not reduce the guest's required file count or remove the first digest of writable code.

The image verifier accepts a stopped direct child of the app. A restart record must identify the same thread, original futex operation, six arguments, SP and return PC. A fresh kernel wait is bounded and explicitly woken for validation. It does not inherit the old timeout or scheduling order. The ARM64 worker walks frame records only in the original writable stack region. It rebuilds the spacing of complete chains on guarded memory with new signed calls into a fixed routine. It never uses a saved return address as a branch destination. The original image is non-executable. Neither the wait count nor the authenticated return count proves continuation of the old program.

The opt-in X11 checkpoint path also records the creation of local socket pairs and directory watches in an anonymous region. The host checks stopped-child ownership and the current kernel descriptors before accepting a registration. Unsupported or busy endpoints cannot be treated as idle. Restored pairs are tested in both directions and a directory watch must reopen the same filesystem object. The X11 relay verifies a queued reply, drains the FIFO and exchanges another geometry request with the current display. This covers selected local resources. It does not reconnect arbitrary peers, restore a whole X server, or migrate PAC keys.

### ABI50 editor launch experiments

On Android 14 and later the optional ElfHandles.startVerified path checks a snapshot of the command against its bound program, interpreter protocol and descriptor count. Bionic posix_spawn starts the packaged entry in the installation directory with explicit standard streams and close-on-exec defaults. The resolver checks the new PID before serving its file request. The usual ordered descriptor checks and executable page verification still run. A waiter observes exit with WNOWAIT and serializes reaping with termination. This class provides no interactive pipes. PocketLinux keeps ProcessBuilder as the default.

When X11 checkpoint recording is enabled, the GNU adapter observes current main-thread poll calls using glibc backtrace. It records module-relative sites from the outer GLib iteration through the enclosing GTK or Qt application loop. The host can compare a newly started editor with that record. Transient callbacks are excluded. This is a comparison of live dispatch stacks. No recorded address is invoked. A matching signature does not prove continuation at an old machine instruction.

Font advice now inspects both font collections and single-face TrueType and OpenType directories for metadata beyond the initial read. File ownership, file sizes, bounds on the number of tables and byte limits still apply. Hints confer no trust on file contents.

### ABI51 descriptor order and editor waits

New installation records store the executable, interpreter, then aliases in descriptor order. The grouped reader verifies both node order and digests before binding. Older layouts use the existing permutation of lengths, identities and digests. The background reader drains its own socket in one JNI call, closing each group before receiving the next. Its 32 MiB limit spans all groups. The execution socket and all identity and page checks remain independent.

With checkpoint recording enabled, the GNU poll wrapper reports completed waits, readiness, interruptions and whether a tracked call is in progress. Counts apply only to one live process. A restored editor has to enter the recorded event loop and handle new events. The frozen image is still separate from the process that is running the editor. No saved return address or key is installed in that process.

### ABI52 writable library verification and saved wait results

The library resolver can start verifying a pinned file of at least 1 MiB while more opens are pending. It prefers the largest ready file and reserves capacity for discovery. The JNI timing array now has six entries. The last entry counts opens dispatched when the first digest task was taken. Descriptor leases, full digests, ELF dependency checks and entry page validation still apply. Build the library and Java adapter together.

Image mode 53 extends mode 52 with successful returns from reconstructed futex waits. The verifier checks completion and the saved arguments before advancing a copy of the old registers beyond SVC. Status 4 reports an original futex and 5 a restarted wait. The client checks the original syscall, instruction progress and totals against the kernel wait report. A synthetic wake in this isolated verifier does not transfer lock ownership or resume the live editor. The bounded interpreter stops at pointer authentication and leaves the editor process untouched.
