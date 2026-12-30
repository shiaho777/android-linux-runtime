import argparse
import hashlib
from pathlib import Path
import subprocess
import tarfile
import tempfile

from prepare import download

IMAGE = "5df841cd8b0cd9c4b93332a76fa28390288c80a1953a2a42fbe3e6754382de2d"
PACKAGES = [
    ("pool/main/libp/libpciaccess/libpciaccess0_0.17-3build1_arm64.deb", "2df5081e73bc07317875e01e39198cee771eff4d5e01744be2efcb2ac3173182"),
    ("pool/main/libx/libxcvt/libxcvt0_0.1.3-1_arm64.deb", "aa028bbe43d7474fe49c97fddd57031b26de4c81734091a86fbc8f193395c0f0"),
    ("pool/main/x/xorg-server/xserver-xorg-core_21.1.16-1ubuntu1_arm64.deb", "0b84db526bca355750b8978935733345ea6e22e748b4a588ad2a68e91f5c681f"),
    ("pool/main/libu/libunwind/libunwind8_1.6.2-3.1_arm64.deb", "d3b28bc7029cf19d77d4ba94edc89bdc4f3ebf806c8d33f8545a7ae04647627f"),
    ("pool/main/libx/libxfont/libxfont2_2.0.6-1build1_arm64.deb", "98079609f3025bac01a1fab45d0ec0ae4a9bff0f067d0e0aaae1e4b1fdc39ac3"),
    ("pool/main/x/xauth/xauth_1.1.2-1.1_arm64.deb", "d04fdd720f310d722679ef32188cb6617e8eda55e641de39526f2f5558622462"),
    ("pool/main/x/xorg-server/xserver-common_21.1.16-1ubuntu1_all.deb", "b242dd567913be89e6174f53509101ae4e3acfd542e5cac3f9a43a3144f4c20f"),
    ("pool/universe/x/xorg-server/xvfb_21.1.16-1ubuntu1_arm64.deb", "88fd694e67b75c6b4d6edbabad802ba99ac9e1a0387ab8d5a3a348cd892c512f"),
]


def digest(path):
    with path.open("rb") as source:
        h = hashlib.sha256()
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            h.update(chunk)
        return h.hexdigest()


def append(source, output, seen):
    with subprocess.Popen(["zstd", "-dc", source], stdout=subprocess.PIPE) as decoder:
        with tarfile.open(fileobj=decoder.stdout, mode="r|", ignore_zeros=True) as archive:
            for item in archive:
                if item.name in seen:
                    continue
                seen.add(item.name)
                output.addfile(item, archive.extractfile(item) if item.isfile() else None)
        if decoder.wait():
            raise RuntimeError("Invalid zstd input")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("image", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--editors", action="store_true")
    args = parser.parse_args()
    if digest(args.image) != IMAGE:
        raise SystemExit("Expected the PocketLinux Ubuntu 25.04 XFCE arm64 reference image")
    if args.output.exists():
        raise SystemExit("Output exists")
    packages = []
    required = list(PACKAGES)
    if args.editors:
        required.extend(line.split() for line in Path(__file__).with_name("qt-arm64.tsv").read_text().splitlines())
    for path, checksum in required:
        directory, name = path.rsplit("/", 1)
        packages.append(download("https://ports.ubuntu.com/ubuntu-ports/" + directory + "/", name, checksum))
    with tempfile.TemporaryDirectory(dir=args.output.parent) as temp:
        image = Path(temp) / "ubuntu.sqfs"
        data = Path(temp) / "data.tar.zst"
        command = ["mksquashfs", "-", image, "-tar", "-noappend", "-comp", "gzip", "-processors", "3",
                   "-mem", "128M", "-no-progress", "-mkfs-time", "0", "-all-time", "0", "-exit-on-error"]
        seen = set()
        with subprocess.Popen(command, stdin=subprocess.PIPE) as builder:
            with tarfile.open(fileobj=builder.stdin, mode="w|", format=tarfile.GNU_FORMAT) as output:
                append(args.image, output, seen)
                for package in packages:
                    with data.open("wb") as stream:
                        subprocess.run(["ar", "p", package, "data.tar.zst"], stdout=stream, check=True)
                    append(data, output, seen)
            builder.stdin.close()
            if builder.wait():
                raise RuntimeError("SquashFS build failed")
        image.rename(args.output)
    print(digest(args.output), args.output)


if __name__ == "__main__":
    main()
