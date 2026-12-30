import argparse
import hashlib
from pathlib import Path
import zipfile

from prepare import BUILD


def verify(apk):
    with zipfile.ZipFile(apk) as archive:
        paths = archive.namelist()
        if len(paths) != len(set(paths)):
            raise ValueError("Duplicate archive entries")
        binaries = [Path(p).name for p in paths if p.startswith("lib/")]
        rejected = [p for p in binaries if p.startswith(("libproot", "libqemu", "liblinux_runtime", "libloader", "libtalloc"))]
        if rejected:
            raise ValueError("Unexpected runtime dependencies " + str(rejected))
        if not {"libalr_entry.so", "libalr_musl.so", "libalr_c23.so", "libXlorie.so"} <= set(binaries):
            raise ValueError("Missing ARM64 or X11 runtime")
        for profile, name in (("gtk", "mousepad"), ("qt", "featherpad")):
            catalog = (BUILD.parent / profile / "assets" / (profile + ".tsv")).read_bytes()
            if archive.read("assets/" + profile + ".tsv") != catalog:
                raise ValueError("Outdated catalog " + profile)
            files = dict(row.split("\t") for row in catalog.decode().splitlines())
            prefix = "assets/" + profile + "/"
            if {p[len(prefix):] for p in paths if p.startswith(prefix)} != set(files):
                raise ValueError("Untracked files in " + profile)
            for path, digest in files.items():
                if hashlib.sha256(archive.read(prefix + path)).hexdigest() != digest:
                    raise ValueError("Digest mismatch " + path)
            print(profile, len(files), name, files["usr/bin/" + name])
        print("Native lab verified without PRoot or QEMU")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("apk", type=Path)
    verify(parser.parse_args().apk)
