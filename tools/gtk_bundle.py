import argparse
import hashlib
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace

from elf_bundle import index_archive, resolve
from ubuntu import IMAGE
from ubuntu_x11 import closure, manifest, write_archive

DATA = [
    "usr/share/glib-2.0/schemas/gschemas.compiled",
    "usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    "usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "usr/share/X11/locale/locale.alias",
    "usr/share/X11/locale/locale.dir",
    "usr/share/X11/locale/en_US.UTF-8/XLC_LOCALE",
    "usr/share/X11/locale/en_US.UTF-8/Compose",
    "usr/share/X11/locale/compose.dir",
    "usr/share/gtksourceview-4/styles/classic.xml",
    "usr/share/gtksourceview-4/styles/tango.xml",
] + ["usr/lib/locale/C.utf8/LC_" + suffix for suffix in (
    "PAPER", "TIME", "ADDRESS", "NAME", "IDENTIFICATION", "TELEPHONE", "CTYPE", "MONETARY",
    "MESSAGES/SYS_LC_MESSAGES", "NUMERIC", "MEASUREMENT", "COLLATE"
)]
FONT_CONFIG = b'<fontconfig><dir prefix="relative">../../usr/share/fonts/truetype/dejavu</dir><cachedir prefix="xdg">fontconfig</cachedir></fontconfig>'


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("rootfs", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    readelf = next(Path(os.environ["ANDROID_NDK_HOME"]).glob("toolchains/llvm/prebuilt/*/bin/llvm-readelf"))
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        files = index_archive(SimpleNamespace(rootfs=args.rootfs, sha256=IMAGE, program=DATA), work)
        entries = closure(readelf, files, ["mousepad"])
        for name in DATA:
            item = resolve(files, name)
            if not item:
                raise ValueError("Missing GTK data " + name)
            entries[name] = item
        config = work / "fonts.conf"
        config.write_bytes(FONT_CONFIG)
        entries["etc/fonts/fonts.conf"] = config
        args.output.mkdir(parents=True, exist_ok=True)
        write_archive(args.output / "gtk.tar", entries)
        (args.output / "assets").mkdir(exist_ok=True)
        (args.output / "assets/gtk.tsv").write_text(manifest(entries))
        print("mousepad", hashlib.sha256(entries["usr/bin/mousepad"].read_bytes()).hexdigest(), len(entries), "files")


if __name__ == "__main__":
    main()
