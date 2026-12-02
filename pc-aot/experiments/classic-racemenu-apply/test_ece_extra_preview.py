"""Data-only CME pair preview. Authored failures and an optional full audit."""
import hashlib
import io
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from test_mod_ece_profile import CME, COMMON, FACE, MARKERS, RACE, SLIDERS

OK, INVALID, LIMIT, NO_SLIDER, NO_SOURCE, NO_PAIR, AMBIGUOUS, UNSUPPORTED, MALFORMED, MESH = range(10)
SOURCES = [FACE] + [COMMON / name for name in
                    ("baseHeadFemale.tri", "CME_HeadFemale.tri", "ECEHeadFemale.tri", "RANs_HeadFemale.tri",
                     "femalehead.tri")]
FILES = b"files = data/" + FACE.as_posix().encode() + b", " + b",".join(p.name.encode() for p in SOURCES[1:])
PAIR = b"$CME_Test, 92, 200, CME_Left, CME_Right"
INI = FILES + b"\r\n" + PAIR
BASE = (1, 0, 2, -1, 0, 0, 0, 3, 0)
LEFT = (-32768, 0, 0, 1, 0, -2, 0, 0, 32767)
RIGHT = (1, 0, -1, 0, 0, 0, 0, 4, 0)


def tri(names=("other",)):
    b = bytearray(struct.pack("<8s14I", b"FRTRI003", 3, 1, 0, 0, 0, 3, 1, len(names), *([0]*6)))
    b += struct.pack("<9f3I6f3I", *BASE, 0, 1, 2, 0, 0, 0, 1, 1, 1, 0, 1, 2)
    for name in names:
        b += struct.pack("<I", len(name) + 1) + name.encode() + b"\0"
        b += struct.pack("<f9h", 0.125, *(LEFT if name.lower().endswith("left") else RIGHT))
    return bytes(b)


def replace(blob, at, bits):
    return blob[:at] + struct.pack("<I", bits) + blob[at + 4:]


def read_owned(root, path):
    for part in path.parts:
        root, = [p for p in root.iterdir() if p.name.lower() == part.lower()]
        if root.is_symlink():
            raise ValueError("Linked source")
    return root.read_bytes()


def records(blob):
    h = struct.unpack_from("<8s14I", blob)
    off = 64 + h[1]*12 + h[2]*24 + h[6]*8
    for idx in range(h[8]):
        n, = struct.unpack_from("<I", blob, off)
        key = blob[off+4:off+4+n-1].decode("ascii").lower()
        scale, = struct.unpack_from("<f", blob, off+4+n)
        yield key, idx, scale, off + 8 + n
        off += 8 + n + 6*h[1]
    if off != len(blob):
        raise ValueError("Expected complete ordinary table")


class ExtraPreviewTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("Requires a C11 compiler")
        private = ROOT / "private"
        if private.resolve() != private:
            raise ValueError("The native fixture must stay under private/")
        private.mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=private, prefix="ece-extra-")
        cls.addClassCleanup(temp.cleanup)
        cls.binary = Path(temp.name) / ("extra.exe" if os.name == "nt" else "extra")
        flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-ffp-contract=off"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        subprocess.run([cc, *flags, HERE / "ece_extra_preview.c", HERE / "test_ece_extra_preview.c",
                        "-lm", "-o", cls.binary], cwd=temp.name, env={**os.environ, "TMPDIR": temp.name},
                       check=True, timeout=60)

    def preview(self, ini=INI, *, overrides=None, requests=((92, -0.625),)):
        inputs = [tri()] * 6
        inputs[2] = tri(("CME_RIGHT", "CME_left"))
        for i, blob in (overrides or {}).items():
            inputs[i] = blob
        data = b"".join(struct.pack("<I", len(b)) + b for b in [ini, *inputs])
        run = subprocess.run([self.binary, *(str(x) for pair in requests for x in pair)], input=data,
                             cwd=self.binary.parent, capture_output=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stderr.decode(errors="replace"))
        stream, results = io.BytesIO(run.stdout), []
        for _ in requests:
            status = int(stream.readline())
            if status:
                results.append(status)
                continue
            header = stream.readline().decode("ascii").split()
            n, moved, left, right = map(int, header[:4])
            xyz = struct.unpack(f"<{3*n}d", stream.read(n*24))
            results.append((n, moved, left, right, header[4:], xyz))
        self.assertFalse(stream.read(1))
        return results

    def test_signed_dense_data_and_zero(self):
        requests = [(92, v) for v in (-1, -0.625, 0, 0.001, 0.5, 1)]
        for (_, value), result in zip(requests, self.preview(requests=requests)):
            expected = tuple(x + delta*0.125*abs(value)
                             for x, delta in zip(BASE, LEFT if value < 0 else RIGHT))
            self.assertEqual(result, (3, 3 if value < 0 else 2 if value > 0 else 0, 1, 0,
                                      ["$CME_Test", "CME_Left", "CME_Right"], expected))

    def test_settings_and_values_fail_closed(self):
        for ini, status in [(b"", NO_SOURCE), (PAIR, NO_SOURCE), (FILES, NO_SLIDER),
                            (INI + b"\n" + FILES, AMBIGUOUS), (INI + b"\n" + PAIR, AMBIGUOUS),
                            (INI.replace(b"200,", b"100,"), UNSUPPORTED), (INI+b",1.0", UNSUPPORTED),
                            (INI.replace(b"CME_Right", b"CME_LEFT"), AMBIGUOUS),
                            (INI.replace(b"CME_Left", b"NoseUp"), UNSUPPORTED),
                            (INI.replace(b"CME_HeadFemale.tri", b"../CME_HeadFemale.tri"), UNSUPPORTED),
                            (INI.replace(b",femalehead.tri", b""), NO_SOURCE), (INI+b"\0", MALFORMED),
                            (INI+b"x"*1024, LIMIT), (b" "*65537, LIMIT)]:
            with self.subTest(expected=status):
                self.assertEqual(self.preview(ini), [status])
        invalid = [(92, "nan"), (92, "inf"), (92, -1.001), (13, 0), (65536, 0), (93, 0)]
        self.assertEqual(self.preview(requests=invalid), [INVALID]*5 + [NO_SLIDER])

    def test_every_source_both_names_and_same_mesh_required(self):
        both = tri(("CME_Left", "CME_Right"))
        cases = [({idx: b""}, NO_SOURCE) for idx in range(6)]
        cases += [({2: tri(("CME_Left",))}, NO_PAIR), ({2: both[:-1]}, MALFORMED), ({5: tri()+b"!"}, MALFORMED),
                  ({5: tri(("CME_LEFT",))}, AMBIGUOUS), ({2: tri(("CME_Left", "CME_RIGHT", "cme_left"))}, AMBIGUOUS),
                  ({2: tri(), 3: both}, UNSUPPORTED), ({2: replace(both, 64, 0)}, MESH),
                  ({5: replace(tri(), 100, 1)}, MESH), ({4: replace(tri(), 100, 3)}, MALFORMED),
                  ({0: replace(tri(), 8, 1025)}, LIMIT), ({5: replace(tri(), 36, 257)}, LIMIT),
                  ({4: replace(tri(), 40, 1)}, UNSUPPORTED), ({2: replace(both, 148, 0xffffffff)}, MALFORMED),
                  ({2: replace(both, 161, 0x7f800000)}, MALFORMED), ({2: replace(both, 161, 0)}, MALFORMED),
                  ({2: replace(both, 161, 0x7f7fffff)}, MALFORMED)]
        for index, (inputs, status) in enumerate(cases):
            with self.subTest(case=index):
                self.assertEqual(self.preview(overrides=inputs), [status])

    def test_owned_cme_head_pairs(self):
        source = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not source:
            self.skipTest("Set SKYRIM_TEST_ECE_DEFAULT_DATA to the owned ECE 1.59 default package")
        root = Path(source)
        files = {path: read_owned(root, path) for path in (RACE, SLIDERS, *SOURCES)}
        for path, b in files.items():
            self.assertEqual((len(b), hashlib.sha256(b).hexdigest()), MARKERS[path])
        library = read_owned(root, Path("SKSE/Plugins/CharacterMakingExtender_plugin.dll"))
        self.assertEqual(hashlib.sha256(library).hexdigest(),
                         "27522cfe66f2e404c505cd43c79aa618e27ef73221a8e38e17243244f4d038a2")
        legacy_scale_ids = struct.unpack_from("<18I", library, 0x4FBB8)
        # Each side must occur exactly once among all six configured sources.
        all_names = {}
        for j, path in enumerate(SOURCES):
            for key, idx, scale, offset in records(files[path]):
                all_names.setdefault(key, []).append((j, idx, scale, offset))
        definitions = {}
        for row in files[SLIDERS].decode("ascii").splitlines():
            fields = [v.strip() for v in row.split(",")]
            if len(fields) != 5 or fields[2] != "200" or not fields[0].startswith("$CME_"):
                continue
            pair = [all_names.get(v.lower(), []) for v in fields[3:]]
            if not all(v.startswith("CME_") for v in fields[3:]) or not all(len(x) == 1 and x[0][0] == 2 for x in pair):
                continue
            key = int(fields[1])
            self.assertNotIn(key, legacy_scale_ids)
            self.assertNotIn(key, definitions)
            definitions[key] = [fields[0], *fields[3:]], pair[0][0], pair[1][0]
        self.assertEqual(len(definitions), 29)
        self.assertEqual(definitions[92][0], ["$CME_NoseHoleSlope", "CME_NoseUpward", "CME_NoseDownward"])
        self.assertEqual((definitions[92][1][1], definitions[92][2][1]), (32, 33))
        # Use the released preset text independently. No stock conversion
        # is applied to these IDs. The extra preview itself accepts a value.
        requests = []
        presets = {
            "Nordpreset1.slot": "c8f2b6d6ed0c88a2ec1446e78d735344f86efac4dab05690090496dc0ceddeba",
            "ygNordpreset1.slot": "466b7f3c6ce8359c429a25c3746da62149324c737ccf5b655a647375f826f06c",
            "ygNordpreset2.slot": "088b34ee783fbebe2b7eb4052a89a017335647c843f13bf60b177220f51b3d96",
        }
        for name, digest in presets.items():
            b = read_owned(root, CME / "Presets" / name)
            self.assertEqual(hashlib.sha256(b).hexdigest(), digest)
            for key in definitions:
                rows = re.findall(rb"^" + str(key).encode() + rb",\s*([^\s]+)\s*$", b, re.M)
                self.assertLessEqual(len(rows), 1)
                if rows and float(rows[0]):
                    requests.append((key, float(rows[0])))
        self.assertEqual(len(requests), 23)
        self.assertIn((92, -0.0666667), requests)
        requests.extend((key, v) for key in definitions for v in (-0.625, 0.375))
        xyz = struct.unpack_from("<2988f", files[FACE], 64)
        inputs = dict(enumerate(files[p] for p in SOURCES))
        results = self.preview(files[SLIDERS], overrides=inputs, requests=requests)
        for (key, value), result in zip(requests, results):
            with self.subTest(key=key, value=value):
                self.assertIsInstance(result, tuple)
                label, left, right = definitions[key]
                idx, _, scale, off = left if value < 0 else right
                delta = struct.unpack_from("<2988h", inputs[idx], off)
                expected = tuple(x + (abs(value)*scale)*v for x, v in zip(xyz, delta))
                moved = sum(expected[i:i+3] != xyz[i:i+3] for i in range(0, len(xyz), 3))
                self.assertEqual(result[:5], (996, moved, left[1], right[1], label))
                self.assertGreater(moved, 0)
                if key == 92:
                    self.assertEqual(moved, 54 if value < 0 else 72)
                self.assertTrue(expected == result[5])  # Avoid printing private coordinates on failure.


if __name__ == "__main__":
    unittest.main()
