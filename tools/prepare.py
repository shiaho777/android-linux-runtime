import gzip
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import urllib.request
import zipfile

from elf_bundle import bundle
from elf_integrity import build_integrity
from fixed_loader import build_fixed_loader
from gnu_adapter import build_gnu_adapter
from PySquashfsImage import SquashFsImage

PROJECT = Path(__file__).resolve().parents[1]
BUILD = PROJECT / "runtime" / "build" / "engine"
ALPINE = "https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/aarch64/netboot-3.24.4/"
RELEASE = "https://github.com/rhn-1k/QubeVM/releases/download/7.1.5/"
BACKEND_APK = "qube-arm-q11.1.3-android-arm64-v8a-release.apk"
BACKEND_HASH = "ecb2e6ac3025a2a40572bd49a16c48df6d479eb4f092caec199df58328af7ae2"
BOOT_FILES = {
    "vmlinuz-virt": "cd05fed9e617b5df93dc62ece9b78c422fd94e9b432a2f7c092714b139d5eef4",
    "modloop-virt": "a726889467d1d4fefa4ba1ed710f28b9db1fbd019ca3eba2d4c6c65b33536343",
}
LIBRARIES = (
    "libcompat-qube.so", "libcompat-musl.so", "libepoxy.so", "libglib-2.0.so",
    "libpixman-1.so", "libqemu-system-aarch64.so", "libvirglrenderer.so",
)


def download(base, name, expected):
    target = BUILD / "downloads" / name
    target.parent.mkdir(parents=True, exist_ok=True)
    if target.is_file() and hashlib.sha256(target.read_bytes()).hexdigest() == expected:
        return target
    temporary = target.with_suffix(".partial")
    try:
        with urllib.request.urlopen(base + name, timeout=60) as response, temporary.open("wb") as out:
            shutil.copyfileobj(response, out)
        if hashlib.sha256(temporary.read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"Checksum mismatch: {name}")
        temporary.replace(target)
    finally:
        temporary.unlink(missing_ok=True)
    return target


def cpio_entry(out, inode, name, mode, content):
    path = name.encode() + b"\0"
    fields = (inode, mode, 0, 0, 1, 0, len(content), 0, 0, 0, 0, len(path), 0)
    header = b"070701" + "".join(f"{value:08x}" for value in fields).encode()
    out.write(header + path + bytes(-(len(header) + len(path)) % 4))
    out.write(content + bytes(-len(content) % 4))


def boot_modules(modloop):
    with SquashFsImage.from_file(str(modloop)) as image:
        base = "/modules/6.18.60-0-virt/"
        files = {entry.path: entry for entry in image}
        deps = files[base + "modules.dep"].read_text()
        dependencies = dict((name, modules.split()) for name, _, modules in (line.partition(":") for line in deps.splitlines()))
        ordered = {}

        def add(name):
            if name in ordered:
                return
            for dependency in dependencies[name]:
                add(dependency)
            ordered[name] = files[base + name].read_bytes()

        add("kernel/drivers/virtio/virtio_mmio.ko")
        add("kernel/drivers/block/virtio_blk.ko")
        add("kernel/drivers/net/virtio_net.ko")
        add("kernel/fs/ext4/ext4.ko")
        basic = list(ordered.items())
        add("kernel/drivers/gpu/drm/virtio/virtio-gpu.ko")
        add("kernel/fs/squashfs/squashfs.ko")
        add("kernel/fs/overlayfs/overlay.ko")
        return basic, list(ordered.items())[len(basic):]


def guest_agent(clang, libraries):
    package = download("https://dl-cdn.alpinelinux.org/alpine/v3.24/main/aarch64/",
                       "musl-dev-1.2.6-r3.apk", "45afe0a9f78de3402b6b5d11f5153ed955bf59d59b45344d9c3fed9f4bbf2f66")
    with tempfile.TemporaryDirectory(dir=BUILD) as temp:
        root = Path(temp)
        with tarfile.open(package, ignore_zeros=True) as archive:
            for member in archive:
                if member.isfile() and (member.name.startswith("usr/include/") or
                                        member.name in ("usr/lib/crt1.o", "usr/lib/libc.a")):
                    path = root / member.name
                    if not path.resolve().is_relative_to(root):
                        raise ValueError(member.name)
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(archive.extractfile(member).read())
        subprocess.run([str(clang.with_name("clang")), "--target=aarch64-linux-musl", "-fuse-ld=lld",
                        "-Wall", "-Wextra", "-Werror", "-Os", "-static", "-nostdlib", "-nostdinc",
                        "-isystem", str(root / "usr/include"), str(root / "usr/lib/crt1.o"),
                        str(PROJECT / "native/guest_exec.c"), str(PROJECT / "native/guest_frame.c"), str(root / "usr/lib/libc.a"),
                        "-o", str(root / "guest-exec")], check=True)
        subprocess.run([str(clang.with_name("clang")), "--target=aarch64-linux-musl", "-fuse-ld=lld",
                            "-Wall", "-Wextra", "-Werror", "-Os", "-shared", "-fPIC", "-nostdlib", "-nostdinc",
                            "-Wl,-z,max-page-size=65536", "-isystem", str(root / "usr/include"),
                            str(PROJECT / "native/compat.c"), str(PROJECT / "native/ubuntu_fs.c"), str(PROJECT / "native/ubuntu_lfs.S"),
                            "-mno-outline-atomics", str(PROJECT / "native/ubuntu_atomic.c"),
                            str(PROJECT / "native/ubuntu_process.c"), str(PROJECT / "native/ubuntu_cpp.c"), str(PROJECT / "native/ubuntu_limits.c"), "-o", str(libraries / "libalr_c23.so")], check=True)
        return (root / "guest-exec").read_bytes()


def build_wasi(clang, libraries):
    engine = download("https://codeload.github.com/wasm3/wasm3/tar.gz/refs/tags/",
                      "v0.5.0", "b778dd72ee2251f4fe9e2666ee3fe1c26f06f517c3ffce572416db067546536c")
    with tempfile.TemporaryDirectory(dir=BUILD) as work:
        src = Path(work)
        with tarfile.open(engine) as archive:
            for item in archive:
                path = Path(item.name)
                if item.isfile() and path.parent == Path("wasm3-0.5.0/source") and path.suffix in (".h", ".c"):
                    (src / path.name).write_bytes(archive.extractfile(item).read())
        module = src / "lines.wasm"
        subprocess.run([str(clang.with_name("clang")), "--target=wasm32", "-Oz", "-nostdlib",
                        "-Wl,--no-entry,--export=run,--max-memory=131072", str(PROJECT / "native/wasi_lines.c"),
                        "-o", str(module)], check=True)
        (src / "lines.h").write_text("static const uint8_t program[] = {" +
                                       ",".join(map(str, module.read_bytes())) + "};\n")
        sources = [str(p) for p in sorted(src.glob("m3_*.c")) if not p.name.startswith("m3_api_")]
        subprocess.run([str(clang), "-O2", "-shared", "-fPIC", "-fvisibility=hidden",
                        "-I", str(src), "-Dd_m3MaxLinearMemoryPages=2",
                        str(PROJECT / "native/host_wasi.c"), *sources, "-lm",
                        "-o", str(libraries / "libalr_wasi.so")], check=True)


def build_arm64_tools(libraries):
    base = "https://dl-cdn.alpinelinux.org/alpine/v3.24/"
    files = [
        ("releases/aarch64/", "alpine-minirootfs-3.24.4-aarch64.tar.gz",
         "4b14c18f7e90a063b61462ea1462a5732c154bf6adad594974fe6487cd98a8de",
         {"./lib/ld-musl-aarch64.so.1": "libalr_musl.so", "./usr/bin/iconv": "libalr_iconv.so"}),
        ("main/aarch64/", "oniguruma-6.9.10-r0.apk",
         "df2b17f23b16edb362db6cc4750c4e51afe91573616c2c123365b94fdec29036",
         {"usr/lib/libonig.so.5.5.0": "libalr_onig.so"}),
        ("main/aarch64/", "jq-1.8.2-r0.apk",
         "1c146410d19ea643e81414352bc259ef9d2bf75d8c7208334614cca124a13f43",
         {"usr/lib/libjq.so.1.0.4": "libalr_jq.so", "usr/bin/jq": "libalr_jq_cli.so"}),
    ]
    for directory, package, digest, images in files:
        with tarfile.open(download(base + directory, package, digest), ignore_zeros=True) as archive:
            for path, output in images.items():
                image = archive.extractfile(path).read()
                if image[:6] != b"\x7fELF\x02\x01" or image[16:20] != b"\x03\x00\xb7\x00":
                    raise ValueError(f"Unexpected ARM64 executable {path}")
                (libraries / output).write_bytes(image)


def prepare():
    sdk = Path(os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or Path.home() / "Library/Android/sdk")
    ndk = Path(os.environ.get("ANDROID_NDK_HOME") or sdk / "ndk/28.2.13676358")
    clang = next(ndk.glob("toolchains/llvm/prebuilt/*/bin/aarch64-linux-android26-clang"))
    libraries = BUILD / "jni" / "arm64-v8a"
    assets = BUILD / "assets" / "linux-runtime"
    libraries.mkdir(parents=True, exist_ok=True)
    assets.mkdir(parents=True, exist_ok=True)
    backend = download(RELEASE, BACKEND_APK, BACKEND_HASH)
    with zipfile.ZipFile(backend) as archive:
        for library in LIBRARIES:
            (libraries / library).write_bytes(archive.read(f"lib/arm64-v8a/{library}"))
        (assets / "keymaps").mkdir(exist_ok=True)
        (assets / "keymaps/en-us").write_bytes(archive.read("assets/roms/keymaps/en-us"))
    subprocess.run([str(clang), "-Os", "-fPIE", "-pie", "-Wl,-rpath,$ORIGIN", "-Wl,--export-dynamic-symbol=virgl_renderer_init", "-Wl,--export-dynamic-symbol=virgl_renderer_resource_create",
                    "-Wl,--export-dynamic-symbol=virgl_renderer_resource_unref",
                    "-Wl,--export-dynamic-symbol=virgl_renderer_resource_get_info_ext",
                    "-Wl,--export-dynamic-symbol=virgl_renderer_submit_cmd",
                    str(PROJECT / "native/launcher.c"), str(PROJECT / "native/scanout.c"), "-lGLESv3", "-landroid", "-lEGL", "-ldl", "-o", str(libraries / "liblinux_runtime.so")], check=True)
    subprocess.run([str(clang), "-O3", "-shared", "-fPIC", str(PROJECT / "native/host_frame.c"),
                    str(PROJECT / "native/receive_gpu.c"), "-lEGL", "-lGLESv3", "-landroid",
                    "-o", str(libraries / "libalr_frame.so")], check=True)
    build_arm64_tools(libraries)
    build_fixed_loader(clang, libraries, download)
    build_gnu_adapter(clang, libraries, download)
    agent = guest_agent(clang, libraries)
    programs = bundle(libraries, assets, clang.parent / "llvm-readelf", download)
    (BUILD / "alr_programs.h").write_text("".join('{"%s", "%s", "%s", %d},\n' % row for row in programs))
    build_integrity(clang, libraries, assets, download, BUILD)
    subprocess.run([str(clang), "-Wall", "-Wextra", "-Werror", "-O2", "-fPIE", "-pie",
                    str(PROJECT / "native/ubuntu_ldconfig.c"), "-o", str(libraries / "libalr_ldconfig.so")], check=True)
    build_wasi(clang, libraries)
    boot = {name: download(ALPINE, name, checksum) for name, checksum in BOOT_FILES.items()}
    shutil.copyfile(boot["vmlinuz-virt"], assets / "vmlinuz")
    package = download("https://dl-cdn.alpinelinux.org/alpine/v3.24/main/aarch64/",
                       "busybox-static-1.37.0-r31.apk", "965777e06b94bf11981d5f4ecdfcd577879f4b0dda544294d1dd3f72b217bc75")
    with tarfile.open(package, ignore_zeros=True) as archive:
        busybox = archive.extractfile("bin/busybox.static").read()
    modules, graphics = boot_modules(boot["modloop-virt"])
    with (assets / "initramfs").open("wb") as out:
        for i, folder in enumerate(("dev", "proc", "sys", "bin", "sbin", "usr", "usr/bin", "usr/sbin", "runtime-modules")):
            cpio_entry(out, i + 1, folder, 0o40755, b"")
        cpio_entry(out, 10, "bin/busybox", 0o100755, busybox)
        cpio_entry(out, 11, "init", 0o100755, (PROJECT / "tools/guest-bootstrap").read_bytes())
        cpio_entry(out, 12, "runtime-init", 0o100755, (PROJECT / "tools/guest-init").read_bytes())
        cpio_entry(out, 13, "runtime-exec", 0o100755, agent)
        for i, (name, content) in enumerate(modules):
            cpio_entry(out, i + 14, f"runtime-modules/{i:02}-{Path(name).name}", 0o100644, content)
        cpio_entry(out, 0, "TRAILER!!!", 0, b"")
    with (assets / "graphics.cpio").open("wb") as out:
        cpio_entry(out, 99, "desktop.py", 0o100644, (PROJECT / "tools/desktop.py").read_bytes())
        cpio_entry(out, 100, "graphics-modules", 0o40755, b"")
        for i, (name, content) in enumerate(graphics):
            cpio_entry(out, i + 101, f"graphics-modules/{i:02}-{Path(name).name}", 0o100644, content)
        cpio_entry(out, 0, "TRAILER!!!", 0, b"")
    digest = hashlib.sha256()
    for file in ("vmlinuz", "initramfs"):
        digest.update((assets / file).read_bytes())
    (assets / "boot.version").write_text(digest.hexdigest() + "\n")
    disk = BUILD / "disk.empty"
    with disk.open("wb") as out:
        out.truncate(512 * 1024 * 1024)
    try:
        mke2fs = shutil.which("mke2fs") or sdk / "platform-tools/mke2fs"
        subprocess.run([str(mke2fs), "-F", "-q", "-t", "ext4", str(disk)], check=True)
        with disk.open("rb") as source, gzip.open(assets / "disk.template", "wb") as out:
            shutil.copyfileobj(source, out)
    finally:
        disk.unlink()
    print(f"Prepared ARM64 backend and Alpine boot assets in {BUILD}")


if __name__ == "__main__":
    prepare()
