import hashlib
from pathlib import Path
from types import SimpleNamespace
import tempfile
import unittest
from unittest.mock import patch

from elf_bundle import check_symbols, index_archive, inspect, resolve


class BundleTest(unittest.TestCase):
    def test_x11_dependency_graph(self):
        from ubuntu_x11 import closure
        files = {"usr/bin/client": Path("client"), "lib/a.so": Path("a"), "lib/b.so": Path("b")}
        edges = {"client": ["a.so"], "a": ["b.so"], "b": ["a.so"]}
        with patch("ubuntu_x11.inspect", side_effect=lambda tool, path: ("-", edges[str(path)])):
            result = closure(None, files, ["client"])
            self.assertEqual(set(result), {"usr/bin/client", "lib/aarch64-linux-gnu/a.so", "lib/aarch64-linux-gnu/b.so"})
            del files["lib/b.so"]
            with self.assertRaisesRegex(ValueError, "Missing dependency b.so"):
                closure(None, files, ["client"])

    def test_x11_rejects_search_path(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "app"
            path.write_bytes(b"\x7fELF\x02\x01" + bytes(10) + b"\x03\0\xb7\0")
            with patch("elf_bundle.subprocess.check_output", return_value="(RUNPATH) [/tmp]"):
                with self.assertRaisesRegex(ValueError, "search path"):
                    inspect("llvm-readelf", path)

    def test_platform_plugin_closure(self):
        from ubuntu_x11 import closure
        plugin = "usr/lib/aarch64-linux-gnu/qt6/plugins/platforms/libqxcb.so"
        files = {"usr/bin/editor": Path("app"), plugin: Path("plugin"), "lib/libXcbQpa.so": Path("xcb")}
        with patch("ubuntu_x11.inspect", side_effect=lambda tool, path: ("-", ["libXcbQpa.so"] if path.name == "plugin" else [])):
            self.assertEqual(set(closure(None, files, ["editor"])), {"usr/bin/editor"})
            result = closure(None, files, ["editor"], [plugin])
            self.assertEqual(result["lib/aarch64-linux-gnu/libXcbQpa.so"], Path("xcb"))
            with self.assertRaisesRegex(ValueError, "Missing dependency"):
                closure(None, files, ["editor"], ["plugins/unknown"])

    def test_image_paths(self):
        binary = Path("cache/loader")
        files = {"lib": "usr/lib", "usr/lib/ld.so": "usr/lib/aarch64/ld.so", "usr/lib/aarch64/ld.so": binary}
        self.assertEqual(resolve(files, "/lib/ld.so"), binary)
        self.assertIsNone(resolve(files, "../../private/app"))
        with self.assertRaisesRegex(ValueError, "Cyclic"):
            resolve({"a": "b", "b": "a"}, "/a")

    def test_digest_before_unpack(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "bad.tar"
            path.write_bytes(b"not a tar")
            args = SimpleNamespace(rootfs=path, sha256=hashlib.sha256(b"").hexdigest(), program=["/usr/bin/a"])
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                index_archive(args, Path(temp))

    def test_wrong_architecture(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "amd64"
            path.write_bytes(b"\x7fELF\x02\x01" + bytes(10) + b"\x03\0\x3e\0")
            with self.assertRaisesRegex(ValueError, "ARM64 ELF"):
                inspect("llvm-readelf", path)

    def test_required_symbols(self):
        with patch("elf_bundle.subprocess.check_output", side_effect=[" U open@GLIBC_2.17\n w optional\n", "a0 T open\n"]):
            check_symbols("llvm-nm", "app", ["app", "lib"])
        with patch("elf_bundle.subprocess.check_output", return_value=" U re_search\n"):
            with self.assertRaisesRegex(ValueError, "re_search"):
                check_symbols("llvm-nm", "app", ["app"])


if __name__ == "__main__":
    unittest.main()
