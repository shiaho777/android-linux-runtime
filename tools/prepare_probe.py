import os
from pathlib import Path
import subprocess
import tarfile

from prepare import PROJECT, download

ROOTFS = "alpine-minirootfs-3.24.4-aarch64.tar.gz"
STATIC = "busybox-static-1.37.0-r31.apk"
STATIC_SHA256 = "965777e06b94bf11981d5f4ecdfcd577879f4b0dda544294d1dd3f72b217bc75"
SHA256 = "4b14c18f7e90a063b61462ea1462a5732c154bf6adad594974fe6487cd98a8de"


def main():
    sdk = Path(os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or Path.home() / "Library/Android/sdk")
    ndk = Path(os.environ.get("ANDROID_NDK_HOME") or sdk / "ndk/28.2.13676358")
    clang = next(ndk.glob("toolchains/llvm/prebuilt/*/bin/aarch64-linux-android26-clang"))
    base = PROJECT / "demo/build/native-probe"
    assets = base / "assets"
    libraries = base / "jni/arm64-v8a"
    assets.mkdir(parents=True, exist_ok=True)
    libraries.mkdir(parents=True, exist_ok=True)
    rootfs = download("https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/aarch64/", ROOTFS, SHA256)
    with tarfile.open(rootfs) as archive:
        for path, target in (("./bin/busybox", "alpine-busybox"), ("./lib/ld-musl-aarch64.so.1", "alpine-musl")):
            with archive.extractfile(path) as content:
                (assets / target).write_bytes(content.read())
    static = download("https://dl-cdn.alpinelinux.org/alpine/v3.24/main/aarch64/", STATIC, STATIC_SHA256)
    with tarfile.open(static, ignore_zeros=True) as archive:
        with archive.extractfile("bin/busybox.static") as content:
            (assets / "alpine-busybox-static").write_bytes(content.read())
    subprocess.run([str(clang), "-Wall", "-Wextra", "-Os", "-fPIE", "-pie",
                    str(PROJECT / "native/exec_probe.c"),
                    "-o", str(libraries / "liblinux_exec_probe.so")], check=True)
    subprocess.run([str(clang), "-Wall", "-Wextra", "-Werror", "-O2", "-fPIE", "-pie",
                    str(PROJECT / "native/elf_start.c"), str(PROJECT / "native/enter_elf.S"),
                    "-o", str(libraries / "liblinux_elf_start.so")], check=True)


if __name__ == "__main__":
    main()
