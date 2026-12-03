"""Data-only HumanRaces pair previews. Authored failures and an optional full audit."""
from collections import Counter, defaultdict
import hashlib
import io
import math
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
from test_mod_ece_slot import HEADER, V2, instructions

OK, INVALID, LIMIT, NO_SLIDER, NO_SOURCE, NO_PAIR, AMBIGUOUS, UNSUPPORTED, MALFORMED, MESH = range(10)
NO_VALUE, ORDER = 10, 11
SOURCES = [FACE] + [COMMON / name for name in
                    ("baseHeadFemale.tri", "CME_HeadFemale.tri", "ECEHeadFemale.tri", "RANs_HeadFemale.tri",
                     "femalehead.tri")]
FILES = b"files = data/" + FACE.as_posix().encode() + b", " + b",".join(p.name.encode() for p in SOURCES[1:])
PAIR = b"$CME_Test, 92, 200, CME_Left, CME_Right"
INI = FILES + b"\r\n" + PAIR
SECOND = b"$CME_Second, 94, 200, CME_Small, CME_Large"
HUMAN_INI = b"\n".join((FILES, b"$CME_Split,54,200,ece_Left,CME_Right",
                        b"$ECE_Test,100,200,ece_TestLeft,ece_TestRight",
                        b"$RANs_Test,4602,200,RANs_Left,RANs_Right"))
G_CME, G_ECE, G_RANS, G_SPLIT, STOCK, DUP, SINGLE, ABSENT, OTHER, UNKNOWN, NEGATIVE = range(11)
PRESETS = {
    "Nordpreset1.slot": "c8f2b6d6ed0c88a2ec1446e78d735344f86efac4dab05690090496dc0ceddeba",
    "ygNordpreset1.slot": "466b7f3c6ce8359c429a25c3746da62149324c737ccf5b655a647375f826f06c",
    "ygNordpreset2.slot": "088b34ee783fbebe2b7eb4052a89a017335647c843f13bf60b177220f51b3d96",
    "BretonPreset1.slot": "cd91cc77a53936926033c6c873848175c1ed63c4d82552b520777c459cb1b2d3",
    "DarkElfPreset1.slot": "302809d23ed5ecd1ff09d3afe71e65b90f6b126e9fd8c85e45a1e2dda4f89de3",
    "HighElfPreset1.slot": "700e8963564390bb9facdd455f6705ff08b991829ae4f3792fb00e87d28e5500",
    "ImperialPreset1.slot": "32121337b8dc25cd6cc9880c4df0778910bf322eb604a8f69a189a4b121d7371",
    "OrcPreset1.slot": "feb69c107f226988174b76825c2312ea57019bdcedb07d4dd4296314e0ecb6a9",
    "RedguardPreset1.slot": "9e05027ec97d4de585f58fc46405fe72ad44bd08126d2d7ca864d3ca62f5e866",
    "WoodElfPreset1.slot": "770d27d4ef7d3f2978803ae553569da93faa1fb607f4a9ccd4bc3cc345359c6a",
}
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
        subprocess.run([cc, *flags, HERE / "ece_extra_preview.c", HERE / "ece_tri_file.c", HERE / "test_ece_extra_preview.c",
                        "-lm", "-o", cls.binary], cwd=temp.name, env={**os.environ, "TMPDIR": temp.name},
                       check=True, timeout=60)

    def native(self, ini, overrides, args, *extra):
        inputs = [tri()] * 6
        inputs[2] = tri(("CME_RIGHT", "CME_left"))
        for i, blob in (overrides or {}).items():
            inputs[i] = blob
        data = b"".join(struct.pack("<I", len(b)) + b for b in [ini, *inputs, *extra])
        run = subprocess.run([self.binary, *map(str, args)], input=data,
                             cwd=self.binary.parent, capture_output=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stderr.decode(errors="replace"))
        return io.BytesIO(run.stdout)

    def preview(self, ini=INI, *, overrides=None, requests=((92, -0.625),)):
        stream = self.native(ini, overrides, [x for pair in requests for x in pair])
        results = []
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

    def subset(self, slot, ids=(92, 94), ini=INI+b"\n"+SECOND, overrides=None):
        inputs = {2: tri(("CME_RIGHT", "CME_left", "CME_Small", "CME_Large")), **(overrides or {})}
        stream = self.native(ini, inputs, ["subset", *ids], slot)
        status = int(stream.readline())
        if status:
            self.assertFalse(stream.read(1))
            return status
        summary = tuple(map(int, stream.readline().split()))
        return summary, struct.unpack(f"<{3*summary[0]}d", stream.read())

    def human(self, slot, ids=(54, 100, 4602), ini=HUMAN_INI, overrides=None):
        inputs = {3: tri(("ece_Left", "ece_TestLeft", "ece_TestRight")),
                  4: tri(("RANs_Right", "RANs_Left")), **(overrides or {})}
        stream = self.native(ini, inputs, ["human", *ids], slot)
        status = int(stream.readline())
        if status:
            self.assertFalse(stream.read(1))
            return status
        summary = tuple(map(int, stream.readline().split()))
        groups = [tuple(map(int, stream.readline().split())) for _ in range(NEGATIVE+1)]
        return summary, groups, struct.unpack(f"<{3*summary[0]}d", stream.read())

    def test_human_pair_sources_and_unapplied_rows(self):
        # Exercise both senses of a pair split across two head files.
        for sign, delta in ((b"-", LEFT), (b"", RIGHT)):
            slot = (HEADER + b"4602,0.25\n54," + sign + b"0.5\n100,-0.125\n"
                    b"92,0.9\n13,2\n907,0\n50,0\n65,0.5\n102,1\n555,5\n-92,0")
            summary, groups, xyz = self.human(slot)
            expected = tuple(x + .125 * (a*.5 + b*.125 + c*.25)
                             for x, a, b, c in zip(BASE, delta, LEFT, RIGHT))
            self.assertEqual(xyz, expected)
            self.assertEqual(summary, (3, 3, 3, 3, 1, 1, 7, 4))
            self.assertEqual(groups, [(1, 1)] * 5 + [(1, 0), (1, 0), (1, 1), (1, 1), (1, 1), (1, 0)])

    def test_human_projection_requires_correspondence(self):
        slot = HEADER+b"54,-0.5\n"
        ece, rans = tri(("ece_Left",)), tri()
        def run(a, b):
            return self.human(slot, [54], overrides={3:a, 4:b})
        standard = run(ece, rans)
        self.assertIsInstance(standard, tuple)
        # Same small positional drift on the alternate sources. Transfer
        # only the named displacement, never the alternate base offset.
        a = replace(ece, 64, 0x3f801000)
        b = replace(rans, 64, 0x3f801000)
        self.assertEqual(run(a, b), standard)
        self.assertEqual(run(a, rans), MESH)
        # Equidistant vertices or a different oriented triangle fail.
        self.assertEqual(run(replace(replace(ece,64,0),72,0x3f800000),
                             replace(replace(rans,64,0),72,0x3f800000)), MESH)
        self.assertEqual(run(replace(ece,100,1), replace(rans,100,1)), MESH)

    def test_human_projection_is_explicit_and_atomic(self):
        slot = HEADER + b"54,0.5\n100,0\n4602,0\n"
        for ids, status in [([], INVALID), ([54,54], AMBIGUOUS), ([100,54], ORDER), ([54]*68, LIMIT),
                            ([907], AMBIGUOUS), ([4607], AMBIGUOUS), ([13], UNSUPPORTED), ([102], UNSUPPORTED),
                            ([9000], UNSUPPORTED), ([65], NO_PAIR), ([50], NO_PAIR), ([4626], NO_PAIR)]:
            self.assertEqual(self.human(slot, ids), status)
        self.assertEqual(self.human(slot + b"100,0\n"), AMBIGUOUS)
        self.assertEqual(self.human(slot.replace(b"100,0\n", b"")), NO_VALUE)
        self.assertEqual(self.human(slot.replace(b"100,0", b"100,-1.01")), INVALID)
        self.assertEqual(self.human(slot, ini=HUMAN_INI.replace(b"ece_Left,CME_Right", b"CME_Right,ece_Left")),
                         UNSUPPORTED)
        self.assertEqual(self.human(slot, ini=HUMAN_INI.replace(b"100,200", b"100,202")), UNSUPPORTED)
        self.assertEqual(self.human(slot, ini=HUMAN_INI + b"\nLookDown/Up,100,200,Down,Up"), AMBIGUOUS)
        self.assertEqual(self.human(slot, overrides={4:tri(("RANs_Left",))}), NO_PAIR)
        self.assertEqual(self.human(slot, overrides={5:tri(("ECE_LEFT",))}), AMBIGUOUS)
        self.assertEqual(self.human(slot, overrides={4:tri(), 5:tri(("RANs_Right", "RANs_Left"))}), UNSUPPORTED)

    def test_subset_explicit_ids_and_input_reordering(self):
        pairs = [b"94, 0.50", b"13, 2", b"92, -0.75", b"51, -0.25", b"-92, 0", b"1, 4"]
        result = self.subset(HEADER + b"\n".join(pairs))
        expected = tuple(x + 0.125 * (a * 0.75 + b * 0.5) for x, a, b in zip(BASE, LEFT, RIGHT))
        self.assertEqual(result, ((3, 3, 2, 2, 1, 1, 3, 2), expected))
        header = HEADER.replace(b"\n", b"\n" + V2, 1)
        self.assertEqual(result, self.subset(header + b"\r\n".join(reversed(pairs))))
        self.assertEqual(self.subset(HEADER+b"92, -0\n94,0"), ((3, 0, 2, 0, 0, 0, 0, 0), BASE))
        packed = self.subset(HEADER + b"92,0\n94,0\n-100,4294967295.000000000")
        self.assertEqual(packed, ((3, 0, 2, 0, 0, 0, 1, 1), BASE))
        single = self.subset(HEADER + b"\n".join(pairs), (94,))
        self.assertEqual(single[0], (3, 2, 1, 1, 2, 2, 3, 2))
        self.assertEqual(single[1], tuple(x + d/16 for x, d in zip(BASE, RIGHT)))

    def test_subset_never_publishes_partial_or_ambiguous_data(self):
        slot = HEADER + b"92,0.5\n94,0\n"
        for bad, status in [
                (HEADER+b"92,0.5", NO_VALUE), (slot+b"092,0.5", AMBIGUOUS), (slot+b"-3,1\n-3,0", AMBIGUOUS),
                (slot+b"-65536,0", MALFORMED), (slot+b"95,1.2", INVALID), (slot+b"1,NaN", MALFORMED),
                (slot+b"-7,4294967295.000000001", MALFORMED), (slot+b"-7,4294967296", MALFORMED),
                (slot.replace(b"92,0.5", b"92,NaN"), MALFORMED),
                (slot+b"14,1e3", MALFORMED), (slot+b"1,1000001", MALFORMED), (slot+b"1,0.1234567890", MALFORMED),
                (slot+b"13,1,", MALFORMED), (slot+b"\0", MALFORMED), (slot+V2, ORDER),
                (slot.replace(b"\n", b"\n# version: 3.0\n", 1), UNSUPPORTED), (slot+HEADER, AMBIGUOUS),
                (slot.replace(b"\n", b"\n#  VERSION: 3.0\n", 1), UNSUPPORTED),
                (slot.replace(b"\n", b"\n"+V2+V2, 1), AMBIGUOUS),
                (slot.replace(b"\n", b"\n1,2\n", 1), ORDER), (slot+b" "*1025, LIMIT),
                (b"x"*1048577, LIMIT), (slot+b"".join(f"-{k},0\n".encode() for k in range(1, 4096)), LIMIT)]:
            with self.subTest(expected=status):
                self.assertEqual(self.subset(bad), status)
        for ids, status in [((92, 92), AMBIGUOUS), ((94, 92), ORDER), ((100,), UNSUPPORTED), ((92,)*30, LIMIT)]:
            self.assertEqual(self.subset(slot, ids), status)
        self.assertEqual(self.subset(slot, ini=INI), NO_SLIDER)
        self.assertEqual(self.subset(slot, overrides={2:tri(("CME_Left", "CME_Right", "CME_Small"))}), NO_PAIR)
        self.assertEqual(self.subset(slot, ini=INI+b"\n"+SECOND.replace(b"CME_Large", b"CME_Left")), AMBIGUOUS)

    def test_owned_loader_nonlegacy_ids_unchanged(self):
        source = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        objdump = shutil.which("objdump")
        if not source or not objdump:
            self.skipTest("Set SKYRIM_TEST_ECE_DEFAULT_DATA and supply GNU objdump")
        dll = Path(source) / "SKSE/Plugins/CharacterMakingExtender_plugin.dll"
        self.assertEqual(hashlib.sha256(dll.read_bytes()).hexdigest(),
                         "27522cfe66f2e404c505cd43c79aa618e27ef73221a8e38e17243244f4d038a2")
        loader = instructions(objdump, dll, 0x10006384, 0x10006555)
        self.assertEqual(loader[0x10006389], "fst qword ptr [esp+0x38]")
        self.assertEqual(loader[0x10006390], "mov eax,0x100509b8")
        self.assertEqual(loader[0x10006395], "cmp ebx,dword ptr [eax]")
        self.assertEqual(loader[0x10006397], "je 0x1000653b")
        self.assertEqual(loader[0x1000639D], "add eax,0x4")
        self.assertEqual(loader[0x100063A0], "cmp eax,0x10050a00")
        self.assertEqual(loader[0x100063A5], "jl 0x10006395")
        self.assertEqual(loader[0x100063A7], "fstp st(0)")
        self.assertEqual(loader[0x100063B1], "call 0x100196d0")
        self.assertEqual(loader[0x10006546], "fmul qword ptr ds:0x10052c80")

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

    def owned_sources(self):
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
        return root, files, legacy_scale_ids, all_names

    def test_owned_projection_correspondence(self):
        _, files, _, _ = self.owned_sources()
        # ECE/RANs share a geometry block that differs slightly from
        # CharGen/CME. Check ordered faces and point correspondence
        # independently. UVs never enter the displacement calculation.
        standard, alternate, rans = (files[SOURCES[k]] for k in (0, 3, 4))
        n, faces, uv = 996, 1706, 898
        triangles, tex = 64 + 12*n, 64 + 12*(n+faces)
        uv_faces, end = tex + 8*uv, tex + 8*uv + 12*faces
        self.assertTrue(alternate[64:end] == rans[64:end])
        self.assertTrue(standard[triangles:tex] == alternate[triangles:tex])
        self.assertEqual({i for i, in struct.iter_unpack("<I", standard[triangles:tex])}, set(range(n)))
        uv_a, uv_b = (list(struct.iter_unpack("<3I", b[uv_faces:end])) for b in (standard, alternate))
        self.assertEqual(sum(a != b for a, b in zip(uv_a, uv_b)), 1)
        a, b = (list(struct.iter_unpack("<3f", data[64:triangles])) for data in (standard, alternate))
        self.assertLess(max(math.dist(x,y) for x,y in zip(a,b)), 0.00651)
        self.assertEqual(sum(x != y for p,q in zip(a,b) for x,y in zip(p,q)), 2855)
        # Direct bidirectional nearest-point check instead of the C
        # distance bound. Only coincident seam vertices can tie.
        for first, second in ((a,b), (b,a)):
            ties = 0
            for i, point in enumerate(first):
                distances = [math.dist(point, x) for x in second]
                self.assertEqual(min(distances), distances[i])
                tied = [j for j,d in enumerate(distances) if j != i and d == distances[i]]
                ties += bool(tied)
                self.assertTrue(all(first[i] == first[j] and second[i] == second[j] for j in tied))
            self.assertEqual(ties, 186)

    def human_inventory(self, files, legacy, names):
        # Include plain expression labels and definitions repeated
        # across sections. Never choose a winning duplicate by order.
        definitions = defaultdict(list)
        for line in files[SLIDERS].decode("ascii").splitlines():
            line = line.strip()
            if not line or line[0] in "[#;" or "=" in line:
                continue
            fields = [v.strip() for v in line.split(",")]
            definitions[int(fields[1])].append(fields)
        self.assertEqual((len(definitions), sum(map(len, definitions.values()))), (179, 194))
        type200 = {key for key, ds in definitions.items() if any(d[2:3] == ["200"] for d in ds)}
        groups, pairs = {}, {}
        for key, ds in definitions.items():
            if len(ds) != 1:
                groups[key] = DUP
            elif key in legacy:
                groups[key] = STOCK
            elif key not in type200:
                groups[key] = OTHER
            else:
                self.assertEqual(len(ds[0]), 5)
                left, right = [names.get(v.lower(), []) for v in ds[0][3:]]
                self.assertTrue(len(left) <= 1 and len(right) <= 1)
                if not left or not right:
                    groups[key] = SINGLE if left or right else ABSENT
                    continue
                sides = left[0], right[0]
                groups[key] = {(2,2): G_CME, (3,3): G_ECE, (4,4): G_RANS, (3,2): G_SPLIT}[
                    tuple(s[0] for s in sides)]
                pairs[key] = sides
        self.assertEqual(Counter(groups[k] for k in type200),
                         {G_CME:29, G_ECE:5, G_RANS:32, G_SPLIT:1, STOCK:18, DUP:2, SINGLE:29, ABSENT:5})
        # Distinct records for *both* signs, including inactive pairs.
        visited = set()
        for sides in pairs.values():
            for src, idx, _, off in sides:
                self.assertNotIn((src,idx), visited)
                visited.add((src,idx))
                self.assertTrue(any(struct.unpack_from("<2988h", files[SOURCES[src]], off)))
        self.assertEqual(len(visited), 134)
        output = subprocess.check_output([self.binary, "groups"], timeout=15)
        native = {int(k): int(v) for k,v in (line.split() for line in output.splitlines())}
        self.assertEqual(native, groups)
        return groups, pairs

    def test_owned_human_pairs_and_ten_presets(self):
        root, files, legacy, names = self.owned_sources()
        groups, pairs = self.human_inventory(files, legacy, names)
        xyz = struct.unpack_from("<2988f", files[FACE], 64)
        inputs = dict(enumerate(files[p] for p in SOURCES))

        def compare(slot):
            rows = {}
            for line in slot.splitlines():
                if line and not line.startswith(b"#"):
                    key, value = line.split(b",")
                    self.assertNotIn(int(key), rows)
                    rows[int(key)] = float(value)
            selected = sorted(pairs.keys() & rows.keys())
            grouped = [[0,0] for _ in range(NEGATIVE+1)]
            for key, value in rows.items():
                counts = grouped[NEGATIVE if key < 0 else groups.get(key, UNKNOWN)]
                counts[0] += 1
                counts[1] += value != 0
            d = [0.0]*len(xyz)
            for key in selected:
                value = rows[key]
                src, _, scale, off = pairs[key][0 if value < 0 else 1]
                for j, component in enumerate(struct.unpack_from("<2988h", inputs[src], off)):
                    d[j] += (abs(value)*scale)*component
            expected = tuple(x + dx for x,dx in zip(xyz,d))
            moved = sum(expected[i:i+3] != xyz[i:i+3] for i in range(0,len(xyz),3))
            result = self.human(slot, selected, files[SLIDERS], inputs)
            self.assertIsInstance(result, tuple)
            summary, actual_groups, positions = result
            active = {k for k in selected if rows[k]}
            unsupported = len(rows) - len(selected)
            ignored_active = sum(v != 0 for k,v in rows.items() if k not in pairs)
            self.assertEqual(summary, (996, moved, len(selected), len(active), 0, 0, unsupported, ignored_active))
            self.assertEqual(actual_groups, list(map(tuple, grouped)))
            self.assertTrue(expected == positions)  # Do not print private coordinates.
            return (len(selected), len(active), unsupported, ignored_active, moved), active

        # Distinct, exactly representable coefficients exercise each
        # sign of every pair even when absent in the bundled presets.
        for sign in (-1, 1):
            slot = HEADER + b"".join(f"{k},{sign*(j+1)/128:.7f}\n".encode()
                                     for j,k in enumerate(sorted(pairs)))
            counts, _ = compare(slot)
            self.assertEqual(counts[:4], (67,67,0,0))
        expected = [(34,7,52,28,762), (40,11,111,32,815), (40,13,256,181,797), (34,6,52,29,746),
                    (34,5,52,19,400), (34,4,52,19,384), (34,8,52,29,784), (34,5,52,27,771),
                    (34,6,52,27,746), (34,4,52,18,384)]
        self.assertEqual(len(PRESETS), len(expected))
        additional = Counter()
        for (name,digest), counts in zip(PRESETS.items(), expected):
            with self.subTest(preset=name):
                slot = read_owned(root, CME / "Presets" / name)
                self.assertEqual(hashlib.sha256(slot).hexdigest(), digest)
                result, active = compare(slot)
                self.assertEqual(result, counts)
                additional.update(k for k in active if groups[k] != G_CME)
        self.assertEqual(additional, {54:3, 100:4, 101:1, 104:4, 105:2, 4600:1, 4602:1})

    def test_owned_cme_head_pairs(self):
        root, files, legacy_scale_ids, all_names = self.owned_sources()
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
        slots = {}
        for name, digest in list(PRESETS.items())[:3]:
            b = read_owned(root, CME / "Presets" / name)
            self.assertEqual(hashlib.sha256(b).hexdigest(), digest)
            slots[name] = b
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

        # Full covered subset, including zeros. The DLL can use other
        # sources and effects. This tests the explicit ID-order sum only.
        counts = ((7, 57, 28, 762), (8, 122, 35, 724), (8, 267, 186, 782))
        for (name, b), (active, unsupported, nonzero, moved_expected) in zip(slots.items(), counts):
            with self.subTest(preset=name):
                rows = {}
                for line in b.splitlines():
                    if not line or line.startswith(b"#"):
                        continue
                    key, val = line.split(b",")
                    self.assertNotIn(int(key), rows)
                    rows[int(key)] = float(val)
                displacements = [0.0]*len(xyz)
                for key in sorted(definitions):
                    value = rows[key]
                    idx, _, scale, off = definitions[key][1 if value < 0 else 2]
                    for j, delta in enumerate(struct.unpack_from("<2988h", inputs[idx], off)):
                        displacements[j] += (abs(value)*scale)*delta
                expected = tuple(x + dx for x, dx in zip(xyz, displacements))
                moved = sum(expected[i:i+3] != xyz[i:i+3] for i in range(0, len(xyz), 3))
                self.assertEqual(moved, moved_expected)
                self.assertEqual((sum(rows[k] != 0 for k in definitions), len(rows)-len(definitions),
                                  sum(v != 0 for k, v in rows.items() if k not in definitions)),
                                 (active, unsupported, nonzero))
                combined = self.subset(b, (), files[SLIDERS], inputs)  # All explicitly allowed IDs
                self.assertIsInstance(combined, tuple)
                self.assertEqual(combined[0], (996, moved, 29, active, 0, 0, unsupported, nonzero))
                self.assertTrue(combined[1] == expected)


if __name__ == "__main__":
    unittest.main()
