"""On-disk guarantees of the profile-local head exporter."""
import concurrent.futures
import ctypes
import errno
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_mesh_opt import build_nif

PORT = Path(__file__).resolve().parents[1] / "ios/runtime-port"


@unittest.skipUnless(os.name == "posix", "profile export uses POSIX directory descriptors")
class HeadFileTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        lib = Path(cls.tmp.name) / "head.so"
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra",
                        "-Werror", "-shared", "-fPIC", PORT / "mod_ece_head_file.c",
                        "-o", lib], check=True)
        cls.library = ctypes.CDLL(str(lib))
        cls.write = cls.library.skyrim_ece_write_head_nif
        cls.write.argtypes = [ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p]
        cls.write.restype = ctypes.c_int

    def output(self, profile, data):
        fd = os.open(profile, os.O_RDONLY | os.O_DIRECTORY)
        try:
            name = ctypes.create_string_buffer(32)
            result = self.write(fd, data, len(data), name)
            return result, name.value.decode()
        finally:
            os.close(fd)

    def test_overlapping_exports_and_profile_isolation(self):
        data = [build_nif([("NiNode", bytes([i])*128)]) for i in range(20)]
        with tempfile.TemporaryDirectory() as folder:
            first = Path(folder, "A")
            second = Path(folder, "B")
            first.mkdir()
            second.mkdir()
            with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
                outs = list(pool.map(lambda b: self.output(first, b), data))
            files = first / "ECE Exports"
            self.assertEqual(len(set(outs)), len(data))
            for (err, name), payload in zip(outs, data):
                self.assertEqual(err, 0)
                self.assertEqual((files / name).read_bytes(), payload)
            self.assertEqual(len(list(files.iterdir())), len(data))
            self.assertEqual(self.output(second, data[-1]), (0, "Head-0001.nif"))

    def test_bad_container_and_symlink_paths(self):
        data = build_nif([("NiNode", b"encoded")])
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            self.assertEqual(self.output(root, b"bad"), (errno.EINVAL, ""))
            exports = root / "ECE Exports"
            self.assertFalse(exports.exists())
            target = root / "other"
            target.mkdir()
            exports.symlink_to(target, target_is_directory=True)
            self.assertNotEqual(self.output(root, data)[0], 0)
            self.assertFalse(list(target.iterdir()))
            exports.unlink()
            exports.mkdir()
            sentinel = target / "original.nif"
            sentinel.write_bytes(b"original")
            (exports / "Head-0001.nif").symlink_to(sentinel)
            self.assertEqual(self.output(root, data), (0, "Head-0002.nif"))
            self.assertEqual(sentinel.read_bytes(), b"original")
