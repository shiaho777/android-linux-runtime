import argparse
import hashlib
import io
import os
from pathlib import Path
import subprocess
import tarfile
import tempfile
from types import SimpleNamespace

from elf_bundle import canonical, index_archive, resolve
from gtk_bundle import DATA, FONT_CONFIG
from prepare import download
from ubuntu import IMAGE
from ubuntu_x11 import closure, manifest, write_archive


def add_package(package, directory, files):
    data = subprocess.check_output(["ar", "p", package, "data.tar.zst"])
    raw = subprocess.check_output(["zstd", "-dc"], input=data)
    with tarfile.open(fileobj=io.BytesIO(raw)) as archive:
        for item in archive:
            name = canonical(item.name)
            if not name.startswith(("usr/lib/aarch64-linux-gnu/", "usr/bin/")):
                continue
            if item.issym():
                files[name] = canonical(os.path.join(os.path.dirname(name), item.linkname))
            elif item.isfile():
                target = directory / hashlib.sha256(name.encode()).hexdigest()
                target.write_bytes(archive.extractfile(item).read())
                files[name] = target


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("rootfs", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    readelf = next(Path(os.environ["ANDROID_NDK_HOME"]).glob("toolchains/llvm/prebuilt/*/bin/llvm-readelf"))
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        files = index_archive(SimpleNamespace(rootfs=args.rootfs, sha256=IMAGE, program=DATA), work)
        for line in Path(__file__).with_name("qt-arm64.tsv").read_text().splitlines():
            filename, digest = line.split()
            parent, name = filename.rsplit("/", 1)
            deb = download("https://ports.ubuntu.com/ubuntu-ports/" + parent + "/", name, digest)
            add_package(deb, work, files)
        plugin = "usr/lib/aarch64-linux-gnu/qt6/plugins/platforms/libqxcb.so"
        entries = closure(readelf, files, ["featherpad"], [plugin])
        entries["lib/aarch64-linux-gnu/libqxcb.so"] = entries.pop(plugin)
        for name in DATA:
            if "/fonts/" in name or "/locale/" in name:
                entries[name] = resolve(files, name)
        config = work / "fonts.conf"
        config.write_bytes(FONT_CONFIG)
        entries["etc/fonts/fonts.conf"] = config
        args.output.mkdir(parents=True, exist_ok=True)
        write_archive(args.output / "qt.tar", entries)
        (args.output / "assets").mkdir(exist_ok=True)
        (args.output / "assets/qt.tsv").write_text(manifest(entries))
        print("featherpad", hashlib.sha256(entries["usr/bin/featherpad"].read_bytes()).hexdigest(), len(entries), "files")


if __name__ == "__main__":
    main()
