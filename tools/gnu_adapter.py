from pathlib import Path
import subprocess
import tempfile


HEADERS = (
    ("g/glibc/", "libc6-dev_2.41-6ubuntu1_arm64.deb", "00ab98cfb43a6e62cda33fb28aa14dcd5b70b864ef58e654f8972cb683ada9b4"),
    ("l/linux/", "linux-libc-dev_6.14.0-15.15_arm64.deb", "1506830db2caa573042134cf7cd18de96f7d41bd1cdde4908e24fb25435c2e9e"),
)


def build_gnu_adapter(clang, libraries, download):
    native = Path(__file__).resolve().parents[1] / "native"
    with tempfile.TemporaryDirectory() as work:
        for folder, name, digest in HEADERS:
            deb = download("https://ports.ubuntu.com/ubuntu-ports/pool/main/" + folder, name, digest)
            packed = subprocess.check_output(["ar", "p", deb, "data.tar.zst"])
            data = subprocess.run(["zstd", "-dc"], input=packed, stdout=subprocess.PIPE, check=True)
            subprocess.run(["tar", "-xf", "-", "-C", work, "./usr/include"], input=data.stdout, check=True)
        gcc = download("https://ports.ubuntu.com/ubuntu-ports/pool/main/g/gcc-15/",
                       "libgcc-s1_15-20250404-0ubuntu1_arm64.deb",
                       "a7dddf69977530c1dac1b1e09f0414fc808e63b1d04fbac64a2fc3ac9022a52c")
        packed = subprocess.check_output(["ar", "p", gcc, "data.tar.zst"])
        data = subprocess.run(["zstd", "-dc"], input=packed, stdout=subprocess.PIPE, check=True)
        unwind = "usr/lib/aarch64-linux-gnu/libgcc_s.so.1"
        subprocess.run(["tar", "-xf", "-", "-C", work, "./" + unwind], input=data.stdout, check=True)
        inc = Path(work) / "usr/include"
        subprocess.run([clang.with_name("clang"), "--target=aarch64-linux-gnu", "-fuse-ld=lld", "-DALR_GNU",
                        "-Wall", "-Wextra", "-Werror", "-Os", "-fexceptions", "-shared", "-fPIC", "-nostdlib", "-nostdlibinc",
                        "-Wl,-z,max-page-size=65536,-z,relro,-z,now", "-mno-outline-atomics",
                        "-isystem", inc / "aarch64-linux-gnu", "-isystem", inc,
                        native / "ubuntu_glibc.c", native / "ubuntu_diagnostics.c", native / "ubuntu_threads.c", native / "ubuntu_fork.c", native / "ubuntu_limits.c", native / "ubuntu_process.c", native / "ubuntu_unpack.c", native / "ubuntu_fs.c",
                        Path(work) / unwind, "-o", libraries / "libalr_gnu.so"], check=True)
