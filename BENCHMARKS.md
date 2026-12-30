# ARM64 execution measurements, 2026-12-20

## Setup

The comparison ran on an Apple M4 Pro host using two ARM64 Android emulators, API 35 with 4 KB pages and API 36 with 16 KB pages. SELinux reported Enforcing. A regular debug app targeted API 36. The VM used the Cortex-A57 CPU model, one TCG vCPU, 384 MiB of RAM and a persistent ext4 disk. The guest had no network adapter. The comparison used the same Alpine 3.24.4 release and jq 1.8.2-r0 binaries for each path. PRoot read an unpacked fixture in the app cache with /dev, /proc and /sys bound. The VM used its own guest kernel and installed disk. Both filesystems and process launch mechanisms differ. These are end-to-end tool invocation measurements.

[Reproduction commands](README.md#reproduce-the-offline-and-performance-tests) run the same commands in rotating order. Each row excludes one warm-up per path and reports the median of nine verified replies, in milliseconds. Times start before sending the request or starting the process. They include the result and exit check. A separate watchdog limits the PRoot process. A preliminary harness using timed process waits quantized short timings to roughly 100 ms and was discarded. The VM and resident PRoot shell were ready before measurement. The VM took 1.346 and 1.402 seconds to boot in these comparisons. New PRoot includes one PRoot startup per job. Resident PRoot uses a shell round trip and launches the requested executable every time.

| Workload | API 35 VM | New PRoot | Resident PRoot | API 36 VM | New PRoot | Resident PRoot |
|---|---:|---:|---:|---:|---:|---:|
| /bin/true | 5.307 | 11.659 | 3.008 | 4.884 | 11.800 | 2.340 |
| jq -n '6 * 7' | 34.831 | 17.099 | 7.995 | 34.523 | 18.721 | 7.549 |
| 2,000 shell checks of /bin/busybox | 80.273 | 425.413 | 435.699 | 76.473 | 426.693 | 421.479 |
| 1,000 shell reads of /etc/alpine-release | 98.335 | 130.476 | 124.947 | 102.144 | 126.068 | 119.704 |
| jq sum of range(0,10000) | 112.963 | 23.816 | 11.468 | 100.385 | 19.430 | 11.697 |

The file checks reuse a hot path. The read loop opens the file on each iteration. Neither loop measures cold disk throughput. The compute case includes jq startup. Relative to the resident PRoot shell, the VM won both filesystem loops and lost the other three workloads. With the measured boot time, four runs of the metadata loop on API 35 or five on API 36 would offset VM startup if the other environment were already warm. This is a projection from the medians.

## Keep the program running

Both engines kept an unchanged jq process running with unbuffered compact output. Each processed one JSON object at a time and returned its input number plus one. The table excludes the initial request on both paths and reports 100 subsequent requests in microseconds. Each reply was validated.

| Host | VM median | VM P95 | PRoot median | PRoot P95 |
|---|---:|---:|---:|---:|
| API 35 | 834.5 | 1,400 | 149.5 | 359 |
| API 36 | 670.5 | 1,175 | 130.5 | 281 |

The standard APK separately ran the same jq field selector as a fresh command and as a resident filter. Each round trip includes guest execution and Android transport. Medians exclude the first reply. The binary case compares every byte on three 1 MiB round trips through /bin/cat.

| Host | VM boot on existing disk | New jq, 20 jobs | First filter reply | Warm filter, 31 jobs | Binary median |
|---|---:|---:|---:|---:|---:|
| API 35 | 1.097 s | 28.141 ms | 41.974 ms | 0.672 ms | 38.124 ms |
| API 36 | 1.047 s | 30.360 ms | 51.125 ms | 0.891 ms | 21.075 ms |

## Validation boundaries

Both standard APK runs verified immediate termination after first boot, installation of signed local packages with apk, package ownership and output after offline console restart, and a separate execution-session restart. Host DNS in the first emulator run failed to resolve the Alpine download server. The tests seeded the same SHA-256-pinned rootfs from the build cache. They did not test online installation. A tmpfs mount, write, read and unmount succeeded inside each guest. The Android app retained its regular privileges. The suite checked literal arguments, separate streams, status 23, missing executable 127, timeouts, output limits, disk exclusion and subsequent successful jobs. The previous full netboot initramfs with an initial agent measured 11,457,076 bytes. The first compact boot archive measured 3,530,284 bytes before the rootfs payload is appended.

The comparison covers Alpine CLI tasks on emulators. It leaves real-device battery use, memory pressure, full Ubuntu XFCE, graphics, native policy tests and interactive latency unmeasured. The existing desktop should retain its current backend until those gaps are addressed.

## Managed runtime experiments, 2026-12-20

These results extend the original comparison above. They were measured on ARM64 Android 15 (API 35, 4 KB) and Android 16 (API 36, 16 KB) emulators with SELinux enforcing. No PRoot libraries are present in the standard APK or AAR. The managed tests use the same Alpine guest with one emulated vCPU. Each configuration uses its own QEMU process. See the [SDK and reproduction commands](README.md#managed-offline-machines).

### ARM64 translation and process reuse

The runtime queries QEMU's TCG statistics over a private QMP socket. In one VM we alternated new processes, a prewarmed worker, another prewarmed worker and new processes. Each timed batch handled 16 distinct JSON inputs using the same unmodified jq executable, command line and expected outputs. Warmup, VM boot and monitor queries are excluded. The block column measures the change in the machine-wide translation block count, which also includes kernel activity.

| Host | New processes, ms | Warm workers, ms | Extra blocks, new | Extra blocks, warm | Ratio of total times |
|---|---:|---:|---:|---:|---:|
| API 35 | 609.195 / 531.381 | 12.201 / 17.626 | 260 / 373 | 43 / 0 | 38.24× |
| API 36 | 558.563 / 608.120 | 14.621 / 10.222 | 152 / 106 | 66 / 3 | 46.96× |

Repeated work avoids much of process startup, loader activity and translation. This result applies to reusable line filters. The engine still uses the pinned upstream TCG translator. No custom code generator or persistent translation cache is claimed.

### Hardware and checkpoint lifecycle

QEMU reported KVM compiled in and inactive on both devices. The app's attempt to open /dev/kvm returned ENOENT on both. MANAGE_VIRTUAL_MACHINE was denied on both. The SDK has an explicit KVM launch path and no silent software fallback. Its successful operation requires testing on a permitted host. No AVF VM ran.

The disk case uses a stopped, single-use [QEMU migration stream](https://www.qemu.org/docs/master/interop/qemu-qmp-ref.html) and holds exclusive ownership of the raw disk. A new engine process restored the same guest boot ID, a tmpfs-only file and a worker that retained its PID and incremented a shell counter from one to two. After a separate in-memory pause, the same worker returned three. Each timing is a single observation. Wake and restore times include a validated reply. The cold start column ends at the initial agent handshake.

| Host | Cold start, ms | Saved bytes | Save, ms | Disk resume, ms | RAM wake, ms |
|---|---:|---:|---:|---:|---:|
| API 35 | 1463.363 | 64,196,510 | 565.292 | 228.869 | 1.970 |
| API 36 | 1993.703 | 65,167,079 | 567.648 | 239.503 | 2.086 |

RAM pause retains allocated memory. Disk resume exceeds the earlier 200 ms target. Graphics sessions and cross-app restart recovery are outside the disk checkpoint contract.

### Shared graphics and host compute

The ARM guest loaded the PCI VirtIO GPU driver and exposed DRM, a render node and a 640 × 480 framebuffer. A separate [ivshmem device](https://www.qemu.org/docs/master/system/devices/ivshmem.html) supplied a shared plane. Port discovery now follows the named virtio channel when enumeration changes. We compared the guest and Android NEON grayscale outputs on every pixel, including the control round trip in the timed operation. The guest implementation stages PCI pixels in ordinary RAM. The host operates directly on the shared plane. The reference and host paths alternated with one warmup and seven timed calls each.

| Host | Guest median, ms | Android median, ms | Ratio | fb0 / Android Surface pixels verified |
|---|---:|---:|---:|---:|
| API 35 | 9.160 | 0.992 | 9.23× | 307,200 / 307,200 |
| API 36 | 7.137 | 0.636 | 11.22× | 307,200 / 307,200 |

The test writes a deterministic pattern to fb0, clears the plane, reads fb0 back, compares every RGB pixel and verifies the converted RGBA output through Android ImageReader. A separate hardware bitmap creation check passed. This 2D path still blits to ANativeWindow. The guest reported VirGL, resource_blob and host_visible disabled. No 3D acceleration, direct cross-kernel HardwareBuffer sharing, panel presentation rate or physical screen latency was established.

### Portable execution

The built-in WASI newline counter and Alpine wc -l both counted 240 newlines in a 65,537-byte input with embedded zeros and a delimiter spanning a buffer boundary. The median over nine paired runs after warmup was 0.333 ms for the built-in module on both devices. Launching wc in the existing guest, transferring input and collecting the result took 12.156 and 10.321 ms. The comparison includes process and transport costs. The module has only two bounded stream calls. It demonstrates a narrow hybrid path, with no general Linux ABI or arbitrary module execution.

### Storage and translation cache profiles

The profile order was 0, 1, 2, 3, 3, 2, 1, 0. Each VM ran a warmup and five measured iterations of each workload. The table reports medians in milliseconds across ten samples per workload. Compute launches jq to sum 0 through 9,999. The write case copies 512 KiB of existing binary data to a temporary file, syncs and checks the size. The small-file case creates 200 files, syncs, checks the last file and removes the directory. Each timing includes guest process launches. No application data is benchmarked.

| Profile | API 35 compute / write / files | API 36 compute / write / files |
|---|---|---|
| 0 ordinary TCG, writethrough | 112.546 / 65.517 / 151.598 | 108.042 / 70.382 / 143.256 |
| 1 single TCG thread, 64 MiB buffer | 119.931 / 66.286 / 145.564 | 113.113 / 68.722 / 145.982 |
| 2 profile 1 with writeback and noatime | 108.720 / 62.644 / 120.636 | 109.818 / 72.807 / 150.186 |
| 3 ordinary TCG, volatile TMPDIR | 105.560 / 48.335 / 76.706 | 108.320 / 55.328 / 91.539 |

Profile 1 reduced the reported translation capacity from roughly 390 MB to 67 MB. Capacity is separate from resident memory. Compute timing worsened on both hosts. Profile 2 did not consistently reduce durable write time. The default remains unchanged. Profile 3 improves disposable work by changing durability. Its temp files disappear on cold boot.

### Verification

Both devices passed first-stop, packages, persist, exec, translation, checkpoint, graphics, portable and profiles checks. Fixtures were supplied via the hash-pinned offline path. API 35 profiles and the portable probe ran during development before the final packaging and lifecycle refinements. API 36 ran all nine on the combined build. Both machines had empty transient directories at shutdown. The build used `python tools/prepare.py` and `./gradlew :demo:assembleDebug :runtime:assembleRelease --max-workers=3`. Ten ARM64 ELF files passed a 16 KiB PT_LOAD alignment check. The final packaging step also added the wasm3 license asset. The graphics modules occupy a separate 2,425,364-byte archive. The main boot archive is now 3,821,124 bytes before appending the root filesystem.

## Original hypotheses and remaining research

1. **Separate translation from computation.** Run the same integer, floating point, memory copy and JSON kernels in a single process for 1, 100 and 10,000 iterations. Record cold translation, hot loops and memory pressure separately. Compare TCG against PRoot and an APK-packaged NDK reference with identical inputs and byte-checked outputs. In a source-built development QEMU, measure translation block reuse and dispatch exits before tuning the code cache. QEMU already implements [direct block chaining](https://www.qemu.org/docs/master/devel/tcg.html). Count the cost that remains. A larger cache has to justify its RSS on a phone.
2. **Test hardware virtualization on eligible systems.** Keep the same guest request protocol behind an engine interface and first verify transport, disk ownership and thermal behavior on a system integration with explicit access. Android's [Linux Terminal](https://source.android.com/docs/core/virtualization/usecases) uses AVF. The [AOSP permission declarations](https://android.googlesource.com/platform/packages/modules/Virtualization/+/refs/heads/main/android/android.system.virtualmachine.res/AndroidManifest.xml) limit VM management and custom guest access. An ordinary APK still needs a working TCG path.
3. **Measure narrow host compute services.** Try a prepackaged Android image decoder for one guest application. Pass bounded data and opaque buffer handles over a separate channel. Give the service no arbitrary host file paths, shell commands or guest-supplied executable code. Compare total latency including copies, synchronization and color conversion at several image sizes. This needs an adapter for the specific library and cannot accelerate arbitrary ELF programs.
4. **Compare suspended and cold sessions.** Prototype a private base image and a per-disk writable overlay. Test a quiescent state before starting user processes. Pair RAM, device state and disk generation. Invalidate on kernel, engine or network policy changes. Restore only if the generation matches. Test power loss, stale files, clock and entropy freshness. [QEMU internal VM snapshots](https://www.qemu.org/docs/master/system/images.html) require writable qcow2 storage. The current disk is raw ext4. Include resume I/O in the comparison with the roughly one-second measured boot.
5. **Prove one desktop frame before migrating the desktop.** Start with a guest-side X11 client and a private display channel. Compare a software reference with [virtio-gpu](https://www.qemu.org/docs/master/system/devices/virtio/virtio-gpu.html) blob resources and explicit synchronization. Validate format, reuse and release with frame IDs. Guest file descriptors and Android AHardwareBuffer handles belong to separate kernels. An explicit resource broker would have to bridge them. Require a working Ubuntu XFCE image, input, resize, file sharing, sleep, shutdown and recovery on the same physical device as PRoot before changing the default.

## Packaged ARM64 and Ubuntu XFCE, 2026-12-20

The new executable path uses the project's ARM64 entry assembly and ELF loader in a dedicated Android app process. It allows the installed jq and iconv binaries with packaged musl. The original jq executable has SHA-256 `5304eeafcbfade58c77332be2759081c292c0a730e64e4f2cd6b655ed85b9027`. The CLI, libjq, Oniguruma, musl and iconv in the regular debug APK and release AAR matched the extracted Alpine files byte for byte. Neither regular artifact included PRoot. An early BusyBox wc run in the Android app exited 159 (SIGSYS). The installed tool set excludes BusyBox. No kernel policy changes were made.

### CPU comparisons

`tools/compare.py --arm64` used the same Alpine 3.24.4 jq 1.8.2 on two ARM64 emulators with SELinux Enforcing and host GPU translation on an Apple M4 Pro. The test rotates execution order, discards the first round, checks the exact sum for n from 10001 to 10024 and reports median / nearest-rank P95 in milliseconds. Each command launches jq with `-n` and an expression containing n. Each worker receives n on stdin and evaluates `[range(0;.)] | add` with unbuffered output. Command times include process startup and response collection. The worker times include transport. VM boot and the initial setup of the library links are outside both measurements.

| Execution | API 35, 4 KB | API 36, 16 KB |
|---|---:|---:|
| New command in TCG guest | 99.937 / 105.170 | 94.441 / 98.938 |
| New PRoot and jq | 18.804 / 20.290 | 17.391 / 19.461 |
| New jq from resident PRoot shell | 10.491 / 12.117 | 9.690 / 11.458 |
| New jq via ARM64 entry | 6.681 / 7.555 | 5.854 / 6.275 |
| Resident TCG jq | 72.822 / 74.864 | 67.967 / 70.270 |
| Resident PRoot jq | 3.195 / 3.425 | 3.081 / 3.339 |
| Resident ARM64 jq | 3.109 / 3.443 | 3.108 / 3.296 |

The direct command saved 36.3% and 39.6% relative to starting jq from the resident PRoot shell. Resident jq changed by −2.7% and +0.9% against PRoot. There is no established steady-state advantage. Existing TCG programs do not automatically use the opt-in Android path. The trust and filesystem models differ.

### Desktop and GLX

The test used the original PocketLinux Ubuntu XFCE 25.04 ARM64 archive plus the X packages in `tools/ubuntu.py`. The generated 380,014,592-byte image has SHA-256 `2c16eb83e64db3d876920141d01e069aa4b6a9646c425e5512f03c53ba1b38ad` with mksquashfs 4.7.5. The two-vCPU VM used Xorg modesetting, glamor, DRI3, Mesa 25.0.3 and VirtIO GPU VirGL. The Android launcher's Epoxy context negotiation reached GLES 3.0 with the renderer's version 3 callbacks. The guest reported cap sets 1 and 2 and disabled resource_blob and host_visible. Xorg reported unavailable physical mouse, keyboard and libinput drivers. The demo uses XTest input. The test required xfce4-session, xfwm4, xfdesktop, xfce4-panel, Mousepad, a nonuniform frame and an unsaved-document title after input. API 35 also passed the Xvfb path.

| Observed in one run | API 35 | API 36 |
|---|---:|---:|
| Start of openUbuntu to captured desktop with Mousepad focus | 19.504 s | 25.305 s |
| VirGL glxgears, two consecutive five-second samples | 191.116, 265.399 FPS | 138.689, 230.544 FPS |
| llvmpipe glxgears, two consecutive five-second samples | 39.719, 48.998 FPS | 32.125, 51.234 FPS |
| Ratio of mean application rates | 5.15× | 4.43× |

Each run verified the renderer with glxinfo, then used unmodified glxgears at 320 × 240 on the same 640 × 480 Xorg display. VirGL ran first. The second invocation forced software GL for the application with two llvmpipe threads. A 14-second guest timeout terminated each workload after the samples. Xorg itself retained glamor. The exclusive capture channel was closed for these tests. The results measure GLX application loops, with short samples, fixed order and considerable warm-up effects. The startup measurement includes disk verification, boot, polling and first capture, excludes image creation and transfer, and has no matched PRoot desktop control.

API 35 interactive validation separately confirmed Android touch and keyboard input in Mousepad. A continuously captured SurfaceView had 127 distinct SurfaceFlinger presentation timestamps over 4.349679 s, or 28.97 intervals/s, including repeated content. The final XDamage version posted 7 frames during 141 polls between 30.195 and 35.228 s, and zero frames during 141 polls between 35.228 and 40.254 s after editing stopped. The client continues to poll. Each changed frame still requires XGetImage and a blit. No direct SurfaceControl scanout or matched frame-latency result was established.

Both emulators passed `first-stop --cached`, `packages`, `persist`, `exec`, `arm64` and `virgl`. API 35 also passed `graphics` with all 307,200 pixels matched in framebuffer and Surface checks. The Android SDK and demo were built with `python tools/prepare.py` and `./gradlew :demo:assembleDebug :runtime:assembleRelease --max-workers=3`. The comparison used the optional PRoot build and was followed by a regular build. These records cover emulators only. Desktop resizing, physical hardware support, shared files, full IME, long-running reliability, user-data migration and a paired PocketLinux desktop comparison remain open.

## Unmodified Ubuntu executables and shared scanout, 2026-12-20

ARM64 Android emulators, SELinux enforcing. The Ubuntu 25.04 input digest was `5df841cd8b0cd9c4b93332a76fa28390288c80a1953a2a42fbe3e6754382de2d`. The SquashFS desktop digest was `2c16eb83e64db3d876920141d01e069aa4b6a9646c425e5512f03c53ba1b38ad`. Use the optional ELF build described in README with /usr/bin/{cat,wc,sort,uniq,tr,cut,base64,gzip,head,seq,mawk} as separate programs. Run `python tools/compare.py "$SERIAL" ../pocket-linux --elf` and optionally `--long-mawk` in place of `--elf`. Rebuild normally and run `python tools/verify_elf.py` before using the demo.

All eleven fixed input cases matched PRoot byte for byte on each emulator. Ordinary APK and release AAR each matched all eleven original ELF digests. PRoot uses the original GNU loader and libraries. Direct execution uses the same program bytes with musl and compatibility libraries, runs under the Android app UID and has different filesystem and libc semantics. The GNU loader path encountered SIGSYS on set_robust_list. Unsupported symbols such as GNU regex interfaces still limit coverage. No unmodified GUI app was validated on this direct path.

Times include child launch, computation and output collection. Each cell is median / nearest rank p95 in ms, with one discarded warmup followed by 24 rounds of rotating order and checked output. The resident case starts each command through a running PRoot shell. seq printed 300 + round lines, mawk summed integers from zero up to the indicated count + round, exclusive.

| Android and workload | New PRoot | Resident PRoot | ARM64 direct |
| --- | ---: | ---: | ---: |
| 15, 4 KB, seq | 15.223 / 24.850 | 5.623 / 12.473 | 3.122 / 7.898 |
| 15, 4 KB, mawk 200k | 17.871 / 23.407 | 9.007 / 14.716 | 6.072 / 7.956 |
| 16, 16 KB, seq | 18.282 / 27.593 | 7.405 / 10.432 | 3.039 / 6.087 |
| 16, 16 KB, mawk 200k | 19.535 / 27.639 | 8.966 / 14.447 | 6.150 / 9.497 |
| 16, 16 KB, mawk 10M | 166.817 / 183.700 | 157.172 / 165.678 | 145.086 / 164.301 |

The 10M workload reduced the median by 7.7% relative to resident PRoot. Its p95 was close to the baseline. These samples cannot predict throughput across other programs or devices.

On API 35, fresh VM processes with the same verified image and persistent overlay ran in order cold, parallel, parallel, cold. Elapsed seconds were 34.965, 24.704, 33.959, 30.360. Mean time fell from 32.663 to 29.332 s (10.2%). The timer includes disk verification, VM startup, process readiness, sampling and a nonempty capture with Mousepad focused. It excludes image creation, transfer and final Android presentation. Host caches were retained. The profiles change both vCPU count and launch order. The second parallel sample was slower than the last sequential sample. Sequential remains the default. API 36 initially showed Mousepad without focus. The test now requests bounded WM_CLASS activation when needed and verifies focus before input. The successful rerun acquired focus automatically, leaving that recovery branch unverified on Android.

The shared scanout check used VirGL, glamor and a 640 × 480 Android hardware buffer. On both emulators, all 307,200 RGB pixels matched XGetImage, including 51,041 colored pixels, and 444 pixels changed after additional typing. The 12 paired samples per emulator measured XGetImage capture into ivshmem versus a synchronized offscreen GLES draw from the shared buffer. Median times were 62.829 vs 1.057 ms on API 35 and 50.172 vs 0.903 ms on API 36. Only the validation path reads back the GPU result. The timing excludes damage polling and actual display. The interactive path still draws to an Android window. Neither driver-internal copies nor presentation latency were measured. VirtIO resource_blob and host_visible were absent. No direct SurfaceFlinger submission, physical-device result or end-to-end zero-copy guarantee follows from this check.

## Post-install Ubuntu programs, XFCE checkpoints and display layers, 2026-12-21

Android 16 ARM64 emulator, API 36, 16 KiB pages, SELinux enforcing. No host root privileges or policy changes. The host was busy with other workloads. Do not compare absolute times across days or between the two independent desktop runs. The Ubuntu rootfs and SquashFS hashes are the same as in the preceding section.

### Post-install ARM64

The stock build's program manifest contained jq and iconv. After Android installation the comparison task imported 19 digest-pinned Ubuntu executables. The reference used the identical Ubuntu files and original loader and libc in a PRoot filesystem. Direct execution used the project ELF entry with packaged musl, gcompat and the C23 adapter. All 19 samples matched the PRoot output byte for byte, including gzip. The additional programs were paste, basename, expand, tail, date, od, uname and printf. Separate smoke checks rejected an incorrect digest and processed two lines through the imported paste executable. Starting the standalone musl binary directly on the 16 KiB emulator had returned 135. No change to the Android syscall policy was attempted.

Each measurement includes a command start, workload and output collection after installation. The two shorter runs and the long run used one warmup and 24 measured rounds each. Order rotated. Times are median / p95 in milliseconds. Commands and loop counts follow the preceding section, using `--installed` and `--installed --long-mawk`.

| Workload | Fresh PRoot | Resident PRoot | Direct | Median reduction vs resident |
| --- | ---: | ---: | ---: | ---: |
| seq | 44.951 / 103.569 | 15.818 / 55.053 | 5.875 / 16.523 | 62.9% |
| mawk 200k | 40.982 / 82.173 | 18.625 / 39.449 | 8.368 / 28.655 | 55.1% |
| mawk 10M | 362.566 / 594.199 | 303.383 / 529.350 | 287.630 / 424.822 | 5.2% |

A separate repeat after adding per-program dependency directories and ELF validation matched all 19 outputs again. The 24 measured seq rounds had medians 85.849 / 33.247 / 8.848 ms (fresh / resident / direct), and mawk 200k had 59.972 / 35.857 / 11.973 ms. This spread illustrates why the runs are kept separate. The 10M workload was measured in the first series only.

The smaller long-loop difference is well within the observed spread. The results do not establish a general CPU throughput advantage. The measurements exclude installation and checksum costs. User-supplied desktop applications, shared files and the complete GNU ABI have no equivalent acceptance.

### Ubuntu XFCE resume

The offline Xvfb profile migrated guest RAM, devices and the 4 MiB ivshmem region. Each round consumed one private snapshot and started a new QEMU process. The app process stayed alive. The guest boot ID and XFCE and Mousepad process IDs survived. The editor contained an unsaved change before suspension. The test took the first post-resume capture, sent eight letters and captured again until pixels changed. With the display worker preserved, the test measured 478 changed pixels in the editor region on every round. A separate comparison imported /usr/bin/tput and libtinfo.so.6 from the restored guest and ran the unchanged executable under the host app UID. Its version matched the guest output, ncurses 6.5.20250216.

| Display worker | Cold capture, s | State sizes, decimal MB | Save, s | Resume through visible input change, s |
| --- | ---: | --- | --- | --- |
| Reopen after restore | 31.517 | 259.2, 270.1, 278.6 | 2.280, 2.187, 2.219 | 4.869, 2.146, 3.554 |
| Retain across restore | 74.463 | 266.2, 269.8, 272.3 | 3.320, 2.460, 2.396 | 6.954, 4.714, 4.255 |

The cold timer includes verification, kernel and desktop startup through a nonempty capture with Mousepad focused. The resume timer starts after checkpoint creation and includes response to new input in guest pixels. Neither timer waits for Android presentation. The independent samples do not establish a relative advantage of retaining the display worker. Earlier runs encountered a display-worker timeout and a guest readiness command timeout. The software profile disables GLX and Composite, records X socket readiness and uses bounded timeouts. VirGL sessions reject hibernation. Losing the Android process discards the resume opportunity.

An interactive desktop-resume check typed an unsaved line and backgrounded the activity. QEMU PID 8251 exited after saving 284,302,316 bytes. The Android process remained PID 8219. Returning to the same task started QEMU PID 8502. The first Surface post occurred 3,162 ms after starting resume on the worker. An Android screenshot confirmed the first line remained and a second line could be typed. This is a single return-to-task observation, excluding Home-to-snapshot time and Android activity scheduling.

### SurfaceControl

The triple-buffer mode rendered one GLES pass into each available hardware buffer. The log recorded 52 submissions, 52 commits, 52 completed transactions, 51 releases and no pool starvation at one sample. An early counter observed 41 distinct signaled timestamps at that point. It skipped pending fences. The final implementation waits for them on a separate executor for up to 250 ms. A later SurfaceFlinger dump from that interactive run had 64 distinct presentation timestamps, over a longer interval.

Front-buffer mode used the imported VirGL hardware buffer directly with no consumer GLES pass. The emulator supported front-buffer and composer-overlay usage. SurfaceFlinger reported the same buffer ID 34119220199424 on the Ubuntu-VirGL layer at frame numbers 101 and 152. A 72.099 s sample including startup and idle time recorded 54 submissions, 54 commits, 54 completions, 54 distinct present-fence signal times, one delayed fence and zero unknown fences. A SurfaceFlinger latency dump from the same layer contained 54 distinct valid presentation timestamps. Both modes displayed two typed lines in Android screenshots. These are functional checks at 640 × 480. A presented transaction need not contain new content. Front-buffer writes can tear. The emulator does not establish physical hardware overlay use, the absence of copies inside guest rendering or the compositor, frame rate under sustained load, or latency relative to PRoot.

## Native X11 clients and desktop restoration, 2026-12-21

Android 16 ARM64 emulator, 16 KiB pages, SELinux enforcing, busy host. The local Ubuntu 25.04 fixture contains 51 verified files. A separate export for Mousepad and xset from the original archive selected 70 files. Only the dependency graph was tested for native Mousepad.

The benchmark used the same Xvfb instance, original Ubuntu executables, one discarded warm-up pair and ten alternating pairs per workload. Each measurement includes a new process. PRoot used the Ubuntu libraries. Native execution used the Android UID and the musl compatibility layer. Installation and server boot were outside the timer. The comparison preceded the addition of the fopen wrapper and the XCalc resource packaging fix. The final build separately passed the GUI and filesystem tests.

| Workload | Fresh PRoot median | Native median | Time reduction | Faster pairs |
| --- | ---: | ---: | ---: | ---: |
| xset q through process completion | 70.540 ms | 50.153 ms | 28.9% | 7/10 |
| xeyes 480 × 320 through first capture with over 50,000 changed pixels | 158.493 ms | 122.611 ms | 22.6% | 9/10 |

The second timer includes desktop capture and excludes Android presentation. Each client received WM_DELETE_WINDOW and the test required a return to the blank baseline. The regular build imported xset with six automatically resolved libraries from the running guest. Moving the pointer changed 6,638 xeyes pixels. Two ico frames differed at 8,112 pixels. Taps on xcalc produced 56 for 7 × 8. The X server warned about the calculator icon, 8x13 font and font set. The test used the fixed font.

The initial resume check failed to observe a second edit. The revised test enters a newline and ten distinct per-round letters, polls the editor area, and compares the updated GPU pixels. The saved images show three successive lines. All rounds retained boot identity and both application and session PIDs. Each round zeroed the shared plane while stopped. The first restored GLES readback matched all 307,200 pixels before the next capture. Restore times are cumulative from resume, ending at the draw call, fresh capture, and verified new edit respectively.

| Round | Snapshot bytes | Save ms | Restored draw ms | Fresh capture ms | Verified edit ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 | 267857060 | 3283.027 | 3044.455 | 3748.157 | 6465.326 |
| 2 | 281374421 | 2439.763 | 1289.327 | 1557.655 | 2951.908 |
| 3 | 282177131 | 3015.281 | 1409.210 | 2044.775 | 4136.232 |

These offscreen measurements cover software XFCE and Android graphics reconstruction. They exclude guest VirGL state, physical display timing and real-device performance. This run took 121.122 seconds from opening the cold VM through the initial desktop capture. No matched PRoot XFCE restoration or cold-start comparison was performed.

## Native Android editor sessions and live VirGL restoration, 2026-12-21

Android 16 ARM64 emulator with 16 KiB pages and enforcing SELinux. Host load varied considerably. Each comparison paired fresh PRoot and direct processes on the same running Lorie server. A warm-up pair preceded eight alternating pairs per editor. Both paths used the same unmodified Ubuntu executable, fonts, C.UTF-8 locale request, display geometry and document contents. Native execution used musl and the compatibility library. PRoot used the GNU loader and --sysvipc. The final Qt sample used dedicated plug-in directories on both paths. Earlier trials with missing locale data or a broad plug-in search path are excluded.

| Editor and workload | PRoot median ms | Native median ms | Reduction |
| --- | ---: | ---: | ---: |
| Mousepad first bright frame | 384.385 | 101.275 | 73.7% |
| Mousepad through saved file | 732.644 | 433.866 | 40.8% |
| FeatherPad first bright frame | 668.963 | 291.666 | 56.4% |
| FeatherPad through saved file | 1083.409 | 639.782 | 40.9% |

The 640 × 480 ImageReader sampled every eighth pixel in both axes and required more than 1,200 bright samples following an empty baseline. The timer excludes APK setup, X server startup and installation. This measures the first visible editor area. Physical display latency and complete layout were outside the measurement. The save timer includes fixed waits of 150 and 120 ms, simulated keyboard input, Ctrl+S and reading the expected document. All 36 launches including warm-ups saved and closed with exit code zero. Native first-frame latency was lower in 8/8 Mousepad pairs and 7/8 FeatherPad pairs. Native FeatherPad ranged from 112 to 1,095 ms. The ordinary lab APK separately passed keyboard input, save and cold process reopen checks for both editors. It embeds 92 GTK files and 90 Qt files. These results cover the selected documents and tools only.

A separate QEMU test ran glxgears using the VirGL renderer under XFCE. The first attempt found no animation and the second relied on a window class that was missing despite a focused glxgears title. The completed test checked the running process, active title and moving pixels before pausing. With the VM stopped in memory, it destroyed Android EGL resources, created a new renderer and compared the entire restored scanout before continuing the VM.

| Round | Attach and validation ms | Different paused pixels | Colored pixels changed after resume |
| --- | ---: | ---: | ---: |
| 1 | 15.667 | 0 | 8037 |
| 2 | 10.491 | 0 | 7541 |
| 3 | 8.322 | 0 | 7131 |

The same glxgears PID survived. These offscreen timings cover Android reattachment and readback only. VirGL resources stayed resident inside QEMU. There was no disk serialization or cross-process restoration of the 3D context.
