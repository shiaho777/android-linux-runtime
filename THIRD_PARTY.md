# Third-party components

The license in this repository covers its original source. Engine dependencies and Alpine packages retain their respective licenses.

| Component | Source |
| --- | --- |
| Android QEMU port and corresponding build recipe | [QubeVM 7.1.5 source, including its GPL-3.0 license](https://github.com/rhn-1k/QubeVM/tree/a45126697776e1efd4c8d72b94335e88590492ef) |
| QEMU 11.1.3 and dependency notices | [QEMU source and license](https://github.com/qemu/qemu/tree/v11.1.3) |
| Alpine Linux 3.24.4 bootstrap and kernel | [Alpine release sources](https://gitlab.alpinelinux.org/alpine/aports/-/tree/v3.24.4) and [release files](https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/aarch64/) |

The development build extracts the QEMU engine and its shared libraries from the pinned upstream QubeVM APK after verifying its SHA-256. The preparation script records the exact dependency inputs. Before publishing binaries, review the corresponding-source, attribution, and license obligations for the actual artifacts and provide their sources and notices with the release.

The optional ELF policy probe contains an original Alpine BusyBox fixture. The [Alpine BusyBox build recipe](https://gitlab.alpinelinux.org/alpine/aports/-/tree/v3.24.4/main/busybox) includes BusyBox's upstream source and related patches.
