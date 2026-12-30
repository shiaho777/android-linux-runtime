import argparse
import io
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import tarfile
import time

from prepare import PROJECT
from smoke import PACKAGE, fixtures


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("serial")
    parser.add_argument("pocket_linux", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--arm64", action="store_true")
    mode.add_argument("--elf", action="store_true")
    mode.add_argument("--gui", action="store_true")
    mode.add_argument("--long-mawk", action="store_true")
    parser.add_argument("--installed", action="store_true")
    args = parser.parse_args()
    if args.installed and (args.arm64 or args.gui):
        parser.error("Installed comparison requires Ubuntu")
    args.elf = args.elf or args.long_mawk or args.installed or args.gui
    reference = PROJECT / "runtime/build/engine" / ("x11.tar" if args.gui else "installed.tar" if args.installed else "reference.tar")
    if args.elf and not reference.is_file():
        parser.error("Prepare the reference archive before installing the comparison APK")
    libs = args.pocket_linux.resolve() / "app/src/main/jniLibs/arm64-v8a"
    dest = PROJECT / "demo/build/comparison/jni/arm64-v8a"
    dest.mkdir(parents=True, exist_ok=True)
    for name in ("libproot.so", "libtalloc.so", "libloader.so"):
        shutil.copyfile(libs / name, dest / name)
    subprocess.run(["./gradlew", ":demo:assembleDebug", "-PcompareProot=true", "--max-workers=3"], cwd=PROJECT, check=True)

    def adb(*cmd, **kwargs):
        return subprocess.check_output(["adb", "-s", args.serial, *cmd], **kwargs).decode().strip()

    adb("install", "-r", str(PROJECT / "demo/build/outputs/apk/debug/demo-debug.apk"))
    replacements = set()
    if args.elf:
        with tarfile.open(reference) as ref:
            replacements = set(ref.getnames())
    data = io.BytesIO()
    with tarfile.open(fileobj=data, mode="w") as image:
        for package in fixtures():
            with tarfile.open(package, ignore_zeros=True) as archive:
                for item in archive:
                    if item.name.lstrip("./") in replacements or item.name.startswith((".SIGN.", ".PKGINFO")):
                        continue
                    if item.isfile() or item.isdir() or item.issym():
                        image.addfile(item, archive.extractfile(item) if item.isfile() else None)
        if args.elf:
            with tarfile.open(reference) as ref:
                for item in ref:
                    if item.isfile():
                        image.addfile(item, ref.extractfile(item))
    adb("shell", "run-as", PACKAGE, "rm", "-rf", "cache/comparison")
    adb("shell", "run-as", PACKAGE, "mkdir", "-p", "cache/comparison")
    adb("shell", "run-as", PACKAGE, "tar", "-xf", "-", "-C", "cache/comparison", input=data.getvalue())
    if args.gui:
        adb("shell", "run-as", PACKAGE, "mkdir", "-p", "files/ubuntu-x11")
        adb("shell", "run-as", PACKAGE, "tar", "-xf", "-", "-C", "files/ubuntu-x11", input=reference.read_bytes())
    adb("shell", "am", "start", "-S", "-W", "-n", PACKAGE + "/.Comparison", "--ez", "arm64", str(args.arm64).lower(), "--ez", "elf", str(args.elf).lower(),
        "--ez", "gui", str(args.gui).lower(), "--ez", "longMawk", str(args.long_mawk).lower(), "--ez", "installed", str(args.installed).lower())
    pid = adb("shell", "pidof", "-s", PACKAGE)
    for _ in range(420 if args.gui else 120):
        log = adb("logcat", "-d", "--pid=" + pid, "-v", "raw", "-s", "RuntimeComparison")
        if "COMPLETE" in log or "FAILED" in log:
            print(log)
            if "COMPLETE" not in log:
                raise SystemExit(1)
            if args.gui:
                for name in ("xset", "xeyes"):
                    rows = [dict(re.findall(r"(\w+)=(\d+)", line)) for line in log.splitlines()
                            if line.startswith(name + " ")]
                    if [int(row["round"]) for row in rows] != list(range(11)):
                        raise SystemExit("Incomplete X11 comparison")
                    for engine in ("proot", "arm64"):
                        samples = [int(row[engine]) for row in rows[1:]]
                        print(name, engine, "median", statistics.median(samples), "us")
                return
            if args.elf:
                for name in (("mawk",) if args.long_mawk else ("seq", "mawk")):
                    rows = [dict(re.findall(r"(\w+)=(\d+)", line)) for line in log.splitlines() if line.startswith(name + " ")]
                    if [int(row["round"]) for row in rows] != list(range(25)):
                        raise SystemExit("Incomplete ELF comparison")
                    for engine in ("proot", "resident", "arm64"):
                        values = sorted(int(row[engine]) for row in rows[1:])
                        print(f"{name} {engine} median {statistics.median(values)} us p95 {values[22]} us")
                return
            if args.arm64:
                for mode, engines in [("warm", ["vm", "proot", "arm64"]), ("command", ["vm", "proot", "resident", "arm64"])]:
                    rows = [dict(re.findall(r"(\w+)=(\d+)", line)) for line in log.splitlines() if line.startswith(mode + " ")]
                    if [int(row["round"]) for row in rows] != list(range(25)):
                        raise SystemExit("Incomplete ARM64 comparison")
                    for engine in engines:
                        values = sorted(int(row[engine]) for row in rows[1:])
                        print(f"{mode} {engine} median {statistics.median(values)} us p95 {values[22]} us")
                return
            rows = {}
            for name, n, vm, proot, resident in re.findall(r"(\w+) round=(\d+) vm_us=(\d+) proot_us=(\d+) resident_us=(\d+)", log):
                if int(n):
                    rows.setdefault(name, []).append((int(vm), int(proot), int(resident)))
            if len(rows) != 5 or any(len(group) != 9 for group in rows.values()):
                raise SystemExit("Incomplete comparison")
            for name, group in rows.items():
                vm, proot, resident = map(statistics.median, zip(*group))
                print(f"{name} median VM {vm/1000:.3f} ms PRoot {proot/1000:.3f} ms resident {resident/1000:.3f} ms")
            filters = re.findall(r"filter round=(\d+) vm_us=(\d+) worker_us=(\d+)", log)
            if len(filters) != 101:
                raise SystemExit("Incomplete filter comparison")
            for index, engine in [(1, "VM"), (2, "PRoot")]:
                times = sorted(int(row[index]) for row in filters[1:])
                print(f"{engine} filter median {statistics.median(times)} us p95 {times[94]} us")
            return
        time.sleep(1)
    raise SystemExit("Comparison timed out")


if __name__ == "__main__":
    main()
