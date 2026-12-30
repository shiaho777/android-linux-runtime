from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile


def build_integrity(clang, libraries, assets, download, entry=None):
    source = download("https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/",
                      "mbedtls-3.6.8.tar.bz2", "bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b")
    native = Path(__file__).resolve().parents[1] / "native"
    with tempfile.TemporaryDirectory() as temp:
        with tarfile.open(source) as bundle:
            for item in bundle:
                path = Path(item.name)
                if not item.isfile() or path.is_absolute() or ".." in path.parts:
                    continue
                if len(path.parts) < 2 or path.parts[1] not in ("include", "library", "LICENSE"):
                    continue
                dest = Path(temp) / path
                dest.parent.mkdir(parents=True, exist_ok=True)
                with bundle.extractfile(item) as src, dest.open("xb") as out:
                    shutil.copyfileobj(src, out)
        root = Path(temp) / "mbedtls-3.6.8"
        shutil.copyfile(root / "LICENSE", assets / "mbedtls-LICENSE")
        subprocess.run([str(clang), "-O3", "-fPIC", "-shared", "-fvisibility=hidden", "-Wl,-z,defs",
                        "-Wl,-z,max-page-size=16384", "-I", str(root / "include"), "-I", str(native),
                        '-DMBEDTLS_CONFIG_FILE="elf_sha_config.h"', str(native / "elf_integrity.c"), str(native / "elf_dependencies.c"), str(native / "elf_batch.c"), str(native / "elf_warm.c"), str(native / "elf_spawn.c"), str(native / "child_registers.c"),
                        str(root / "library/sha256.c"), str(root / "library/platform_util.c"),
                        "-o", str(libraries / "libalr_integrity.so")], check=True)

        subprocess.run([str(clang), "-Wall", "-Wextra", "-Werror", "-O2", "-nostdlib", "-static", "-fno-pie",
                        "-ffreestanding", "-fno-stack-protector", "-fno-asynchronous-unwind-tables",
                        "-Wl,-z,max-page-size=65536", "-Wl,--build-id=none", str(native / "elf_image.c"), str(native / "image_threads.S"),
                        "-o", str(libraries / "libalr_image.so")], check=True)

        subprocess.run([str(clang), "-Wall", "-Wextra", "-Werror", "-O2", "-DALR_XSESSION", "-DALR_PARALLEL", "-mno-outline-atomics", "-nostdlib",
                        "-static", "-fno-pie", "-ffreestanding", "-fno-stack-protector", "-fno-asynchronous-unwind-tables",
                        "-Wl,-z,max-page-size=65536", "-Wl,--build-id=none", "-Wl,-T," + str(native / "arm64_checkpoint.ld"),
                        str(native / "arm64_checkpoint.S"), str(native / "checkpoint_x11.c"), str(native / "checkpoint_parallel.c"),
                        "-o", str(libraries / "libalr_xsession.so")], check=True)

        if entry is not None:
            subprocess.run([str(clang), "-Wall", "-Wextra", "-Werror", "-O2", "-nostdlib", "-static", "-fno-pie",
                            "-ffreestanding", "-fno-stack-protector", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
                            "-Wl,-z,max-page-size=65536", "-Wl,--build-id=none", "-Wl,-T," + str(native / "arm64_checkpoint.ld"),
                            str(native / "arm64_checkpoint.S"), str(native / "checkpoint_filter.c"),
                            "-o", str(libraries / "libalr_filter.so")], check=True)
            subprocess.run([str(clang), "-Wall", "-Wextra", "-Werror", "-O2", "-DALR_PARALLEL", "-mno-outline-atomics", "-nostdlib", "-static", "-fno-pie",
                            "-ffreestanding", "-fno-stack-protector", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
                            "-Wl,-z,max-page-size=65536", "-Wl,--build-id=none", "-Wl,-T," + str(native / "arm64_checkpoint.ld"),
                            str(native / "arm64_checkpoint.S"), str(native / "checkpoint_parallel.c"),
                            "-o", str(libraries / "libalr_parallel.so")], check=True)
            subprocess.run([str(clang), "-Wall", "-Wextra", "-Werror", "-O3", "-fPIE", "-pie", "-DALR_PACKAGED",
                            "-Wl,-z,max-page-size=16384", "-I", str(entry), "-I", str(root / "include"), "-I", str(native),
                            '-DMBEDTLS_CONFIG_FILE="elf_sha_config.h"', str(native / "elf_start.c"), str(native / "enter_elf.S"),
                            str(root / "library/sha256.c"), str(root / "library/platform_util.c"),
                            "-o", str(libraries / "libalr_entry.so")], check=True)
