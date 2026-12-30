import argparse
import hashlib
from pathlib import Path
import subprocess
import tarfile
import tempfile

from elf_bundle import index_archive, resolve
from prepare import BUILD, PROJECT

DIGEST = "5df841cd8b0cd9c4b93332a76fa28390288c80a1953a2a42fbe3e6754382de2d"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("rootfs", type=Path)
    parser.add_argument("--serial")
    args = parser.parse_args()
    args.sha256 = DIGEST
    table = PROJECT / "demo/src/benchmark/assets/ubuntu-programs.sha256"
    hashes = {name: digest for digest, name in (line.split() for line in table.read_text().splitlines())}
    args.program = ["usr/bin/" + name for name in hashes]
    with tempfile.TemporaryDirectory() as folder:
        files = index_archive(args, Path(folder))
        base = "lib/aarch64-linux-gnu/"
        entries = args.program + ["lib/ld-linux-aarch64.so.1", base + "libc.so.6", base + "libm.so.6",
                                  base + "ld-linux-aarch64.so.1"]
        BUILD.mkdir(parents=True, exist_ok=True)
        with tarfile.open(BUILD / "installed.tar", "w") as out:
            for name in entries:
                item = resolve(files, name)
                if not item or (name in args.program and hashlib.sha256(item.read_bytes()).hexdigest() != hashes[Path(name).name]):
                    raise ValueError("Missing or changed Ubuntu file " + name)
                info = out.gettarinfo(str(item), arcname=name)
                info.mode = 0o755
                info.uid = info.gid = 0
                info.uname = info.gname = ""
                with item.open("rb") as data:
                    out.addfile(info, data)
        if args.serial:
            target = ["adb", "-s", args.serial, "shell", "run-as", "org.andmx.runtime.demo"]
            subprocess.run(target + ["mkdir", "-p", "files/import"], check=True)
            with resolve(files, "usr/bin/paste").open("rb") as source:
                subprocess.run(target + ["sh", "-c", "'cat >files/import/paste'"], stdin=source, check=True)


if __name__ == "__main__":
    main()
