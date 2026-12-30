import hashlib
from pathlib import Path
import tarfile
import zipfile

from prepare import BUILD, PROJECT


def verify(artifact, prefix):
    with zipfile.ZipFile(artifact) as apk, tarfile.open(BUILD / "reference.tar") as baseline:
        if any(p.endswith(("/libproot.so", "/liblinux_exec_probe.so")) for p in apk.namelist()):
            raise ValueError("Expected a regular runtime build")
        manifest = (BUILD / "assets/linux-runtime/arm64.tsv").read_bytes()
        if apk.read("assets/linux-runtime/arm64.tsv") != manifest:
            raise ValueError("Stale ARM64 manifest")
        if any(name.endswith("/ubuntu-programs.sha256") for name in apk.namelist()):
            raise ValueError("Comparison table leaked into production artifact")
        rows = [row.split("\t") for row in manifest.decode("ascii").splitlines()]
        expected = {row[2] for row in rows}
        actual = {name[len(prefix):] for name in apk.namelist()
                  if name.startswith(prefix + "libalr_bin_") or name.startswith(prefix + "libalr_dep_")}
        if actual - expected:
            raise ValueError("Unreferenced ELF files in " + artifact.name)
        aliases = {row[1] for row in rows if row[0] == "library"}
        if not {"libgcompat.so.0", "libalr_c23.so", "libc.so.6", "libm.so.6"} <= aliases:
            raise ValueError("Missing ABI dependencies")
        for row in manifest.decode("ascii").splitlines():
            kind, name, image, *extra = row.split("\t")
            payload = apk.read(prefix + image)
            if payload != (BUILD / "jni/arm64-v8a" / image).read_bytes():
                raise ValueError("Packaging changed " + name)
            if kind != "program":
                continue
            loader, mode = extra
            if loader != "-" and apk.read(prefix + loader) != (BUILD / "jni/arm64-v8a" / loader).read_bytes():
                raise ValueError("Interpreter changed " + name)
            if image.startswith("libalr_bin_"):
                if payload != baseline.extractfile("usr/bin/" + name).read():
                    raise ValueError("PRoot reference differs from APK for " + name)
                print(artifact.name, name, mode, hashlib.sha256(payload).hexdigest())

        print(artifact.name, "programs", ",".join(row[1] for row in rows if row[0] == "program"),
              "aliases", len(aliases), "no PRoot or comparison table")


if __name__ == "__main__":
    verify(PROJECT / "demo/build/outputs/apk/debug/demo-debug.apk", "lib/arm64-v8a/")
    verify(PROJECT / "runtime/build/outputs/aar/runtime-release.aar", "jni/arm64-v8a/")
