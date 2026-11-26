import argparse
import os
from pathlib import Path
import re
import subprocess
import time

PACKAGE = "org.andmx.runtime.demo"
ANSI = re.compile(r"\x1b(?:\[[0-?]*[ -/]*[@-~]|[78])")
SUCCESS = re.compile(r"(?m)^ALPINE_JQ_OK=42\s*$")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("serial")
    parser.add_argument("mode", choices=("first-stop", "install", "persist", "policy"))
    parser.add_argument("--timeout", type=int, default=360)
    args = parser.parse_args()
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
    adb = str(Path(sdk) / "platform-tools/adb") if sdk else "adb"

    def device(*command):
        return subprocess.check_output([adb, "-s", args.serial, *command], text=True)

    package = PACKAGE + ".probe" if args.mode == "policy" else PACKAGE
    device("shell", "am", "start", "-S", "-W", "-n", package + "/" + PACKAGE + ".MainActivity", "--es", "smoke", args.mode)
    pid = device("shell", "pidof", package).strip()
    deadline = time.monotonic() + args.timeout
    printed = 0
    while time.monotonic() < deadline:
        output = device("logcat", "-d", "--pid=" + pid, "-v", "raw", "-s", "LinuxRuntimeDemo")
        print(output[printed:], end="", flush=True)
        printed = len(output)
        if args.mode == "policy":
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
