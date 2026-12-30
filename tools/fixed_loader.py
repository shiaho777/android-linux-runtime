import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile

SOURCE = "https://distfiles.alpinelinux.org/distfiles/v3.24/"
ARCHIVE = "musl-1.2.6.tar.gz"
SHA256 = "d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a"


def replace(path, before, after):
    source = path.read_text()
    if source.count(before) != 1:
        raise ValueError("Unexpected musl source in " + str(path))
    path.write_text(source.replace(before, after))


def build_fixed_loader(clang, libraries, download):
    source = download(SOURCE, ARCHIVE, SHA256)
    compiler = clang.with_name("clang")
    flags = ["--target=aarch64-linux-musl", "-mno-outline-atomics", "-Qunused-arguments"]
    library = Path(subprocess.check_output([compiler, "-print-resource-dir"], text=True).strip())
    builtins = library / "lib/linux/libclang_rt.builtins-aarch64-android.a"
    key = hashlib.sha256(Path(__file__).read_bytes() + subprocess.check_output([compiler, "--version"])).hexdigest()
    folder = libraries.parent.parent / "fixed-loader"
    folder.mkdir(parents=True, exist_ok=True)
    cached = folder / key
    if not cached.exists():
        with tempfile.TemporaryDirectory(dir=folder) as temp:
            subprocess.run(["tar", "-xzf", source, "-C", temp], check=True)
            work = Path(temp) / "musl-1.2.6"
            guard = work / "src/env/__stack_chk_fail.c"
            replace(guard, "void __init_ssp(void *entropy)\n{", """static int initialized;

hidden void __init_global_guard(void *entropy)
{""")
            replace(guard, "__pthread_self()->canary = __stack_chk_guard;", """initialized = 1;
}

void __init_ssp(void *entropy)
{
    if (!initialized) __init_global_guard(entropy);
    __pthread_self()->canary = __stack_chk_guard;""")
            seal = "if (head != &ldso && p->relro_start != p->relro_end) {"
            replace(work / "ldso/dynlink.c", seal, """if (p == head && head != &ldso) {
            hidden void __init_global_guard(void *);
            size_t random;
            if (!search_vec(libc.auxv, &random, AT_RANDOM) || !random) a_crash();
            __init_global_guard((void *)random);
        }
        """ + seal)
            subprocess.run(["make", "-s", "-j4", "lib/libc.so", "ARCH=aarch64",
                            "CC=" + " ".join([str(compiler)] + flags), "LIBCC=" + str(builtins),
                            "LDFLAGS=-fuse-ld=lld -Wl,-z,max-page-size=65536,-z,relro,-z,now,--no-undefined",
                            "CFLAGS=-ffunction-sections -fdata-sections -Wno-ignored-attributes"],
                           cwd=work, check=True)
            (work / "lib/libc.so").replace(cached)
    shutil.copyfile(cached, libraries / "libalr_fixed.so")
