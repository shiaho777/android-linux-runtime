import argparse
import hashlib
import io
import os
import re
from pathlib import Path
import subprocess
import tarfile
import tempfile
from types import SimpleNamespace

from elf_bundle import LIB_DIRS, LOADERS, index_archive, inspect, resolve
from prepare import BUILD, PROJECT, download
from ubuntu import IMAGE

PACKAGES = (
    ("x11-apps", "7.7+11build3", "3396c7ea806354fd25c6c8ab9d96491ab08028374956c1a6e69f5bf6902505d0"),
    ("x11-utils", "7.7+7", "af41c32188abad3386bb8cd4a22240999e0c2720179c30b03c3cebd597bf5ac2"),
)
TOOLS = ("ico", "xeyes", "xcalc", "xmessage", "xset", "tput", "cat", "tee", "head", "ln", "readlink", "truncate", "unlink")
LOCALE = "usr/share/X11/locale/"
DATA = ["etc/os-release", "usr/lib/os-release", LOCALE + "locale.alias", LOCALE + "locale.dir",
        LOCALE + "compose.dir"] + [LOCALE + name + "/" + leaf for name in ("iso8859-1", "en_US.UTF-8")
                                  for leaf in ("Compose", "XLC_LOCALE", "XI18N_OBJS")]
CATALOG = PROJECT / "demo/src/debug/assets/ubuntu-x11.tsv"


def binaries(directory, files):
    path = "usr/lib/aarch64-linux-gnu/libxcb-damage.so.0"
    deb = download("https://ports.ubuntu.com/ubuntu-ports/pool/main/libx/libxcb/",
                   "libxcb-damage0_1.17.0-2_arm64.deb",
                   "5f2ceb99a273bd1b717a07d55cfa555d69c98ec348f5c0c434e836b4e3d679cc")
    content = subprocess.check_output(["ar", "p", deb, "data.tar.zst"])
    with tarfile.open(fileobj=io.BytesIO(subprocess.check_output(["zstd", "-dc"], input=content))) as archive:
        files[path] = directory / "damage"
        files[path].write_bytes(archive.extractfile("./" + path).read())
    resources = {}
    for package, version, checksum in PACKAGES:
        url = "https://ports.ubuntu.com/ubuntu-ports/pool/main/x/" + package + "/"
        deb = download(url, f"{package}_{version}_arm64.deb", checksum)
        data = subprocess.check_output(["ar", "p", deb, "data.tar.zst"])
        tar = subprocess.check_output(["zstd", "-dc"], input=data)
        with tarfile.open(fileobj=io.BytesIO(tar)) as archive:
            for name in ("XCalc", "XCalc-color", "Xmessage", "Xmessage-color"):
                path = "etc/X11/app-defaults/" + name
                if "./" + path in archive.getnames():
                    resources[path] = directory / ("resource-" + name)
                    resources[path].write_bytes(archive.extractfile("./" + path).read())
            for name in TOOLS:
                path = "usr/bin/" + name
                if "./" + path in archive.getnames():
                    item = archive.getmember("./" + path)
                    if not item.isfile():
                        raise ValueError(path)
                    files[path] = directory / ("executable-" + name)
                    files[path].write_bytes(archive.extractfile(item).read())
    return resources


def closure(readelf, files, programs, plugins=()):
    pending = ["usr/bin/" + name for name in programs] + list(plugins)
    found = {}
    while pending:
        path = pending.pop()
        if path in found:
            continue
        if "/" not in path:
            source = next((p for d in LIB_DIRS if (p := resolve(files, d + "/" + path))), None)
            key = "lib/aarch64-linux-gnu/" + path
        else:
            source = resolve(files, path)
            key = path
        if not source:
            raise ValueError("Missing dependency " + path)
        if key in found:
            continue
        loader, needs = inspect(readelf, source)
        if loader not in ("-", LOADERS[0]):
            raise ValueError("Unsupported interpreter " + loader)
        if loader != "-":
            pending.append(loader.lstrip("/"))
        found[key] = source
        pending.extend(needs)
    return found


def write_archive(target, entries):
    with tarfile.open(target, "w") as archive:
        for name, src in sorted(entries.items()):
            item = tarfile.TarInfo(name)
            item.mode = 0o755 if name.startswith(("usr/bin/", "lib/")) else 0o644
            item.size = src.stat().st_size
            with src.open("rb") as source:
                archive.addfile(item, source)


def manifest(entries):
    return "".join(name + "\t" + hashlib.sha256(src.read_bytes()).hexdigest() + "\n"
                   for name, src in sorted(entries.items()))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("rootfs", type=Path)
    parser.add_argument("--serial")
    parser.add_argument("--write-catalog", action="store_true")
    parser.add_argument("--program", action="append", default=[])
    parser.add_argument("--sha256")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.program or args.sha256 or args.output:
        if not (args.program and args.sha256 and args.output) or args.serial or args.write_catalog:
            parser.error("Use --program NAME --sha256 ROOTFS_SHA256 --output NEW_DIRECTORY separately from demo provisioning")
        if any(not re.fullmatch(r"[A-Za-z0-9_+][A-Za-z0-9_+.-]{0,126}", name) for name in args.program):
            parser.error("Expected /usr/bin program basenames")
    ndk = Path(os.environ["ANDROID_NDK_HOME"])
    executable = next(ndk.glob("toolchains/llvm/prebuilt/*/bin/llvm-readelf"))
    with tempfile.TemporaryDirectory() as work:
        folder = Path(work)
        if args.program:
            files = index_archive(args, folder)
            entries = closure(executable, files, args.program)
            args.output.mkdir(parents=True)
            write_archive(args.output / "root.tar", entries)
            (args.output / "catalog.tsv").write_text(manifest(entries))
            print(len(entries), "verified files", args.output)
            return
        files = index_archive(SimpleNamespace(rootfs=args.rootfs, sha256=IMAGE, program=DATA), folder)
        resources = binaries(folder, files)
        entries = closure(executable, files, TOOLS)
        entries.update(resources)
        entries["etc/os-release"] = resolve(files, "etc/os-release") or resolve(files, "usr/lib/os-release")
        for key in DATA[2:]:
            item = resolve(files, key)
            if item:
                entries[key] = item
        for name, source in entries.items():
            with source.open("rb") as data:
                if data.read(4) == b"\x7fELF" and not name.startswith(("lib/", "usr/bin/")):
                    raise ValueError("ELF found in resource " + name)
        catalog = manifest(entries)
        if args.write_catalog:
            CATALOG.parent.mkdir(parents=True, exist_ok=True)
            CATALOG.write_text(catalog)
        if catalog != CATALOG.read_text():
            raise ValueError("Ubuntu fixture digest mismatch")
        target = BUILD / "x11.tar"
        write_archive(target, entries)
        print(len(entries), "verified files", target)
        if args.serial:
            cmd = ["adb", "-s", args.serial, "shell", "run-as", "org.andmx.runtime.demo"]
            subprocess.run(cmd + ["mkdir", "-p", "files/ubuntu-x11"], check=True)
            with target.open("rb") as data:
                subprocess.run(cmd + ["tar", "-xf", "-", "-C", "files/ubuntu-x11"], stdin=data, check=True)


if __name__ == "__main__":
    main()
