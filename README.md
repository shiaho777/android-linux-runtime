# Android Linux Runtime

Run unchanged ARM64 Alpine packages from a regular Android APK. The runtime library hosts a headless QEMU ARM64 machine with TCG, a guest Linux kernel, a persistent virtual disk, and a serial console. Alpine handles its own ELF loading and package installation.

The Android host requires no root, KVM, or separate runtime app. The demo targets API 36. The guest starts offline unless its caller enables networking for the session. Initial setup downloads the SHA-256-pinned Alpine minirootfs over HTTPS. Guest offline mode applies after setup and leaves the guest without a network adapter.

## Build the demo and SDK

Use JDK 17 or later, Python 3.9 or later, Android SDK 36, Android NDK 28.2.13676358, and `mke2fs` from Android platform tools or e2fsprogs. Set `ANDROID_HOME` to the local SDK root. The preparation step verifies the Android QEMU port, Alpine kernel, initramfs, and modules against exact hashes.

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
