"""ECE 1.59 vertex and metadata checks on private copies. No game or DLL execution.

Set SKYRIM_TEST_ECE_DEFAULT_DATA to the owned default package for the
source-format evidence, ten preset checks and GNU objdump comparison.
SKYRIM_TEST_ECE_SLOT_FIXTURES is optional for the prior nose-only controls.
SKYRIM_TEST_ECE_ARCHIVE enables the optional ygNord geometry comparison.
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
from test_mod_ece_profile import FACE, MARKERS, RACE, SLIDERS
from test_mod_ece_slot import HEADER, V2, action_body, instructions, pushed_pool_names

V = HEADER + V2
META = b"800, 0\n-800, 996\n"
BAD, UNSUPPORTED, LARGE = (1,), (2,), (3,)
VERTEX_MAP_PIN = "14af0a0a99dc1f447307201c86de043ba7bcad3fdd7f7b27ede29cf75389ce37"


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

    def edit(self, data, model, vertex, x, y, z):
        command = [self.exe, "--edit", *map(str, (model, vertex, x, y, z))]
        status, _, output = subprocess.check_output(command, input=data, cwd=self.exe.parent,
                                                    timeout=10).partition(b"\n")
        return int(status), output

    def test_vertex_edit_preserves_other_rows_and_round_trips(self):
        begin = b"\xef\xbb\xbf" + (V + META + b"12, -0.25\n-19,16777215\n19,0\n").replace(b"\n", b"\r\n")
        source = begin + b" -010000 ,  +8355711.000000  \r\n# keep comment"
        status, output = self.edit(source, 996, 0, 127, -127, 0)
        self.assertEqual(status, 0)
        self.assertEqual(output, begin + b" -010000 ,  16646271  \r\n# keep comment")
        self.assertEqual(self.decode(output), expected(996, color=16777215, edits=[(0, 127, -127, 0)]))
        self.assertEqual(self.edit(source, 996, 0, 0, 0, 0), (0, source))
        status, added = self.edit(output, 996, 887, 0, 1, 0)
        self.assertEqual((status, added), (0, output + b"\r\n-10887, 8355967\r\n"))
        self.assertEqual(self.decode(added), expected(996, color=16777215,
                                                     edits=[(0, 127, -127, 0), (887, 0, 1, 0)]))

    def test_vertex_edit_requires_matching_model_and_bounded_offset(self):
        source = V + META
        for model, vertex, delta, status in ((898, 0, 1, 4), (996, 888, 1, 1), (997, 0, 1, 2),
                                             (996, 0, 128, 1), (996, 0, -128, 1)):
            with self.subTest(model=model, vertex=vertex, delta=delta):
                self.assertEqual(self.edit(source, model, vertex, delta, 0, 0), (status, b""))
        self.assertEqual(self.edit(HEADER + b"12,0", 996, 0, 1, 0, 0), (2, b""))
        self.assertEqual(self.edit(source + b"-10000,NaN", 996, 0, 1, 0, 0), (1, b""))
        self.assertEqual(self.edit(source, 996, 0, 0, 0, 0), (0, source))

    def test_first_vertex_edit_initializes_metadata_in_v2_copy(self):
        source = V + b"12, 0\n"
        self.assertEqual(self.edit(source, 996, 0, 0, 0, 0), (0, source))
        status, added = self.edit(source, 996, 0, 1, 0, 0)
        self.assertEqual((status, added), (0, source + META + b"-10000, 8421247\n"))
        self.assertEqual(self.decode(added), expected(996, edits=[(0, 1, 0, 0)]))

    def test_batch_copy_replaces_existing_rows_in_source_order_then_appends(self):
        raw = lambda rows: [str(element) for row in rows for element in row]
        source = V + META + b"-10004, 0\n# keep\n-10001, 16646271\n12, 0.25"
        rows = [(887, 0, 1, 0), (1, 0, 0, 0), (4, 127, -127, 0), (10, 1, 0, 0)]
        result = subprocess.check_output([self.exe, "--edit-batch", *raw(rows)], input=source,
                                         cwd=self.exe.parent, timeout=10)
        self.assertEqual(result, b"0\n" + V + META + b"-10004, 16646271\n# keep\n-10001, 8355711\n12, 0.25\n"
                         b"-10010, 8421247\n-10887, 8355967\n")
        self.assertEqual(self.decode(result[2:]), expected(996, edits=rows))
        for invalid in ((888, 1, 0, 0), (17, -128, 0, 0)):
            self.assertEqual(subprocess.check_output([self.exe, "--edit-batch", *raw(rows + [invalid])],
                                                    input=source, cwd=self.exe.parent, timeout=10), b"1\n")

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

    def female_projection(self, before, slot, edits=()):
        after = bytearray(before)
        for i, delta in edits:
            for axis, hundredths in enumerate(delta):
                at = 12*i + 4*axis
                if hundredths:
                    old, = struct.unpack_from("<f", before, at)
                    new = Decimal.from_float(old) + Decimal(hundredths) / 100
                    struct.pack_into("<f", after, at, float(new))
        self.assertTrue(after[12*888:] == before[12*888:])
        out = subprocess.check_output([self.exe, "--female-projection"], input=before + after + slot,
                                      cwd=self.exe.parent, timeout=10)
        return tuple(map(int, out.split()))

    def test_female_model_boundaries_and_mismatched_slots(self):
        # An authored private buffer with a signed zero on every vertex.
        before = struct.pack("<3f", 1.25, -0.0, -1.75) * 996
        edits = ((0, (127, 0, -127)), (887, (0, 1, 0)))
        rows = b"-10000,16678656\n-10887,8355967\n"  # FE7F00 and 7F807F
        self.assertEqual(self.female_projection(before, V + META + rows, edits), (0, 2))
        self.assertEqual(self.female_projection(before, V + META), (0, 0))
        for slot, status in ((V+b"-800,898\n800,0\n"+rows, 4), (V+b"12,0\n", 4),
                             (V+META+b"-10888,1\n", 1), (V+META+b"-10897,1\n", 1)):
            with self.subTest(slot=slot):
                self.assertEqual(self.female_projection(before, slot), (status, 65535))
        damaged = bytearray(before)
        struct.pack_into("<f", damaged, len(before)-4, float("nan"))
        self.assertEqual(self.female_projection(damaged, V + META), (1, 65535))

    def test_owned_female_head_and_picker_with_authored_offsets(self):
        root = self.data()
        tri = member(root, FACE).read_bytes()
        self.assertEqual((len(tri), sha256(tri).hexdigest()), MARKERS[FACE])
        config = member(root, SLIDERS.parent / "commonTri_vertexList.txt").read_bytes()
        self.assertEqual(sha256(config).hexdigest(), VERTEX_MAP_PIN)
        rows = config.split(b"[MainModel]")[1].split(b"\n[", 1)[0].splitlines()
        name, = [row.split(b"=", 1)[1].strip() for row in rows if row.startswith(b"Name =")]
        self.assertEqual(name.replace(b"\\", b"/").lower(), ("Data/"+FACE.as_posix()).encode().lower())
        self.assertIn(b"VertexNum = 996", rows)
        ids = [int(row.split(b",", 1)[0]) for row in rows if row[:1].isdigit()]
        self.assertEqual(sorted(ids), list(range(888)))
        picker = ids.index(887)
        self.assertNotIn(picker, (0, 887))
        self.assertEqual(struct.unpack_from("<8sI", tri), (b"FRTRI003", 996))
        before = tri[64:64+12*996]
        # Offset keys refer to actual model IDs. The independent picker
        # index deliberately names a different vertex number.
        edits = ((0, (0, -7, 12)), (887, (11, 0, -25)))
        slot = V + f"800,{picker}\n-800,996\n".encode()
        for index, delta in edits:
            packed = int.from_bytes(bytes(x + 127 for x in delta), "big")
            slot += f"-{10000+index},{packed}\n".encode()
        self.assertEqual(self.female_projection(before, slot, edits), (0, 2))

    def test_invalid_or_ambiguous_input_preserves_output(self):
        for color in (0, 0x123456, 0xffeeddcc):
            source = V + META + f"46,2\n-46,{color}.000000\n".encode()
            self.assertEqual(self.decode(source), expected(996))
        for extra in (b"-46,1", b"46,2\n-46,1\n-46,2", b"46,2\n-46,0.5", b"46,2\n-46,4294967296"):
            self.assertEqual(self.decode(V + META + extra), BAD)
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
                vertex = edits[0][0]
                status, output = self.edit(data, 898, vertex, 0, 0, 0)
                self.assertEqual(status, 0)
                self.assertEqual(self.decode(output), expected(898, int(rows[800]), int(rows.get(-19, 0)),
                                                                [(vertex, 0, 0, 0), *edits[1:]]))
                prefix = f"-{10000 + vertex},".encode()
                self.assertEqual([row for row in output.splitlines(keepends=True) if not row.startswith(prefix)],
                                 [row for row in data.splitlines(keepends=True) if not row.startswith(prefix)])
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
        self.assertEqual(sha256(config).hexdigest(), VERTEX_MAP_PIN)
        for section, n, editable in ((b"[MainModel]", 996, 888), (b"[MainModel_M]", 898, 898)):
            lines = config.split(section)[1].split(b"\n[", 1)[0].splitlines()
            self.assertIn(f"VertexNum = {n}".encode(), lines)
            ids = [int(line.split(b",", 1)[0]) for line in lines if line[:1].isdigit()]
            self.assertEqual(sorted(ids), list(range(editable)))
            self.assertNotEqual(ids, sorted(ids))  # Picker position differs from mesh ID.

    def male_assets(self):
        root = self.data()
        archive = os.environ.get("SKYRIM_TEST_ECE_ARCHIVE")
        extract = shutil.which("7z") or shutil.which("7zz")
        if not archive or not extract:
            self.skipTest("Requires the complete owned ECE LE 1.59 archive and 7-Zip")
        archive = Path(archive).resolve()
        self.assertEqual(archive.stat().st_size, 33069563)
        self.assertEqual(sha256(archive.read_bytes()).hexdigest(),
                         "38e4737f25fa3ef03654440c20144a4c14e687a10384168c49449fc481e98799")

        def checked(data, pin):
            self.assertEqual(sha256(data).hexdigest(), pin)
            return data

        def optional(path, pin):
            # Stream one member into private memory. Never extract an asset.
            name = "EnhancedCharacterEdit/02 YgNord/" + path
            return checked(subprocess.check_output([extract, "x", "-so", "-spd", archive, name], timeout=30), pin)

        slot = checked(member(root, ECE_PRESETS / "ygNordpreset2.slot").read_bytes(),
                       "088b34ee783fbebe2b7eb4052a89a017335647c843f13bf60b177220f51b3d96")
        self.assertTrue(b"# character race: YgNord" in slot.splitlines())
        race = checked(member(root, RACE).read_bytes(), MARKERS[RACE][1])
        group, = [r for r in race.split(b"[Race]") if b"EDID = YgNordRace," in r]
        self.assertIn(b"SliderIni = commonTriRaces\\HumanRaces_Slider.ini", group.splitlines())
        self.assertIn(b"Preset = YgNordPreset1.slot,YgNordPreset2.slot", group.splitlines())
        ini = checked(member(root, SLIDERS).read_bytes(), MARKERS[SLIDERS][1])
        male = b"Data\\Meshes\\actors\\character\\character assets\\maleheadcustomizations.tri"
        self.assertTrue(b"mFiles = " + male + b", baseHeadMale.tri," in ini)
        self.assertTrue(b"800, 218, commonTriRaces\\commonTri_vertexList.txt" in ini)
        self.assertTrue(b"-Sex, 1" in ini.splitlines())
        cfg = checked(member(root, SLIDERS.parent / "commonTri_vertexList.txt").read_bytes(), VERTEX_MAP_PIN)
        model = cfg.split(b"[MainModel_M]")[1].split(b"\n[", 1)[0].splitlines()
        self.assertTrue(b"VertexNum = 898" in model and b"Name = " + male in model)
        ids = [int(r.split(b",", 1)[0]) for r in model if r[:1].isdigit()]
        self.assertEqual(sorted(ids), list(range(898)))

        # On the pinned, uncompressed ESP records, check the male HEAD
        # link and the HDPT model and chargen TRI. No general plugin loader.
        esp = optional("EnhancedCharacterEdit.esp", "5eeeb241ac7cbe62d6b33c3b6fb7fc46e4e74bd5c6a99662e8bdee79bfaef50f")

        def fields(at, tag, form):
            kind, size, flags, record = struct.unpack_from("<4sIII", esp, at)
            self.assertEqual((kind, flags, record), (tag, 0, form))
            off = at + 24
            end = off + size
            self.assertLessEqual(end, len(esp))
            while off < end:
                field, n = struct.unpack_from("<4sH", esp, off)
                off += 6
                self.assertLessEqual(off + n, end)
                yield field, esp[off:off + n]
                off += n

        side = None
        references = []
        race_fields = list(fields(419444, b"RACE", 0x4002894))
        self.assertTrue((b"EDID", b"YgNordRace\0") in race_fields)
        for k, v in race_fields:
            if k in (b"MNAM", b"FNAM"):
                side = k
            elif k == b"HEAD" and int.from_bytes(v, "little") == 0x400bf85:
                references.append(side)
        self.assertEqual(references, [b"MNAM"])
        head = list(fields(32959, b"HDPT", 0x400bf85))
        self.assertIn((b"EDID", b"MaleHeadygNord\0"), head)
        self.assertIn((b"MODL", b"actors\\character\\ygNord\\malehead.nif\0"), head)
        index = head.index((b"NAM0", struct.pack("<I", 2)))
        path = male[len(b"Data\\Meshes\\"):]
        self.assertEqual((head[index + 1][0], head[index + 1][1].lower()), (b"NAM1", path + b"\0"))

        nif = optional("meshes/actors/character/ygNord/malehead.nif",
                       "c0c785044f99e6c13583fc04c6563d1d8f646bbe48324c5eda04786b506a9669")
        tri = checked(member(root, Path("meshes", *path.decode().split("\\"))).read_bytes(),
                      "8b33d232b12268921eea35a4abd9a283e2c757e4f52ed02ba652a9ffd77774c1")
        base = checked(member(root, SLIDERS.parent / "baseHeadMale.tri").read_bytes(),
                       "8cdec84ebdecd76e18f9d0294c4ed595ed3e7d372950ef369fbef01d57f2a9ab")
        return slot, ids, nif, tri, base

    def test_owned_yg_nord_male_geometry(self):
        slot, ids, nif, tri, base = self.male_assets()
        n, faces = 898, 1694
        for data, morphs in ((tri, 134), (base, 135)):
            self.assertEqual(struct.unpack_from("<8s8I", data),
                             (b"FRTRI003", n, faces, 0, 0, 0, n, 1, morphs))
        geometry_end = 64 + n * 20 + faces * 24
        self.assertTrue(tri[64:geometry_end] == base[64:geometry_end])
        # Reviewed NIF 20.2.0.7 offsets apply to this hash only. Shape
        # block 1 points to NiTriShapeData block 2, starting at offset 584.
        self.assertEqual(struct.unpack_from("<IBIII", nif, nif.index(b"\n") + 1), (0x14020007, 1, 12, 10, 83))
        self.assertIn(b"NiTriShapeData", nif[:395])
        self.assertEqual(struct.unpack_from("<I", nif, 487 + 72), (2,))
        self.assertEqual(struct.unpack_from("<HHB", nif, 584 + 4), (n, 0, 1))
        self.assertEqual(struct.unpack_from("<HIB", nif, 32951), (faces, 3 * faces, 1))
        t = 64 + n * 12
        rotated = 0
        for i in range(faces):
            a = struct.unpack_from("<3I", tri, t + 12 * i)
            b = struct.unpack_from("<3H", nif, 32958 + 6 * i)
            self.assertLess(max(a), n)
            self.assertTrue(b in (a, a[1:] + a[:1], a[2:] + a[:2]))  # Same IDs and winding.
            rotated += a != b
        self.assertEqual(rotated, 3)
        tri_pos, nif_pos = tri[64:t], nif[593:593 + 12 * n]
        self.assertTrue(tri_pos != nif_pos)

        # Mathematical displacement only. Keep each model's own starting
        # positions and omit other sliders and engine packing/quantization.
        rows = {int(k): Decimal(v) for line in slot.decode().splitlines()
                if line and not line.startswith("#") for k, v in [line.split(",")]}
        self.assertEqual((rows[1], rows[-800]), (0, n))
        edits = {-10000 - k: int(v).to_bytes(3, "big") for k, v in rows.items() if k <= -10000}
        self.assertEqual(len(edits), 147)
        self.assertTrue(edits.keys() <= set(ids))
        for before in (tri_pos, nif_pos):
            after = bytearray(before)
            for i, xyz in edits.items():
                for axis, byte in enumerate(xyz):
                    if byte == 127:
                        continue
                    k = 12 * i + 4 * axis
                    old, = struct.unpack_from("<f", before, k)
                    value = Decimal.from_float(old) + Decimal(byte - 127) / 100
                    struct.pack_into("<f", after, k, float(value))
            moved = {i for i in range(n) if before[12 * i:12 * i + 12] != after[12 * i:12 * i + 12]}
            self.assertTrue(moved == edits.keys())
            # The native decoder independently projects all vertices and
            # compares every float, including 751 untouched triples.
            subprocess.run([self.exe, "--verify-projection"], input=before + after + slot,
                           cwd=self.exe.parent, check=True, timeout=10)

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
        # Matching the main model path returns the original vertex ID.
        # The other-model branch uses an independent mapping.
        route = instructions(dump, dll, 0x10003014, 0x10003048)
        for at, op in ((0x10003022, "call 0x10023900"), (0x10003027, "test al,al"),
                       (0x10003029, "je 0x10003048"), (0x1000303f, "mov eax,dword ptr [esp+0x40]"),
                       (0x10003043, "jmp 0x10003118")):
            self.assertEqual(route[at], op)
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
