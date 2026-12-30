import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import time

PACKAGE = "org.andmx.runtime.demo"
ANSI = re.compile(r"\x1b(?:\[[0-?]*[ -/]*[@-~]|[78])")
SUCCESS = re.compile(r"(?m)^ALPINE_JQ_OK=42\s*$")


def fixtures():
    from prepare import download
    base = "https://dl-cdn.alpinelinux.org/alpine/v3.24/"
    return [
        download(base + "releases/aarch64/", "alpine-minirootfs-3.24.4-aarch64.tar.gz",
                 "4b14c18f7e90a063b61462ea1462a5732c154bf6adad594974fe6487cd98a8de"),
        download(base + "main/aarch64/", "oniguruma-6.9.10-r0.apk",
                 "df2b17f23b16edb362db6cc4750c4e51afe91573616c2c123365b94fdec29036"),
        download(base + "main/aarch64/", "jq-1.8.2-r0.apk",
                 "1c146410d19ea643e81414352bc259ef9d2bf75d8c7208334614cca124a13f43"),
    ]


def editor_identities(output, editable):
    rows = re.findall(r"(?m)^EDITOR (mousepad|featherpad) (boot [0-9a-f]{16} pid \d+ start \d+ xid \d+ "
                      r"threads \d+(?:,\d+)+ text [0-9a-f]{16}) editable " + str(editable) + "$", output)
    if "READ_ONLY_USR=EROFS" not in output or len(rows) != 2 or set(dict(rows)) != {"mousepad", "featherpad"}:
        raise SystemExit("Missing editor identity or read-only mount")
    return dict(rows)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("serial")
    parser.add_argument("mode", choices=("editors-save", "editors-policy", "editors-resume", "first-stop", "install", "persist", "policy", "packages", "exec", "checkpoint", "graphics", "profiles", "portable", "translation", "filesystem", "installed", "arm64", "ubuntu", "virgl", "cold", "parallel", "gui", "resume", "glresume", "glsave", "glload", "scanout"))
    parser.add_argument("--ubuntu-image", type=Path)
    parser.add_argument("--sha256")
    parser.add_argument("--saved-log", type=Path)
    parser.add_argument("--cached", action="store_true")
    parser.add_argument("--timeout", type=int, default=360)
    args = parser.parse_args()
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
    adb = str(Path(sdk) / "platform-tools/adb") if sdk else "adb"

    def device(*command):
        return subprocess.check_output([adb, "-s", args.serial, *command], text=True)

    package = PACKAGE + ".probe" if args.mode == "policy" else PACKAGE
    if args.mode.startswith("editors-"):
        suspended = device("shell", "run-as", package, "sh", "-c",
                           "'if test -e no_backup/alr/desktop.gcm; then echo yes; else echo no; fi'").strip()
        if suspended != ("no" if args.mode == "editors-save" else "yes"):
            raise SystemExit("Unexpected editor checkpoint state")
        boot = hashlib.sha256(device("shell", "cat", "/proc/sys/kernel/random/boot_id").encode()).hexdigest()[:16]
        print("ANDROID_BOOT=" + boot, flush=True)
        if args.mode == "editors-resume":
            if not args.saved_log:
                parser.error("Pass the editors-save output with --saved-log")
            saved = args.saved_log.read_text()
            previous = re.search(r"(?m)^ANDROID_BOOT=([0-9a-f]{16})$", saved)
            if not previous or previous[1] == boot or "LAB_OK=editors-save" not in saved:
                raise SystemExit("Expected a successful save before Android reboot")
            before = editor_identities(saved, 0)
    if args.ubuntu_image is not None or args.sha256 is not None:
        if args.mode not in ("editors-save", "ubuntu", "virgl", "cold", "parallel", "gui", "resume", "glresume", "glsave", "glload", "scanout") or not args.ubuntu_image or not args.sha256:
            parser.error("Pass both --ubuntu-image and --sha256 in a desktop test mode")
        from ubuntu import digest
        if digest(args.ubuntu_image) != args.sha256:
            raise SystemExit("Local Ubuntu SHA-256 mismatch")
        device("shell", "am", "force-stop", package)
        device("shell", "run-as", package, "mkdir", "-p", "files")
        with args.ubuntu_image.open("rb") as source:
            subprocess.run([adb, "-s", args.serial, "shell", "run-as", package, "sh", "-c",
                            "'cat >files/ubuntu.sqfs.new'"], stdin=source, check=True)
        if device("shell", "run-as", package, "sha256sum", "files/ubuntu.sqfs.new").split()[0] != args.sha256:
            raise SystemExit("Transferred Ubuntu SHA-256 mismatch")
        device("shell", "run-as", package, "sh", "-c", "'echo " + args.sha256 +
               " >files/ubuntu.sha256.new && mv files/ubuntu.sqfs.new files/ubuntu.sqfs && mv files/ubuntu.sha256.new files/ubuntu.sha256'")
    if args.cached or args.mode == "packages":
        root, onig, jq = fixtures()
        directory = "files/linux-runtime/alpine-3.24.4"
        device("shell", "run-as", package, "mkdir", "-p", directory)
        files = [(root, directory + "/rootfs.tgz")] if args.cached else []
        if args.mode == "packages":
            files.extend([(onig, "cache/oniguruma.apk"), (jq, "cache/jq.apk")])
        for source, path in files:
            subprocess.run([adb, "-s", args.serial, "shell", "run-as", package, "sh", "-c",
                            "'cat >" + path + ".new && mv " + path + ".new " + path + "'"],
                           input=source.read_bytes(), check=True)
    device("shell", "am", "start", "-S", "-W", "-n", package + "/" + PACKAGE + ".MainActivity", "--es", "smoke", args.mode)
    pid = device("shell", "pidof", "-s", package).strip()
    deadline = time.monotonic() + args.timeout
    printed = 0
    while time.monotonic() < deadline:
        output = device("logcat", "-d", "--pid=" + pid, "-v", "raw", "-s", "LinuxRuntimeDemo")
        print(output[printed:], end="", flush=True)
        printed = len(output)
        if args.mode in ("editors-save", "editors-policy", "editors-resume", "checkpoint", "graphics", "profiles", "portable", "translation", "filesystem", "installed", "arm64", "ubuntu", "virgl", "cold", "parallel", "gui", "resume", "glresume", "glsave", "glload", "scanout"):
            if "LAB_FAILED=" in output:
                raise SystemExit("Runtime experiment failed")
            if "LAB_OK=" + args.mode in output:
                if args.mode == "editors-save":
                    editor_identities(output, 0)
                    device("shell", "sync")
                if args.mode == "editors-resume":
                    if editor_identities(output, 1) != before:
                        raise SystemExit("Editor state changed across Android reboot")
                    print("SAME_GUEST_EDITORS_AND_THREADS")
                if args.mode.startswith("editors-"):
                    device("shell", "run-as", package, "test", "!", "-e", "no_backup/alr/alr.state")
                    exists = ["-f"] if args.mode != "editors-resume" else ["!", "-e"]
                    device("shell", "run-as", package, "test", *exists, "no_backup/alr/desktop.gcm")
                return
        elif args.mode in ("exec", "packages"):
            if "EXEC_FAILED" in output:
                raise SystemExit("Guest execution failed")
            if all(key in output for key in ("EXEC_OK=42", "EXEC_BOUNDARIES_OK", "GUEST_TMPFS_OK")):
                if args.mode == "packages" and "EXEC_INSTALLED" not in output:
                    raise SystemExit("Package installation was not observed")
                return
        elif args.mode == "policy":
            if "NATIVE_DYNAMIC_EXIT=" in output:
                expected = ("TARGET_SDK=36", "FILE_RX_ERRNO=", "DIRECT_EXEC_", "POLICY_PROBE_EXIT=0",
                            "NATIVE_STATIC_BUSYBOX_OK", "NATIVE_STATIC_EXIT=0",
                            "NATIVE_DYNAMIC_BUSYBOX_OK", "NATIVE_DYNAMIC_EXIT=0")
                if all(marker in output for marker in expected):
                    return
                raise SystemExit("Alpine did not complete the native probe")
        elif "Alpine exited with status" in output:
            if args.mode == "first-stop" and "ALPINE_FIRST_STOP_REQUESTED" in output:
                return
            if SUCCESS.search(ANSI.sub("", output)) and "Alpine exited with status 0" in output:
                return
            raise SystemExit("Alpine did not complete the jq validation")
        time.sleep(2)
    raise SystemExit("Timed out waiting for Alpine validation")


if __name__ == "__main__":
    main()
