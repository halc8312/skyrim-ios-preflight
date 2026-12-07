"""Verify identity of one original beast head read from an already-open Classic archive."""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from stage_slider import function_span

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from bsa_fixture import write_bsa

MEMBER = "meshes/actors/character/character assets/femaleheadargonianchargen.tri"
PIN = "9e22530f2ab61dd2f3c177c61b3c9dc17eace5bc8f7dbd6e10cd10d1e6b1b05e"


class ArchiveStreamTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cc = shutil.which(os.getenv("CC", "cc"))
        if not cls.cc:
            raise unittest.SkipTest("C compiler unavailable")

    def build(self, work, stock=None):
        port = ROOT / "ios/runtime-port"
        command = [self.cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", port]
        if os.getenv("SKYRIM_TEST_SANITIZERS") == "1":
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                command += ["-fno-pie", "-no-pie"]
        if stock:
            unit = (stock / "gen/exe_256.c").read_bytes()
            self.assertEqual(hashlib.sha256(unit).hexdigest(),
                             "58f1009729e22c1591c285ed699258dbf242c037148c7af39078a383757f8ccf")
            span = function_span(unit, "A3B950")
            (work / "stock.inc").write_bytes(unit[slice(*span)])
            source = work / "stock.c"
            source.write_text('#include "funcs_exe.h"\n#include "lift_prelude.h"\n#include <stock.inc>\n')
            command += ["-DECE_TEST_OWNED_ARCHIVE_OPEN", "-isystem", stock / "gen", "-isystem", stock / "source/runtime",
                        "-isystem", work, source]
        exe = work / "check"
        subprocess.run([*command, HERE / "test_beast_archive_open.c", port / "bsa_classic.c", port / "mod_plugins.c",
                        "-lz", *([] if sys.platform == "darwin" else ["-lcrypto"]), "-lm", "-o", exe],
                       env={**os.environ, "TMPDIR": str(work)}, check=True, timeout=90)
        return exe

    def probe(self, exe, winner, backing, member, offset, size, digest, method="compressed", mode="fd"):
        result = subprocess.check_output([exe, winner, backing, member, str(offset), str(size), method, digest, mode],
                                         cwd=exe.parent, text=True, timeout=30)
        return result.strip()

    def test_collisions_stale_data_and_wrong_backing(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            exe = self.build(work)
            archive, override = work / "base.bsa", work / "mod.bsa"
            member, other = "meshes/a.tri", "meshes/b.tri"
            data = b"original" * 512
            digest = hashlib.sha256(data).hexdigest()

            def files(path, items, **options):
                write_bsa(path, items, compress=True, **options)
                raw = path.read_bytes()
                record = 36 + 16 + 1 + raw[52]
                return record, struct.unpack_from("<I", raw, record + 12)[0]

            record, offset = files(archive, {member: data, other: data})
            shutil.copyfile(archive, override)
            def check(backing=archive, path=member, at=offset, count=len(data), sha=digest, **kw):
                return self.probe(exe, archive, backing, path, at, count, sha, **kw)
            self.assertEqual(check(), "matched")
            self.assertEqual(check(backing=override), "refused")
            self.assertEqual(self.probe(exe, work / "BASE.BSA", archive, member, offset, len(data), digest), "matched")
            second_name = work / "BASE.BSA"
            if not second_name.exists():
                shutil.copyfile(archive, second_name)
                self.assertEqual(check(), "refused")
                second_name.unlink()
            for args in ({"at": offset+4}, {"count":len(data)-1}, {"path":other},
                         {"method":"stored"}, {"sha":"00"*32}):
                self.assertEqual(check(**args), "refused")
            self.assertEqual(check(mode="mutate"), "refused")
            _, changed_at = files(archive, {member:b"modified"*512, other:data})
            self.assertEqual(check(at=changed_at), "refused")
            _, duplicate_at = files(archive, {member:data, member.upper():data})
            self.assertEqual(check(at=duplicate_at), "refused")
            record, at = files(archive, {member:data, other:data})
            raw = bytearray(archive.read_bytes())
            struct.pack_into("<I", raw, record + 16 + 12, at + 1)
            archive.write_bytes(raw)
            self.assertEqual(check(at=at), "refused")
            _, embedded = files(archive, {member:data}, embed_names=True)
            self.assertEqual(check(at=embedded), "refused")
            write_bsa(archive, {member:data}, compress=False)
            raw = archive.read_bytes()
            record = 36 + 16 + 1 + raw[52]
            unpacked_at = struct.unpack_from("<I", raw, record+12)[0]
            self.assertEqual(check(at=unpacked_at, method="stored"), "matched")

    def test_pinned_open_on_original_argonian_female_entry(self):
        esm, generation = os.getenv("SKYRIM_TEST_SKYRIM_ESM"), os.getenv("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        if not esm or not generation:
            self.skipTest("Fixed original guest and the owner's original Skyrim - Meshes.bsa are required")
        archive = Path(esm).with_name("Skyrim - Meshes.bsa")
        private = ROOT / "private"
        private.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=private) as tmp:
            exe = self.build(Path(tmp), Path(generation))
            # The English LE 1.9.32 file record gives the physical start and
            # stored length. Original Open reads the expanded size from this
            # file rather than trusting a size supplied by the test.
            args = exe, archive, archive, MEMBER, 0x4284D1C1, 0x14C77
            self.assertEqual(self.probe(*args, PIN, mode="open"), "matched")
            self.assertEqual(self.probe(*args, "00"*32, mode="open"), "refused")
            # Same archive and expanded size, different sex's actual entry.
            self.assertEqual(self.probe(exe, archive, archive, MEMBER, 0x426228E3, 0x14930, PIN, mode="open"), "refused")
