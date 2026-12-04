"""Portable iPhone exporter with authored and explicitly supplied LE saves."""
# SPDX-License-Identifier: GPL-3.0-only
import errno
import hashlib
import os
from pathlib import Path
import random
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "experiments/classic-racemenu-apply"))
import ece_ess_face as oracle
import test_ece_ess_face as fixture


@unittest.skipUnless(os.name == "posix", "The app uses POSIX pread and stat")
class NativeSaveSlotTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("Requires a native C compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        folder = Path(cls.tmp.name)
        cls.exe = folder / "export"
        port = ROOT / "ios/runtime-port"
        flags = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic", "-I", port]
        link = []
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"]
            if sys.platform.startswith("linux"):
                flags.append("-fno-pie")
                link.append("-no-pie")
        obj = folder / "save.o"
        # Include libc before redirecting test calls. GCC's fortified pread
        # is an inline wrapper that otherwise redirects the renamed function
        # back to the real symbol, bypassing the controllable test reader.
        injection = folder / "fixture_io.h"
        injection.write_text(
            "#ifdef __APPLE__\n#define _DARWIN_C_SOURCE\n#else\n#define _POSIX_C_SOURCE 200809L\n#endif\n"
            "#include <unistd.h>\nssize_t fixture_pread(int, void *, size_t, off_t);\n"
            "#define pread(fd, out, n, offset) fixture_pread((fd), (out), (n), (offset))\n", encoding="ascii")
        subprocess.run([cc, *flags, "-include", injection, "-c", port / "mod_ece_save_slot.c", "-o", obj],
                       check=True, timeout=40)
        subprocess.run([cc, *flags, obj, port / "mod_ece_slot.c", ROOT / "tests/native/test_mod_ece_save_slot.c",
                        *link, "-lz", "-o", cls.exe], check=True, timeout=40)

    def invoke(self, path, mode="normal", capacity=512):
        out = subprocess.check_output([self.exe, path, str(capacity), mode], timeout=12)
        status, slot = out.split(b"\n", 1)
        return int(status), slot

    def authored(self, data, mode="normal", capacity=512):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "input.ess"
            path.write_bytes(data)
            result = self.invoke(path, mode, capacity)
            self.assertEqual(path.read_bytes(), data)
            return result

    def test_editor_marks_origin_without_leaking_names_or_guessing_a_head(self):
        for race, sex, expected in [
            (b"NordRace", 1, b"NordRace"), (b"ygNord", 0, b"ygNord"),
            (b"KhajiitRace", 0xffff, b"KhajiitRace"), (b"", 0, b"unknown"),
            (b"x" * 64, 0, b"unknown"), (b"NordRace\n# SkyrimIOS sex: 1", 0, b"unknown"),
            (b"NordRace\x00other", 1, b"unknown")
        ]:
            data = fixture.save([fixture.entry(fixture.face())], race=race, sex=sex)
            error, edited = self.authored(data, mode="editor")
            self.assertEqual(error, 0)
            origin = b"# SkyrimIOS race: " + expected + b"\n"
            if sex in (0, 1):
                origin += b"# SkyrimIOS sex: %d\n" % sex
            self.assertIn(origin, edited)
            self.assertEqual(edited.replace(origin, b"", 1), self.authored(data)[1])
            self.assertNotIn(b"private-", edited)
            self.assertEqual(self.authored(data, mode="editor", capacity=len(edited)), (errno.ENOSPC, b""))

    def test_ref_modes_codecs_optional_fields_and_page_boundaries(self):
        flags = oracle.KNOWN_FLAGS
        for width in (1, 2, 4):
            for compressed in (True, False):
                for key in (1, 0x400007):
                    payload = fixture.face(-0.125, flags=flags)
                    if width == 1 and len(payload) > 255:
                        continue
                    rows = [fixture.entry(b"unrelated" * 1600, key=2, width=2),
                            fixture.entry(b"not a player", key=0x800007, typ=1),
                            fixture.entry(payload, key=key, width=width, compressed=compressed, flags=flags)]
                    data = fixture.save(rows, master=b"SKYRIM.ESM")
                    expected, _ = oracle.stock_slot(oracle.inspect(data))
                    self.assertEqual(self.authored(data), (0, expected))
        many = [fixture.entry(b"x", key=0x400099)] * 2200
        data = fixture.save([*many, fixture.entry(fixture.face(), key=5823), *many],
                            refs=[14] * 5822 + [7, 14])
        self.assertEqual(self.authored(data), (0, oracle.stock_slot(oracle.inspect(data))[0]))

    def test_six_decimal_canonical_bytes_for_signed_zero_ties_and_binary32_values(self):
        values = [-0.0, -1, 1, 0.0078125, 0.0234375, -0.0234375,
                  struct.unpack("<f", struct.pack("<I", 1))[0], -float.fromhex("0x1p-126")]
        rnd = random.Random(17839)
        for _ in range(12):
            words = [rnd.randrange(0x3f800001) | (rnd.randrange(2) << 31) for _ in range(10)]
            sample = values + list(struct.unpack("<10f", struct.pack("<10I", *words)))
            data = fixture.stock_save(sample)
            self.assertEqual(self.authored(data), (0, oracle.stock_slot(oracle.inspect(data))[0]))

    def test_no_player_face_and_wrong_formats(self):
        for rows in ([], [fixture.entry(b"free", key=2)], [fixture.entry(b"", flags=0)],
                     [fixture.entry(fixture.face(erase=True))], [fixture.entry(fixture.face(shape=b"\x00"))]):
            self.assertEqual(self.authored(fixture.save(rows)), (errno.ENODATA, b""))
        for value in (2.0, -1.5, float.fromhex("0x1.fffffep127")):
            data = fixture.stock_save([value] + [0.0] * 17)
            self.assertEqual(self.authored(data), (errno.ENOTSUP, b""))
        for data in (fixture.save([], edition=12), fixture.save([], form=73),
                     fixture.save([fixture.entry(b"", flags=1 << 22)]),
                     fixture.save([fixture.entry(b"bad", version=73)]),
                     fixture.save([fixture.entry(fixture.face(shape=b"\x01" + fixture.u(20)))])):
            self.assertEqual(self.authored(data), (errno.ENOTSUP, b""))

    def test_malformed_including_ambiguous_player_and_zlib_tail(self):
        payload = fixture.face()
        packed = zlib.compress(payload)
        cases = [b"", b"TESV_SAVEGAME", fixture.save([], master=b"SkyrIm.esX"),
                 fixture.save([fixture.entry(payload), fixture.entry(payload, key=1)]),
                 fixture.save([fixture.entry(payload, key=16)]), fixture.save([fixture.entry(payload, key=0)]),
                 fixture.save([fixture.entry(payload, key=0xc00007)]), fixture.save([fixture.entry(payload)], trail=b"x"),
                 fixture.save([fixture.entry(payload[:-1])]), fixture.save([fixture.entry(b"\x02")]),
                 fixture.save([fixture.entry(payload + b"x")]), fixture.save([fixture.entry(fixture.face(float("nan")))]),
                 fixture.save([fixture.entry(payload, flags=0x840, raw=b"\x03")]),
                 fixture.save([fixture.entry(payload, width=2, raw=packed, size=len(payload) + 1)]),
                 fixture.save([fixture.entry(payload, width=2, raw=packed, size=len(payload) - 1)]),
                 fixture.save([fixture.entry(payload, width=2, raw=packed + b"x", size=len(payload))]),
                 fixture.save([fixture.entry(payload, width=2, raw=packed[:-1], size=len(payload))])]
        for data in cases:
            self.assertEqual(self.authored(data), (errno.EINVAL, b""))

    def test_exact_capacity_io_and_file_bounds(self):
        data = fixture.stock_save([-0.125] * 18)
        expected, _ = oracle.stock_slot(oracle.inspect(data))
        for mode in ("normal", "interrupt", "short-reads"):
            self.assertEqual(self.authored(data, mode, len(expected) + 1), (0, expected))
        for cap in (len(expected), 0):
            self.assertEqual(self.authored(data, capacity=cap), (errno.ENOSPC, b""))
        self.assertEqual(self.authored(data, "io-error"), (errno.EIO, b""))
        self.assertEqual(self.authored(data, "bad-fd"), (errno.EBADF, b""))
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "large.ess"
            with path.open("wb") as disk:
                disk.truncate(oracle.MAX_SAVE + 1)
            self.assertEqual(self.invoke(path), (errno.E2BIG, b""))
        self.assertEqual(self.authored(fixture.save([fixture.entry(b"x", width=4, size=oracle.MAX_NPC + 1)])),
                         (errno.E2BIG, b""))
        self.assertEqual(self.authored(fixture.save([], table_edit=lambda table: table.__setitem__(9, 1000001))),
                         (errno.E2BIG, b""))

    def test_save_changed_mid_read_is_rejected(self):
        # The helper only reads. This test edits its own authored fixture after
        # the initial fstat, before releasing the read. No gameplay data enters here.
        with tempfile.TemporaryDirectory() as temp:
            target = Path(temp) / "authored.ess"
            for resize in (False, True):
                target.write_bytes(fixture.stock_save([0.25] * 18))
                command = [self.exe, target, "512", "synchronize"]
                with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
                    try:
                        self.assertTrue(select.select([proc.stdout], [], [], 8)[0])
                        self.assertEqual(proc.stdout.readline(), b"READING\n")
                        if resize:
                            with target.open("ab") as f:
                                f.write(b"x")
                        else:
                            st = target.stat()
                            os.utime(target, ns=(st.st_atime_ns, st.st_mtime_ns - 10**9))
                        stdout, _ = proc.communicate(b"g", timeout=8)
                        self.assertEqual(proc.returncode, 0)
                        self.assertEqual(stdout, f"{errno.ESTALE}\n".encode("ascii"))
                    finally:
                        if proc.poll() is None:
                            proc.kill()
                            proc.communicate(timeout=8)

    def test_owner_saves_against_independent_ess_oracle(self):
        index = os.environ.get("SKYRIM_TEST_ECE_ESS_LIST")
        if not index:
            self.skipTest("requires explicitly provided owned LE saves")
        paths = [Path(s) for s in Path(index).read_text(encoding="utf-8-sig").splitlines() if s]
        self.assertTrue(paths)
        for path in paths:
            digest = hashlib.sha256(path.read_bytes()).digest()
            expected, _ = oracle.stock_slot(oracle.read_save(path))
            self.assertEqual(self.invoke(path), (0, expected))
            self.assertEqual(hashlib.sha256(path.read_bytes()).digest(), digest)


if __name__ == "__main__":
    unittest.main()
