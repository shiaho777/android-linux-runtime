import argparse
import csv
import re
import statistics
import subprocess
import time
from pathlib import Path

PACKAGE = "dev.pocketlinux.lab"


def run(serial, mode):
    def device(*args):
        return subprocess.check_output(["adb", "-s", serial, *args], text=True)

    device("shell", "am", "start", "-S", "-W", "-n", PACKAGE + "/.EditorActivity", "--es", "mode", mode)
    pid = device("shell", "pidof", "-s", PACKAGE).strip()
    deadline = time.monotonic() + 240
    while time.monotonic() < deadline:
        log = device("logcat", "--pid=" + pid, "-v", "raw", "-d", "-s", "NativeLab", "AndroidRuntime")
        if "Editor failed" in log or "FATAL EXCEPTION" in log:
            raise RuntimeError("Editor failed. Inspect local logs for PID " + pid)
        if "RESULT=OK" in log:
            return log
        time.sleep(1)
    raise TimeoutError("No result for " + mode)


def summarize(editor, log, writer):
    saved = re.findall(r"^SAVED=(native|proot) round=(\d+) frame_us=(\d+) total_us=(\d+)$", log, re.M)
    closed = re.findall(r"^CLOSED=(native|proot) round=(\d+) exit=(\d+)$", log, re.M)
    order = [(("native", "proot")[(r + i) % 2], str(r)) for r in range(9) for i in range(2)]
    if [(m, n) for m, n, _, _ in saved] != order or closed != [(m, n, "0") for m, n in order] or "RESULT=OK" not in log:
        raise ValueError("Incomplete trial or abnormal exit")
    for mode, round_id, frame, total in saved:
        writer.writerow([editor, mode, round_id, frame, total])
    for mode in ("native", "proot"):
        pairs = [(int(f), int(t)) for m, r, f, t in saved if m == mode and int(r)]
        print(editor, mode, "median frame and save us", *map(statistics.median, zip(*pairs)))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("serial")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    with args.output.open("x", newline="") as output:
        writer = csv.writer(output)
        writer.writerow(["editor", "backend", "round_0_is_warmup", "frame_us", "saved_us"])
        for name, mode in (("Mousepad", "compare"), ("FeatherPad", "qt-compare")):
            summarize(name, run(args.serial, mode), writer)


if __name__ == "__main__":
    main()
