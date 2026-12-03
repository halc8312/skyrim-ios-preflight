"""Read-only ECE 1.59 vertex and metadata checks. No game or DLL execution.

Set SKYRIM_TEST_ECE_DEFAULT_DATA to the owned default package for the
source-format evidence, ten preset checks and GNU objdump comparison.
SKYRIM_TEST_ECE_SLOT_FIXTURES is optional for the prior nose-only controls.
"""
# SPDX-License-Identifier: GPL-3.0-only
from decimal import Decimal
from hashlib import sha256
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "tests"))
from test_mod_archive import ECE_BUNDLED, ECE_PRESETS
from test_mod_ece_profile import MARKERS, SLIDERS
from test_mod_ece_slot import HEADER, V2, action_body, instructions, pushed_pool_names

V = HEADER + V2
META = b"800, 0\n-800, 996\n"
BAD, UNSUPPORTED, LARGE = (1,), (2,), (3,)


def member(root, path):
    for component in path.parts:
        root, = [p for p in root.iterdir() if p.name.lower() == component.lower()]
        if root.is_symlink():
            raise ValueError("Expected regular inputs")
    return root


def expected(model=0, picker=0, color=0, edits=()):
    h = 14695981039346656037
    for row in sorted(edits):
        for byte in struct.pack("<Hbbb", *row):
            h = (h ^ byte) * 1099511628211 % (1 << 64)
    return 0, model, picker, color, len(edits), sum(any(row[1:]) for row in edits), h


class VertexSlotTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("Requires a host C compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / ("vertices.exe" if os.name == "nt" else "vertices")
        flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O2"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        subprocess.run([cc, *flags, HERE / "ece_slot_vertices.c", HERE / "test_ece_slot_vertices.c",
                        "-o", cls.exe], cwd=tmp.name, check=True, timeout=60)

    def decode(self, data):
        return tuple(map(int, subprocess.check_output([self.exe], input=data, cwd=self.exe.parent,
                                                      timeout=10).split()))

    def data(self):
        folder = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not folder:
            self.skipTest("Requires the owned ECE 1.59 default package")
        return Path(folder)

    def test_picker_color_zero_offset_and_extremes_are_distinct(self):
        self.assertEqual(self.decode(HEADER + b"19, 0\n92, -0.1234567"), expected())
        self.assertEqual(self.decode(V + META), expected(996))
        self.assertEqual(self.decode(V + b"-19,4294967295.000000\n19,4"), expected(color=0xffffffff))
        body = (f"-10887,{0xfe007f}\n-10000,{0x7f7f7f}\n-10001,0.000000\n".encode()
                + b" -0800, 996 \n+00800 , 887.000000")
        self.assertEqual(self.decode(b"\xef\xbb\xbf" + (V + body).replace(b"\n", b"\r\n")),
                         expected(996, 887, edits=[(887, 127, -127, 0), (0, 0, 0, 0), (1, -127, -127, -127)]))

    def test_full_male_id_range(self):
        rows = b"".join(f"-{10000+i}, {0x808182}\n".encode() for i in reversed(range(898)))
        self.assertEqual(self.decode(V + rows + b"-800, 898\n800,897"),
                         expected(898, 897, edits=[(i, 1, 2, 3) for i in range(898)]))

    def test_invalid_or_ambiguous_input_preserves_output(self):
        malformed = (b"", HEADER, b"12,1", V + b"800,2", V + b"-800,996", V + b"-10000,0",
                     V + b"800,888\n-800,996", V + b"800,898\n-800,898", V + b"800,0.1\n-800,898",
                     V + b"-19,42", V + b"19,0\n-19,0", V + b"19,0.5\n-19,2",
                     V + b"19,0\n-19,4294967296", V + b"19,0\n-19,1\n-019,2",
                     V + b"-800,0\n800,1", V + b"12,1\n+012,2", V + V2 + META,
                     V + HEADER + META, HEADER + b"12,0\n" + V2 + META, V + b"#" + b"x"*1024)
        for i, source in enumerate(malformed):
            with self.subTest(case=i):
                self.assertEqual(self.decode(source), BAD)
        for row in (b"-10888,0", b"-10898,0", b"-10996,0", b"-10000,0\n-010000,1", b"-800,996",
                    b"800,0", b"-10000,1.001", b"-10000,-1", b"-10000,16777216", b"-10000,255",
                    b"-10000,65280", b"-10000,16711680", b"-2147483648,0", b"-4294967296,0",
                    b"-0,1", b"1,", b"1,1\x00", b"1,1,1", b"1,NaN", b"1,inf", b"1,1e5",
                    b"1,.", b"-10000,0.0000000", b"1," + b"0"*65):
            with self.subTest(row=row):
                self.assertEqual(self.decode(V + META + row), BAD)
        self.assertEqual(self.decode(b"x" * (1024 * 1024 + 1)), LARGE)

    def test_unknowns_are_not_interpreted(self):
        for source in (HEADER + META, HEADER + b"# version: 3.0\n" + META,
                       V + b"-800,900\n800,0", V + b"10000,0", V + META + b"-20,3",
                       V + b"12,0\n-12,42", V + b"-9999,-1.5"):
            self.assertEqual(self.decode(source), UNSUPPORTED)

    def test_owned_controls(self):
        root = os.environ.get("SKYRIM_TEST_ECE_SLOT_FIXTURES")
        if not root:
            self.skipTest("Requires the owned author-baseline and nose-fixture controls")
        for folder, pin in (
                ("author-baseline", "c8f2b6d6ed0c88a2ec1446e78d735344f86efac4dab05690090496dc0ceddeba"),
                ("nose-fixture", "b6354e307a45d3bcad2b24ca004fdb51292746021b2aa603e4b38f3b0f3a6d2c")):
            b = member(Path(root), Path(folder) / "_1_commonTriRaces.slot").read_bytes()
            self.assertEqual(sha256(b).hexdigest(), pin)
            self.assertEqual(self.decode(b), expected())

    def test_owned_presets(self):
        root = self.data()
        files = [member(root, ECE_PRESETS / name).read_bytes() for name in ECE_BUNDLED]
        self.assertEqual(sha256(b"".join(sha256(b).digest() for b in files)).hexdigest(),
                         "1d7bda1a728b8e88c260b7eca150bdf2d29ccac827390254227c8b60d1b0d6d6")
        for name, data in zip(ECE_BUNDLED, files):
            rows = dict((int(k), Decimal(v)) for line in data.decode("utf-8-sig").splitlines()
                        if line.strip() and not line.startswith("#") for k, v in [line.split(",")])
            edits = [(-k - 10000, *(ch - 127 for ch in int(v).to_bytes(3, "big")))
                     for k, v in rows.items() if k <= -10000]
            parsed = self.decode(data)
            self.assertEqual(parsed, expected(int(rows.get(-800, 0)), int(rows.get(800, 0)),
                                              int(rows.get(-19, 0)), edits), name)
            if name == "ygNordpreset2.slot":
                self.assertEqual((parsed[1], parsed[4], parsed[5]), (898, 147, 147))
                self.assertEqual(tuple(sum(bool(r[i]) for r in edits) for i in (1, 2, 3)), (131, 9, 20))
            elif name == "ygNordpreset1.slot":
                self.assertEqual((parsed[1], bool(parsed[3]), parsed[4]), (996, True, 0))
            else:
                self.assertEqual(parsed, expected())

    def test_owned_model_id_sets(self):
        root = self.data()
        ini = member(root, SLIDERS).read_bytes()
        self.assertEqual((len(ini), sha256(ini).hexdigest()), MARKERS[SLIDERS])
        self.assertIn(b"-CheekColor, 19", ini.splitlines())
        row, = [r for r in ini.splitlines() if r.startswith(b"$CME_Vertex,")]
        self.assertEqual([s.strip() for s in row.split(b",")[1:]],
                         [b"800", b"218", b"commonTriRaces\\commonTri_vertexList.txt"])
        config = member(root, SLIDERS.parent / "commonTri_vertexList.txt").read_bytes()
        self.assertEqual(sha256(config).hexdigest(), "14af0a0a99dc1f447307201c86de043ba7bcad3fdd7f7b27ede29cf75389ce37")
        for section, n, editable in ((b"[MainModel]", 996, 888), (b"[MainModel_M]", 898, 898)):
            lines = config.split(section)[1].split(b"\n[", 1)[0].splitlines()
            self.assertIn(f"VertexNum = {n}".encode(), lines)
            ids = [int(line.split(b",", 1)[0]) for line in lines if line[:1].isdigit()]
            self.assertEqual(sorted(ids), list(range(editable)))
            self.assertNotEqual(ids, sorted(ids))  # Picker position differs from mesh ID.

    def test_owned_menu_export_and_import(self):
        gfx = member(self.data(), Path("Interface/exported/racesex_menu.gfx")).read_bytes()
        self.assertEqual(sha256(gfx).hexdigest(), "d53811b1c2c5a5b12a10742eb473867e2333113e8cd52e7434a8ddeca74d226d")
        code = zlib.decompress(gfx[8:])
        pool = action_body(code, 0x73ec0, 0x88)[2:-1].split(b"\0")
        # ExCharGenMakeInfoArray writes the selector, model size, sparse
        # ID/position pairs and type-10 extendColor separately. Load compares
        # model size before unwrapping the sparse IDs.
        for at, key in ((0x7f439, "position"), (0x7f494, "vertexNum"), (0x7f4ca, "editVertList"),
                        (0x7f505, "uniqueID"), (0x7f523, "position"), (0x7f63d, "extendColor"),
                        (0x7b9dc, "extendColor"), (0x7bad4, "vertexNum"), (0x7bbfc, "editVertList"),
                        (0x7d684, "position"), (0x7d68b, "vertexID"), (0x7d6d7, "prevX"),
                        (0x7d733, "prevY"), (0x7d78f, "prevZ"),
                        (0x7ccf8, "redMultiplier"), (0x7cd09, "greenMultiplier"),
                        (0x7cd1a, "blueMultiplier"), (0x7cd2b, "alphaMultiplier")):
            self.assertIn(key.encode(), pushed_pool_names(action_body(code, at, 0x96), pool))
        for at, value in ((0x7f3c3, 18), (0x7f3ed, 800), (0x7f4f8, -10000), (0x7f5b7, 10),
                          (0x7bb8d, -10000), (0x7bbb8, 10000),
                          (0x7f172, 127), (0x7f1a9, -127), (0x7f1db, 127), (0x7f212, -127),
                          (0x7f244, 127), (0x7f27b, -127), (0x7f2ca, 16), (0x7f2eb, 8)):
            self.assertEqual(action_body(code, at, 0x96)[:5], b"\x07" + struct.pack("<i", value))
        for at in (0x7f471, 0x7f50c, 0x7f61a, 0x7baff, 0x7bbc1):
            self.assertEqual(code[at], 0x0b)  # Subtract.
        self.assertEqual(code[0x7bb10], 0x49)  # Equals2.
        for at in (0x7f2d2, 0x7f2f3):
            self.assertEqual(code[at], 0x63)  # BitLShift.

    def test_owned_dll_decodes_signed_hundredths(self):
        root = self.data()
        dump = shutil.which("objdump")
        if not dump:
            self.skipTest("Requires GNU objdump")
        dll = member(root, Path("SKSE/Plugins/CharacterMakingExtender_plugin.dll"))
        b = dll.read_bytes()
        self.assertEqual(sha256(b).hexdigest(), "27522cfe66f2e404c505cd43c79aa618e27ef73221a8e38e17243244f4d038a2")
        self.assertEqual(b[0x50430:0x50438], b"%d, %f\n\0")
        self.assertEqual(struct.unpack_from("<d", b, 0x51e48), (100.0,))
        d = instructions(dump, dll, 0x10007677, 0x10007790)
        for at, expected_op in {
                0x10007677: "cmp esi,0xffffd8f0", 0x1000767d: "jg 0x10007790",
                0x1000768f: "mov ecx,0xffffd8f0", 0x10007694: "sub ecx,esi",
                0x100076c4: "call 0x10002ff0", 0x100076cd: "jl 0x10007c50", 0x100076da: "jae 0x10007c50",
                0x100076ed: "sar ecx,0x10", 0x100076f6: "sar edx,0x8",
                0x100076f9: "sub ecx,0x7f", 0x1000770f: "sub edx,0x7f", 0x10007712: "sub eax,0x7f",
                0x10007729: "fld qword ptr ds:0x10052c48", 0x10007735: "fdiv st(3),st",
                0x10007746: "fdiv st,st(2)", 0x10007756: "fdivrp st(1),st",
                0x10007775: "fstp qword ptr [eax]", 0x1000777e: "fstp qword ptr [eax+0x8]",
                0x10007788: "fstp qword ptr [eax+0x10]"}.items():
            self.assertEqual(d[at], expected_op)


if __name__ == "__main__":
    unittest.main()
