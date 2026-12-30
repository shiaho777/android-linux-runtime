from pathlib import Path
from hashlib import sha256
import argparse
import os
import re
import subprocess
import tempfile
import struct


def verify(path, expected):
    if sha256(path.read_bytes()).hexdigest() != expected:
        raise ValueError(f"Unexpected input {path.name}")


def check(tools, image, work):
    name = image.name
    notes = subprocess.check_output([tools / "llvm-readelf", "-n", image], text=True)
    ident = re.search(r"Build ID: ([a-f0-9]{40})", notes)[1]
    data = work / "usr/lib/debug/.build-id" / ident[:2] / (ident[2:] + ".debug")
    symbols = subprocess.check_output([tools / "llvm-nm", "-an", data], text=True)
    table = {key: int(address, 16) for address, key in re.findall(r"^([0-9a-f]+) . (\S+)$", symbols, re.M)}
    keys = ["__libc_malloc", "__libc_thread_freeres", "__malloc_fork_lock_parent",
            "__malloc_fork_unlock_parent", "__malloc_fork_unlock_child"] if name == "libc.so.6" else ["_rtld_global"]
    if "_rtld_global" in keys:
        debug = subprocess.check_output([tools / "llvm-dwarfdump", "--debug-info", data], text=True)
        for key in ["_dl_load_lock", "_dl_load_write_lock", "_dl_load_tls_lock"]:
            location = re.search(r'DW_AT_name\s+\("' + key + r'"\).*?DW_AT_data_member_location\s+\((0x[0-9a-f]+)\)', debug, re.S)
            table[key] = int(location[1], 16)
            keys.append(key)
    return ident, [table[key] for key in keys], table


def thread_layout(image, symbols):
    data = image.read_bytes()
    if data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", data, 18)[0] != 183:
        raise ValueError("Expected an AArch64 ELF")
    start = struct.unpack_from("<Q", data, 32)[0]
    stride, count = struct.unpack_from("<HH", data, 54)
    segments = [struct.unpack_from("<IIQQQQ", data, start + i * stride) for i in range(count)]

    def word(name, index=0):
        address = symbols["_thread_db_" + name] + 4 * index
        offset, = (file + address - va for kind, _, file, va, _, length in segments
                   if kind == 1 and va <= address <= va + length - 4)
        return struct.unpack_from("<I", data, offset)[0]

    size = word("sizeof_pthread")
    tid = word("pthread_tid", 2)
    keys = word("pthread_specific", 2)
    if (word("pthread_dtvp", 2) != size or not 512 <= size <= 8192 or size % 16 or
            word("pthread_tid") != 32 or tid % 4 or tid + 4 > size or keys % 8 or
            keys < 512 or keys + 256 > size or word("sizeof_pthread_key_data_level2") != 512 or
            word("__pthread_keys", 1) != 1024):
        raise ValueError("Incompatible NPTL layout")
    return [size, tid, keys]


PACKAGES = {
    "2.41-6ubuntu1": (
        "b06fa1f5fa0ab4a24f771de8a97e9467a3ce749a1e179f79229ab1f4d6ffd826",
        "8e2b44cce7ce03960bb9d870cd437216b29c25052cc3c87842b0262d65678076",
        "f460017e263d17aae26e4df2b5b78da06f5c35863f1bb31ac51bd3eaa070b3b5"),
    "2.42-0ubuntu3": (
        "57108e4e8c54b3742eea26e85684f424a7bf4eaaa4f20b1089a3373b599c3113",
        "95279c46f36b7e4506fdf82bea3a13e3e09ff71cb3d59e5602063422e5bd6030",
        "3a40cbf416f81f557cd0d5049efc161107f5c4e4c5576513627012bb410ca727"),
}


def generate(tools, directory, package, version):
    debug, libc, loader = PACKAGES[version]
    verify(package, debug)
    ids, offsets = [], []
    with tempfile.TemporaryDirectory() as work:
        packed = subprocess.check_output(["ar", "p", package, "data.tar.zst"])
        data = subprocess.run(["zstd", "-dc"], input=packed, stdout=subprocess.PIPE, check=True)
        subprocess.run(["tar", "-xf", "-", "-C", work, "./usr/lib/debug/.build-id"], input=data.stdout, check=True)
        for name, expected in [("libc.so.6", libc), ("ld-linux-aarch64.so.1", loader)]:
            image = directory / name
            verify(image, expected)
            ident, values, table = check(tools, image, Path(work))
            if name == "libc.so.6":
                thread = thread_layout(image, table)
            ids.append("{" + ",".join(f"0x{x:02x}" for x in bytes.fromhex(ident)) + "}")
            offsets.extend(values)
    offsets.extend(thread)
    return "{\n    " + ",\n    ".join(ids + [", ".join(map(hex, offsets))]) + "\n},"
def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("directory", type=Path, nargs="?")
    parser.add_argument("debug_deb", type=Path, nargs="?")
    parser.add_argument("--version", choices=PACKAGES, default="2.41-6ubuntu1")
    parser.add_argument("--emit", action="store_true")
    parser.add_argument("--generate-all", type=Path)
    args = parser.parse_args()
    tools, = Path(os.environ["ANDROID_NDK_HOME"]).glob("toolchains/llvm/prebuilt/*/bin")
    header = Path(__file__).resolve().parents[1] / "native/ubuntu_layouts.h"
    if args.generate_all:
        if args.directory or args.debug_deb or args.emit:
            parser.error("--generate-all expects only a directory of versioned inputs")
        rows = []
        for version in PACKAGES:
            source = args.generate_all / version
            rows.append(generate(tools, source, source / "debug.deb", version))
        if len(set(rows)) != len(rows):
            raise ValueError("Duplicate runtime layouts")
        with tempfile.TemporaryDirectory(dir=header.parent) as tmp:
            output = Path(tmp) / header.name
            output.write_text("\n".join(rows) + "\n")
            os.replace(output, header)
        print("Generated", len(rows), "verified layouts")
        return
    if not args.directory or not args.debug_deb:
        parser.error("provide extracted libraries and a debug package")
    row = generate(tools, args.directory, args.debug_deb, args.version)
    if args.emit:
        print(row)
    elif header.read_text().count(row) != 1:
        raise ValueError(f"Layout mismatch for {args.version}")
    else:
        print(args.version, "verified 2 build IDs and 12 layout values")


if __name__ == "__main__":
    main()
