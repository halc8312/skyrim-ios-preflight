"""Offline ECE ID 13 and Classic FaceMorphs option 0. No live routing."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from test_ece_nose_vertices import ASSETS, PARTS, ROOT, HERE, PORT, fixture_sources, validate_generation
from test_mod_ece_profile import MARKERS, SLIDERS
from test_mod_archive import ECE_BUNDLED, ECE_PRESETS

C = HERE / "test_ece_nose_length.c"
PACKED = ((84, 192), (0, 0), (0, 0), (2, 26), (22, 74), (27, 75))


def owned(data, path):
    for component in path.parts:
        data, = [p for p in data.iterdir() if p.name.lower() == component.lower()]
        if data.is_symlink():
            raise ValueError("Linked input")
    return data.read_bytes()


class LengthTests(unittest.TestCase):
    def data(self):
        path = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not path:
            self.skipTest("Set SKYRIM_TEST_ECE_DEFAULT_DATA to the owned ECE 1.59 default package")
        return Path(path)

    def build(self, *additional, stock=None):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            self.skipTest("Requires a native C compiler")
        private = ROOT / "private"
        if private.resolve() != private:
            raise ValueError("Generated sources must stay in private/")
        private.mkdir(exist_ok=True)
        tmp = tempfile.TemporaryDirectory(dir=private, prefix="ece-length-")
        self.addCleanup(tmp.cleanup)
        out = Path(tmp.name)
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-ffp-contract=off",
                 "-I", HERE, "-I", PORT, *additional]
        if stock is not None:
            (out / "stock.inc").write_bytes(fixture_sources(stock / "gen"))
            (out / "stock.c").write_text('#include <stock.inc>\n', encoding="ascii")
            (out / "save.c").write_text('#define ECE_LENGTH_TRANSFER\n#include "test_ece_nose_length.c"\n',
                                       encoding="ascii")
            flags += ["-isystem", out, "-isystem", stock / "gen", "-isystem", stock / "source/runtime",
                      out / "stock.c", out / "save.c", PORT / "mod_ece_slot.c"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        exe = out / ("length.exe" if os.name == "nt" else "length")
        subprocess.run([cc, *flags, C, HERE / "ece_nose_preview.c", "-lm", "-o", exe], check=True,
                       cwd=out, timeout=90, env={**os.environ, "TMPDIR": tmp.name})
        return exe

    def test_authored_asymmetric_records(self):
        exe = self.build("-DECE_LENGTH_PORTABLE")
        subprocess.run([exe], cwd=exe.parent, check=True, timeout=10)

    def test_owned_length_setting(self):
        data = self.data()
        ini = owned(data, SLIDERS)
        self.assertEqual((len(ini), hashlib.sha256(ini).hexdigest()), MARKERS[SLIDERS])
        length, = [line.split(b",") for line in ini.splitlines() if line.startswith(b"$CME_NoseLength,")]
        self.assertEqual(tuple(v.strip() for v in length[1:]), (b"13", b"200", b"NoseShort", b"NoseLong"))
        for name in ECE_BUNDLED:
            slot = owned(data, ECE_PRESETS / name)
            value, = re.findall(rb"^13,\s*([^\s]+)\s*$", slot, flags=re.M)
            self.assertEqual(float(value), 0)
        # Membership in the same legacy normalization table as ID 12.
        # tests/test_mod_ece_slot.py checks the loader body against this pin.
        dll = owned(data, Path("SKSE/Plugins/CharacterMakingExtender_plugin.dll"))
        self.assertEqual(hashlib.sha256(dll).hexdigest(),
                         "27522cfe66f2e404c505cd43c79aa618e27ef73221a8e38e17243244f4d038a2")
        self.assertIn(13, struct.unpack_from("<18I", dll, 0x4FBB8))
        self.assertEqual(struct.unpack_from("<d", dll, 0x51E80), (1.5,))

    def part(self, data, spec, has_morph):
        name, size, pin, (n, count, _, _) = spec
        blob = owned(data, ASSETS / name)
        self.assertEqual((len(blob), hashlib.sha256(blob).hexdigest()), (size, pin))
        header = struct.unpack_from("<8s14I", blob)
        self.assertEqual((header[0], header[1], header[8]), (b"FRTRI003", n, count))
        offset = 64 + n * 12 + header[2] * 24 + header[6] * 8
        stdin = bytearray()
        found = []
        for i in range(count):
            length, = struct.unpack_from("<I", blob, offset)
            offset += 4
            self.assertTrue(1 < length <= 256 and offset + length + 4 + 6 * n <= size)
            key = blob[offset:offset + length]
            self.assertTrue(key.endswith(b"\0") and key.count(b"\0") == 1)
            tag = {b"noseshort\0": 1, b"noselong\0": 2}.get(key.lower(), 0)
            offset += length
            stdin.append(tag)
            if tag:
                found.append((i, tag))
                stdin.extend(blob[offset:offset + 4 + 6 * n])
            offset += 4 + 6 * n
        self.assertEqual(found, [(14, 1), (15, 2)] if has_morph else [])
        self.assertEqual(offset, size)
        return bytes(stdin) + blob[64:64 + 12 * n]

    def test_stock_length_roundtrip(self):
        path = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        if not path:
            self.skipTest("Set SKYRIM_TEST_OWNED_CLASSIC_LIFT and SKYRIM_TEST_ECE_DEFAULT_DATA")
        data = self.data()
        root = Path(path).resolve()
        state = json.loads((root / "generation.json").read_text(encoding="utf-8"))
        validate_generation(state)
        self.assertEqual(state["mode"], "original-guest-bodies")
        self.assertTrue(state["generation_finished"] and state["inputs_unchanged"])
        self.assertFalse(state["fixed_native_replacements"])
        candidate = Path(state["candidate"]).read_bytes()
        self.assertEqual(hashlib.sha256(candidate).hexdigest(), state["candidate_sha256"])
        self.assertEqual(struct.unpack_from("<3I", candidate, 0xE573A8), (2, 0x10A53EC, 0x10A53E0))
        self.assertEqual(candidate[0xCA3BE0:0xCA3BF6], b"NoseLong\0\0\0\0NoseShort\0")
        exe = self.build(stock=root)
        for i, spec in PARTS.items():
            n, count = spec[3][:2]
            short, long = PACKED[i - 1]
            stream = self.part(data, spec, bool(short))
            for compressed in (True, False):
                with self.subTest(part=spec[0], compressed=compressed):
                    result = subprocess.run([exe, str(n), str(count), str(int(compressed))],
                                            input=stream, capture_output=True, timeout=30, cwd=exe.parent)
                    self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))
                    kept = tuple(map(int, result.stdout.split()))
                    self.assertEqual(kept, (short, long) if compressed or not short else (n, n))


if __name__ == "__main__":
    unittest.main()
