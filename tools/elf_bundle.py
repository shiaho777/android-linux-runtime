import argparse
import contextlib
import hashlib
from pathlib import Path
import posixpath
import re
import shutil
import subprocess
import tarfile
import tempfile

GNU_ALIASES = ("libc.so.6", "libm.so.6", "libpthread.so.0", "libdl.so.2",
               "libresolv.so.2", "librt.so.1", "libutil.so.1", "ld-linux-aarch64.so.1")
LIB_DIRS = ("lib/aarch64-linux-gnu", "usr/lib/aarch64-linux-gnu", "lib", "usr/lib")
SAFE = re.compile(r"[A-Za-z0-9_+][A-Za-z0-9_.+-]*")
LOADERS = ("/lib/ld-linux-aarch64.so.1", "/lib/ld-musl-aarch64.so.1")


def options():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rootfs", type=Path)
    parser.add_argument("--sha256")
    parser.add_argument("--program", action="append", default=[])
    args = parser.parse_args()
    if any((args.rootfs, args.sha256, args.program)) and not all((args.rootfs, args.sha256, args.program)):
        parser.error("Pass --rootfs, --sha256 and at least one --program")
    return args


def canonical(path):
    return posixpath.normpath("/" + path).lstrip("/")


def resolve(files, path):
    path = canonical(path)
    for _ in range(40):
        entry = files.get(path)
        if isinstance(entry, Path):
            return entry
        parts = path.split("/")
        for i in range(1, len(parts) + 1):
            target = files.get("/".join(parts[:i]))
            if isinstance(target, str):
                path = canonical(posixpath.join(target, *parts[i:]))
                break
        else:
            return None
    raise ValueError("Cyclic ELF dependency path " + path)


def index_archive(args, temp):
    digest = hashlib.sha256()
    with args.rootfs.open("rb") as data:
        for block in iter(lambda: data.read(1 << 20), b""):
            digest.update(block)
        if digest.hexdigest() != args.sha256:
            raise ValueError("Rootfs SHA-256 mismatch")
        data.seek(0)
        files = {}
        selected = {canonical(p) for p in args.program}
        with contextlib.ExitStack() as stack:
            stream = data
            if args.rootfs.suffix == ".zst":
                decoder = stack.enter_context(subprocess.Popen(["zstd", "-dc"], stdin=data, stdout=subprocess.PIPE))
                stream = decoder.stdout
            archive = stack.enter_context(tarfile.open(fileobj=stream, mode="r|*", ignore_zeros=True))
            for member in archive:
                name = canonical(member.name)
                if member.issym() or member.islnk():
                    base = posixpath.dirname(name) if member.issym() else ""
                    files[name] = canonical(posixpath.join(base, member.linkname))
                elif member.isfile() and (name in selected or posixpath.dirname(name) in LIB_DIRS or
                                           posixpath.dirname(name) in ("bin", "usr/bin", "sbin", "usr/sbin")):
                    out = temp / hashlib.sha256(name.encode()).hexdigest()
                    with out.open("wb") as dest:
                        shutil.copyfileobj(archive.extractfile(member), dest)
                    files[name] = out
            if stream is not data and decoder.wait():
                raise ValueError("Rootfs decompression failed")
    return files


def inspect(readelf, path):
    with path.open("rb") as source:
        header = source.read(64)
    if header[:6] != b"\x7fELF\x02\x01" or header[18:20] != b"\xb7\x00" or header[16:18] not in (b"\x03\0", b"\x02\0"):
        raise ValueError("Expected an ARM64 ELF executable or library")
    text = subprocess.check_output([str(readelf), "-lWd", path], text=True)
    if re.search(r"\((?:RUNPATH|RPATH)\)", text):
        raise ValueError("ELF search path is outside the packaged library layout")
    loader = re.search(r"Requesting program interpreter: ([^\]]+)", text)
    needed = re.findall(r"\(NEEDED\).*?\[([^\]]+)\]", text)
    if not all(SAFE.fullmatch(name) for name in needed):
        raise ValueError("Unsupported dependency name")
    return loader.group(1) if loader else "-", needed


def compat_files(download, temp):
    base = "https://dl-cdn.alpinelinux.org/alpine/v3.24/main/aarch64/"
    packages = [
        ("gcompat-1.1.0-r4.apk", "8e6b58c16e3cceaf714d71d3906f2b6b42fa299027519c5f2ec46960ff2776e2",
         "lib/libgcompat.so.0", "libgcompat.so.0"),
        ("libucontext-1.5.1-r0.apk", "bb8ff2783ebd1488baebd403b048ea62b8d64f166ea402584f01f1b1a6c89d4f",
         "usr/lib/libucontext.so.1", "libucontext.so.1"),
        ("musl-obstack-1.2.3-r2.apk", "08ac3018b48849dce6737f2eca8d925fb82c6c7cd416e70f8f5975ac97e725cc",
         "usr/lib/libobstack.so.1.0.0", "libobstack.so.1"),
    ]
    for name, digest, member, soname in packages:
        with tarfile.open(download(base, name, digest), ignore_zeros=True) as archive:
            target = temp / soname
            target.write_bytes(archive.extractfile(member).read())
            yield soname, target


def check_symbols(nm, program, objects):
    provided = set()
    required = set()
    for path in objects:
        output = subprocess.check_output([nm, "-D", str(path)], text=True)
        for line in output.splitlines():
            parts = line.split()
            if len(parts) < 2:
                continue
            name = parts[-1].split("@")[0]
            kind = parts[-2]
            if kind == "U":
                required.add(name)
            elif kind not in ("w", "v"):
                provided.add(name)
    missing = sorted(required - provided)
    if missing:
        raise ValueError(program + " unsupported symbols: " + ", ".join(missing))


def bundle(libraries, assets, readelf, download):
    args = options()
    programs = [("jq", "libalr_jq_cli.so", "libalr_musl.so", "entry"), ("iconv", "libalr_iconv.so", "libalr_musl.so", "entry")]
    links = {"libjq.so.1": "libalr_jq.so", "libonig.so.5": "libalr_onig.so"}
    packed = {}
    with tempfile.TemporaryDirectory() as directory:
        files = index_archive(args, Path(directory)) if args.rootfs else {}

        def pack(path, kind):
            name = "libalr_" + kind + "_" + hashlib.sha256(path.read_bytes()).hexdigest()[:24] + ".so"
            packed[name] = path
            return name

        reference = {}
        compat = set()
        links["libalr_c23.so"] = "libalr_c23.so"
        for soname, dependency in compat_files(download, Path(directory)):
            links[soname] = pack(dependency, "dep")
            compat.add(dependency)
        for soname in GNU_ALIASES:
            links[soname] = links["libgcompat.so.0"]
        for command in args.program:
            name = posixpath.basename(command)
            if not SAFE.fullmatch(name) or any(row[0] == name for row in programs):
                raise ValueError("Invalid or duplicate command " + command)
            source = resolve(files, command)
            if not source:
                raise ValueError("Missing executable " + command)
            interp, pending = inspect(readelf, source)
            loader = "-"
            if interp != "-":
                target = resolve(files, interp)
                if interp not in LOADERS or not target or inspect(readelf, target) != ("-", []):
                    raise ValueError("Unsupported ELF interpreter " + interp)
                reference[interp.lstrip("/")] = target
                loader = "libalr_musl.so" if interp == LOADERS[0] else pack(target, "ld")
            elif pending:
                raise ValueError("Executable requires an interpreter")
            reference["usr/bin/" + name] = source
            programs.append((name, pack(source, "bin"), loader, "compat" if interp == LOADERS[0] else "entry"))
            objects = {source}
            if loader != "-":
                objects.add(libraries / loader if loader == "libalr_musl.so" else target)
            if interp == LOADERS[0]:
                objects.update(compat)
                objects.add(libraries / "libalr_c23.so")
            visited = set()
            while pending:
                soname = pending.pop()
                if soname in visited:
                    continue
                visited.add(soname)
                candidate = next((f for d in LIB_DIRS if (f := resolve(files, d + "/" + soname))), None)
                if not candidate:
                    raise ValueError("Missing " + soname + " for " + command)
                ref_dir = "lib/aarch64-linux-gnu/" if interp == LOADERS[0] else "lib/"
                reference[ref_dir + soname] = candidate
                if interp == LOADERS[0] and soname in GNU_ALIASES:
                    artifact = links["libgcompat.so.0"]
                elif soname == posixpath.basename(interp):
                    artifact = loader
                else:
                    artifact = pack(candidate, "dep")
                    pending.extend(inspect(readelf, candidate)[1])
                    objects.add(candidate)
                if links.setdefault(soname, artifact) != artifact:
                    raise ValueError("Conflicting SONAME " + soname)
            if loader != "-":
                check_symbols(readelf.with_name("llvm-nm"), command, objects)
        baseline = libraries.parents[1] / "reference.tar"
        with tarfile.open(baseline, "w") as archive:
            for name, source in reference.items():
                info = archive.gettarinfo(str(source), arcname=name)
                info.mode = 0o755
                info.uid = info.gid = 0
                info.uname = info.gname = ""
                with source.open("rb") as data:
                    archive.addfile(info, data)
        for old in libraries.glob("libalr_*.so"):
            if re.fullmatch(r"libalr_(bin|ld|dep)_[a-f0-9]{24}\.so", old.name) and old.name not in packed:
                old.unlink()
        for name, source in packed.items():
            shutil.copyfile(source, libraries / name)
    rows = ["program\t" + "\t".join(row) for row in programs]
    rows.extend("library\t" + name + "\t" + image for name, image in sorted(links.items()))
    (assets / "arm64.tsv").write_text("\n".join(rows) + "\n")
    return [(*row[:3], int(row[3] == "compat")) for row in programs]
