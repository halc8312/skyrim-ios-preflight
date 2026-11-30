"""External save staging with authored files, independent of UIKit."""
import ctypes
import errno
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
COSAVE = ROOT / "experiments/skse-cosave"


def authored_save(version=9):
    def wstr(value):
        return struct.pack("<H", len(value)) + value

    header = (struct.pack("<II", version, 1) + wstr(b"Fixture") + struct.pack("<I", 1)
              + wstr(b"Room") + wstr(b"Day 1") + wstr(b"Fixture")
              + struct.pack("<HffQII", 0, 0, 1, 0, 1, 1))
    plugins = b"\x01" + wstr(b"Fixture.esp")
    return (b"TESV_SAVEGAME" + struct.pack("<I", len(header)) + header + b"\0" * 3
            + bytes([74]) + struct.pack("<I", len(plugins)) + plugins)


class SaveFilesTransferTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc or os.name != "posix":
            raise unittest.SkipTest("POSIX C compiler required")
        build = tempfile.TemporaryDirectory(prefix="save-transfer-test-")
        cls.addClassCleanup(build.cleanup)
        binary = Path(build.name) / "save-transfer"
        mode = "-dynamiclib" if sys.platform == "darwin" else "-shared"
        subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fPIC", mode,
                        "-I", str(PORT), "-I", str(COSAVE), str(PORT / "mod_save_transfer.c"),
                        str(PORT / "mod_analyze.c"), str(PORT / "mod_plugins.c"),
                        str(COSAVE / "inspect.c"), str(COSAVE / "records.c"), "-o", str(binary)],
                       check=True, timeout=90)
        api = ctypes.CDLL(str(binary))
        api.skyrim_save_transfer_stage.argtypes = [ctypes.c_char_p] * 3
        api.skyrim_save_transfer_check.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int)]
        cls.stage_file = api.skyrim_save_transfer_stage
        cls.check_files = api.skyrim_save_transfer_check

    def setUp(self):
        run = tempfile.TemporaryDirectory(prefix="save-transfer-fixture-")
        self.addCleanup(run.cleanup)
        self.root = Path(run.name).resolve()
        self.stage = self.root / "workspace"
        self.stage.mkdir()
        self.source = self.root / "Selected Save.ess"

    def check(self):
        companion = ctypes.c_int(-1)
        status = self.check_files(os.fsencode(self.stage), b"Selected Save.ess", ctypes.byref(companion))
        return status, companion.value

    def copy(self, source, name):
        return self.stage_file(os.fsencode(self.stage), os.fsencode(source), name)

    def test_stage_copies_bytes_without_overwrite_and_checks_the_companion(self):
        ess = authored_save()
        self.source.write_bytes(ess)
        self.assertEqual(self.copy(self.source, b"Selected Save.ess"), 0)
        self.assertEqual(self.check(), (0, 0))
        self.assertEqual(self.copy(self.source, b"Selected Save.ess"), errno.EEXIST)
        self.assertEqual((self.stage / self.source.name).read_bytes(), ess)
        side = self.root / "selected save.SKSE"
        co_save = b"SKSE" + struct.pack("<4I", 1, 0x01070030, 0x09200000, 0)
        side.write_bytes(co_save)
        self.assertEqual(self.copy(side, b"selected save.SKSE"), 0)
        self.assertEqual(self.check(), (0, 1))
        self.assertEqual(side.read_bytes(), co_save)
        (self.stage / side.name).write_bytes(b"SKSE")
        self.assertEqual(self.check(), (errno.EBADMSG, 0))
        self.assertEqual(self.source.read_bytes(), ess)

    def test_refuses_other_save_versions_and_unsafe_or_oversize_inputs(self):
        self.source.write_bytes(authored_save(12))
        self.assertEqual(self.copy(self.source, b"Selected Save.ess"), 0)
        self.assertEqual(self.check(), (errno.EBADMSG, 0))
        alias = self.root / "alias.ess"
        alias.symlink_to(self.source)
        self.assertNotEqual(self.copy(alias, b"alias.ess"), 0)
        self.assertEqual(self.copy(self.source, b"../outside.ess"), errno.EINVAL)
        with self.source.open("wb") as stream:
            stream.truncate(512 * 1024 * 1024 + 1)
        self.assertEqual(self.copy(self.source, b"large.ess"), errno.EFBIG)
        self.assertEqual([p.name for p in self.stage.iterdir()], ["Selected Save.ess"])


if __name__ == "__main__":
    unittest.main()
