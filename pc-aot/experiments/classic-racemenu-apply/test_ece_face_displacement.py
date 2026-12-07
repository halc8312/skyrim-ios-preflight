"""Offline stock slider displacement on pinned ECE 1.59 female parts and the Nord male head.

SKYRIM_TEST_ECE_DEFAULT_DATA enables the full TRI scan. Also set
SKYRIM_TEST_OWNED_CLASSIC_LIFT to exercise original LE functions. No game
process, file override, extracted preset or runtime writer is used.
"""
# SPDX-License-Identifier: GPL-3.0-only
import hashlib
import json
import math
import os
import re
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from test_ece_nose_vertices import ASSETS, PARTS, ROOT, HERE, PORT, fixture_sources, validate_generation
from test_mod_archive import ECE_PRESETS
from test_mod_ece_face_preview import IDS
from test_mod_ece_profile import MARKERS, SLIDERS
from ece_ess_face import Cursor, read_save

# Bit i denotes signed FaceMorphs option i. Columns are minus, plus.
# Part order is head, eyes, mouth, brows, left mask, right mask.
PRESENT = ((0x3ffff, 0x3ffff), (0x20380, 0x20180), (0x13000, 0x13000),
           (0x2dfeb, 0x3bfff), (0x3ffff, 0x3ffff), (0x3ffff, 0x3ffff))
# At +/-1 from file positions all dense records move at least one vertex.
# The packed negative option 11 on both masks is present but has no effect.
PACKED_MOVES = (*PRESENT[:4], (0x3f7ff, 0x3ffff), (0x3f7ff, 0x3ffff))
NORD = ECE_PRESETS / "Nordpreset1.slot"
NORD_PIN = (827, "c8f2b6d6ed0c88a2ec1446e78d735344f86efac4dab05690090496dc0ceddeba")
# Changed vertex counts after applying the 18 signed rows in stock field
# order, starting from neutral. Dense first, then compressed.
NORD_MOVED = ((692, 176, 141, 102, 150, 151), (677, 176, 141, 102, 148, 149))


def pinned(root, relative, size, digest):
    for part in relative.parts:
        if root.is_symlink():
            raise ValueError("Linked input directory")
        root, = [p for p in root.iterdir() if p.name.lower() == part.lower()]
    if root.is_symlink() or not root.is_file() or root.stat().st_size != size:
        raise ValueError("Invalid input file")
    blob = root.read_bytes()
    if len(blob) != size or hashlib.sha256(blob).hexdigest() != digest:
        raise ValueError("Expected packaged input")
    return blob


def scan(blob, n, count, *, max_vertices=996):
    """Validate the entire ordinary FRTRI003 table before returning any keys."""
    offset = 0

    def take(length):
        nonlocal offset
        if length > len(blob) - offset:
            raise ValueError("Truncated TRI")
        offset += length
        return blob[offset - length:offset]

    magic, v, faces, q, x, y, uv, flag, m, *tail = struct.unpack("<8s14I", take(64))
    if (magic != b"FRTRI003" or v != n or not 0 < n <= max_vertices or m != count or not 0 < m < 176
            or not faces or not uv or flag != 1 or any((q, x, y, *tail))):
        raise ValueError("Unsupported TRI header")

    def triangles(bound, stride):
        points = take(bound * stride)
        if not all(math.isfinite(x) for x, in struct.iter_unpack("<f", points)):
            raise ValueError("Nonfinite geometry")
        if any(i >= bound for i, in struct.iter_unpack("<I", take(faces * 12))):
            raise ValueError("Invalid triangle index")
        return points

    base = triangles(n, 12)
    triangles(uv, 8)

    records = {}
    for i in range(count):
        length, = struct.unpack("<I", take(4))
        if not 1 < length <= 256:
            raise ValueError("Invalid name length")
        name = take(length)
        if name[-1] or any(ch < 32 or ch >= 127 for ch in name[:-1]):
            raise ValueError("Invalid name")
        name = name[:-1]
        record = take(4 + 6 * n)
        scale, = struct.unpack_from("<f", record)
        if not math.isfinite(scale) or scale <= 0 or name.lower() in records:
            raise ValueError("Bad scale or ambiguous key")
        records[name.lower()] = name, i, record
    if offset != len(blob):
        raise ValueError("Unexpected TRI tail")
    return base, records


def lookup(records, name):
    found = records.get(name.lower())
    if found is None:
        return None
    if found[0] != name:
        raise ValueError("Interned name spelling uncertain")
    return found[1:]


def masks(signs):
    return tuple(sum(1 << i for i, pair in enumerate(signs) if pair[j]) for j in range(2))


class FaceDisplacementTests(unittest.TestCase):
    @staticmethod
    def sample(second=b"Other"):
        b = bytearray(struct.pack("<8s14I", b"FRTRI003", 3, 1, 0, 0, 0, 3, 1, 2, *([0] * 6)))
        b.extend(bytes(36 + 12 + 24 + 12))
        for name in (b"Minus", second):
            b.extend(struct.pack("<I", len(name) + 1) + name + b"\0" + struct.pack("<f9h", 0.5, *range(9)))
        return bytes(b)

    def test_each_sign_can_be_absent_independently(self):
        _, records = scan(self.sample(), 3, 2)
        self.assertEqual(lookup(records, b"Minus")[0], 0)
        self.assertIsNone(lookup(records, b"Plus"))
        self.assertIsNone(lookup(records, b"Missing"))
        with self.assertRaises(ValueError):
            lookup(records, b"MINUS")
        _, records = scan(self.sample(b"Plus"), 3, 2)
        self.assertEqual(lookup(records, b"Plus")[0], 1)

    def test_damage_is_never_a_missing_sign(self):
        b = self.sample()
        bad = [b[:63], b[:-1], b + b"\0", self.sample(b"mINUS"), self.sample(b"a\0b")]
        for at, value in ((8, 2), (36, 1), (64, 0x7f800000), (100, 3), (112, 0x7fc00000),
                          (136, 3), (148, 257), (158, 0), (len(b) - 22, 0x7f800000)):
            bad.append(b[:at] + struct.pack("<I", value) + b[at + 4:])
        for i, damaged in enumerate(bad):
            with self.subTest(i=i), self.assertRaises(ValueError):
                scan(damaged, 3, 2)
        with tempfile.TemporaryDirectory() as t:
            path = Path("authored.tri")
            with self.assertRaises(ValueError):
                pinned(Path(t), path, len(b), hashlib.sha256(b).hexdigest())
            (Path(t) / path).write_bytes(b[:-1] + b"\xff")
            with self.assertRaises(ValueError):
                pinned(Path(t), path, len(b), hashlib.sha256(b).hexdigest())

    def inputs(self):
        source = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not source:
            self.skipTest("Requires the owned ECE 1.59 default package")
        root = Path(source)
        ini = pinned(root, SLIDERS, *MARKERS[SLIDERS])
        names = {}
        for line in ini.splitlines():
            f = [v.strip() for v in line.partition(b";")[0].split(b",")]
            if len(f) == 5 and f[2] == b"200" and f[1].isdigit() and int(f[1]) in IDS:
                self.assertNotIn(int(f[1]), names)
                names[int(f[1])] = f[-2:]
        pairs = [names[i] for i in IDS]
        self.assertEqual(len({k.lower() for pair in pairs for k in pair}), 36)
        return root, pairs

    def test_all_additional_ece_parts_and_signed_slider_coverage(self):
        root, pairs = self.inputs()
        rows = (PORT / "ece_part_identities.h").read_text(encoding="ascii").splitlines()
        checked = set()
        for line in rows:
            if not line.startswith("ECE_EXTRA_PART("):
                continue
            row = re.fullmatch(r'ECE_EXTRA_PART\((\w+), (?:NULL|"[^"]+"), "[^"]+", "([^"]+)", '
                               r'(\d+), "([a-f0-9]{64})", (\d+), (\d+), (-?\d+), (-?\d+), '
                               r'(0x[0-9a-f]+), (0x[0-9a-f]+)\)', line)
            self.assertIsNotNone(row,line)
            key,name,size,sha,n,c,up,down,minus,plus = row.groups()
            self.assertNotIn(name, checked)
            checked.add(name)
            with self.subTest(part=key):
                blob = pinned(root, ASSETS / name, int(size), sha)
                _, records = scan(blob, int(n), int(c))
                self.assertEqual(tuple(records.get(k, (None,-1))[1] for k in (b"noseup",b"nosedown")),
                                 (int(up),int(down)))
                self.assertEqual(masks([[lookup(records,k) for k in pair] for pair in pairs]),
                                 (int(minus,16),int(plus,16)))
        self.assertEqual(len(checked), 68)

    def parts(self, root, pairs):
        for part, (name, size, digest, (n, count, _, _)) in PARTS.items():
            base, records = scan(pinned(root, ASSETS / name, size, digest), n, count)
            signs = [[lookup(records, key) for key in pair] for pair in pairs]
            self.assertEqual(masks(signs), PRESENT[part - 1], name)
            yield part, n, count, base, signs

    def test_packaged_signed_records(self):
        self.assertEqual(len(list(self.parts(*self.inputs()))), 6)

    def addresses(self, root, pairs):
        state = json.loads((root / "generation.json").read_text(encoding="utf-8"))
        validate_generation(state)
        self.assertEqual(state["mode"], "original-guest-bodies")
        self.assertIs(state["generation_finished"], True)
        self.assertIs(state["inputs_unchanged"], True)
        self.assertIs(state["fixed_native_replacements"], False)
        b = Path(state["candidate"]).read_bytes()
        self.assertEqual(hashlib.sha256(b).hexdigest(), state["candidate_sha256"])
        for offset, value in ((0xC76214, -1), (0xC78B04, float.fromhex("0x1.fffffep+127")), (0xD81944, 0.01)):
            self.assertEqual(b[offset:offset + 4], struct.pack("<f", value))
        # Fixed offsets for the pinned LE image. The slot preview test
        # independently resolves these addresses through the PE sections.
        keys = []
        for i, pair in enumerate(pairs):
            kind, a, c = struct.unpack_from("<3I", b, 0xE573A8 + 12 * i)
            self.assertEqual(kind, 2)
            for va, name in zip((a, c), pair):
                at = va - 0x401800
                self.assertEqual(b[at:at + len(name) + 1], name + b"\0")
            keys.append((a, c))
        return keys

    def build(self, stock, *, beast_heads=False):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            self.skipTest("Requires a C compiler")
        private = ROOT / "private"
        if private.resolve() != private:
            raise ValueError("Generated sources must stay in private/")
        private.mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=private, prefix="ece-displacement-")
        self.addCleanup(temp.cleanup)
        out = Path(temp.name)
        (out / "stock.inc").write_bytes(fixture_sources(stock / "gen"))
        (out / "stock.c").write_text("#include <stock.inc>\n", encoding="ascii")
        exe = out / ("face.exe" if os.name == "nt" else "face")
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-ffp-contract=off"]
        if beast_heads:
            flags += ["-DECE_TEST_BEAST_HEADS"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        subprocess.run([cc, *flags, "-I", PORT, "-isystem", out, "-isystem", stock / "gen",
                        "-isystem", stock / "source/runtime", out / "stock.c", HERE / "test_ece_face_displacement.c",
                        HERE / "ece_nose_preview.c", "-DECE_TEST_MORPH_TRANSFER", HERE / "test_face_morph_save.c",
                        PORT / "mod_ece_slot.c", PORT / "mod_racemenu_preset.c",
                        *([PORT / "bsa_classic.c", "-lz"] if beast_heads else []), "-lm", "-o", exe], check=True, timeout=90, cwd=out,
                       env={**os.environ, "TMPDIR": temp.name})
        return exe

    @staticmethod
    def stream(part, preset, keys):
        _, n, count, base, signs = part
        stream = bytearray(struct.pack("<3I", n, count, len(preset)) + preset)
        for i, pair in enumerate(signs):
            stream.extend(struct.pack("<I", IDS[i]))
            for va, entry in zip(keys[i], pair):
                stream.extend(struct.pack("<2I", va, 0 if entry is None else entry[0] + 1))
                if entry is not None:
                    stream.extend(entry[1])
        stream.extend(base)
        return stream

    def test_original_slider_and_vertex_path(self):
        owned = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        if not owned:
            self.skipTest("Requires the owned original Classic lift")
        root, pairs = self.inputs()
        nord = pinned(root, NORD, *NORD_PIN)
        stock = Path(owned).resolve()
        keys = self.addresses(stock, pairs)
        exe = self.build(stock)
        for shape in self.parts(root, pairs):
            part, n = shape[:2]
            stream = self.stream(shape, nord, keys)
            for packed in (0, 1):
                with self.subTest(part=part, packed=packed):
                    result = subprocess.run([exe, str(packed)], input=stream, capture_output=True,
                                            cwd=exe.parent, timeout=30)
                    self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))
                    counts = [int(x) for x in result.stdout.split()]
                    self.assertEqual(len(counts), 37)
                    self.assertTrue(all(0 <= v <= n for v in counts))
                    active = masks(list(zip(counts[0:36:2], counts[1:36:2])))
                    self.assertEqual(active, (PACKED_MOVES if packed else PRESENT)[part - 1])
                    self.assertEqual(counts[-1], NORD_MOVED[packed][part - 1])

    def test_owned_nord_male_head_stock_slider_and_save(self):
        owned = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        model = os.environ.get("SKYRIM_TEST_ECE_NORD_MALE_NIF")
        saved = os.environ.get("SKYRIM_TEST_ECE_ESS_LIST")
        if not (owned and model and saved):
            self.skipTest("Requires original Classic lift, malehead.nif from the vanilla meshes BSA and Nord male saves")
        from test_ece_head_mesh import shape_source
        root, pairs = self.inputs()
        nif = Path(model).read_bytes()
        self.assertEqual(hashlib.sha256(nif).hexdigest(), "9e41ab7d699aa7bfe8cff273f5c9aa0264b2a626d7f7c77c424f77b1defa49da")
        name, n, triangles, xyz, indices = shape_source(nif)
        self.assertEqual((name, n, triangles), (b"MaleHeadIMF", 898, 1694))
        blob = pinned(root, ASSETS / "maleheadcustomizations.tri", 783120,
                      "8b33d232b12268921eea35a4abd9a283e2c757e4f52ed02ba652a9ffd77774c1")
        _, records = scan(blob, n, 134)
        tri_indices = struct.unpack_from(f"<{3 * triangles}I", blob, 64 + n * 12)
        for i in range(0, len(indices), 3):
            a, b, c = indices[i:i + 3]
            self.assertIn(tri_indices[i:i + 3], ((a, b, c), (b, c, a), (c, a, b)))
        signs = [[lookup(records, k) for k in pair] for pair in pairs]
        self.assertEqual(masks(signs), (0x3ffef, 0x3ffff))
        self.assertEqual(pairs[4][0], b"JawBack")
        preset = (b"# CharacterMakingExtender face data\n# version: 2.0\n# 'uniqueID, value' pair\n"
                  b"# SkyrimIOS race: NordRace\n# SkyrimIOS sex: 0\n")
        for i, field in enumerate(IDS):
            value = ((i % 5) + 1) / 8 * (-1 if i % 2 else 1)
            preset += f"{field}, {value}\n".encode()
        stock = Path(owned).resolve()
        shape = (0, n, 134, struct.pack(f"<{len(xyz)}f", *xyz), signs)
        data = self.stream(shape, preset, self.addresses(stock, pairs))
        exe = self.build(stock)
        for packed, expected_moved in ((0, 898), (1, 649)):
            result = subprocess.run([exe, str(packed), "--male"], input=data, capture_output=True,
                                    check=True, cwd=exe.parent, timeout=30)
            counts = [int(v) for v in result.stdout.split()]
            self.assertEqual(len(counts), 37)
            self.assertEqual(masks(tuple(zip(counts[:36:2], counts[1:36:2]))), (0x3ffef, 0x3ffff))
            self.assertEqual(counts[-1], expected_moved)

        # Track only this player's recorded Nord male identity. Other saves
        # can coexist in the owner's list. Never write their bytes.
        starts = set()
        for save in Path(saved).read_text(encoding="utf-8").splitlines():
            with open(save, "rb") as f:
                self.assertEqual(f.read(13), b"TESV_SAVEGAME")
                size, = struct.unpack("<I", f.read(4))
                self.assertLessEqual(size, 4096)
                header = Cursor(f.read(size))
            self.assertEqual(header.n(4), 9)
            header.n(4)
            header.field()
            header.n(4)
            header.field()
            header.field()
            if bytes(header.field()) != b"NordRace" or header.n(2) != 0:
                continue
            face = read_save(save)
            if face.status == "present":
                starts.add(struct.pack("<23I", *face.morph, *face.preset))
        self.assertTrue(starts, "Requires a recorded Nord male player face")
        for prior in starts:
            for mask in (0x3ffff, 0x15555):
                subprocess.run([exe, "1", "--loaded-face", "--male"],
                               input=struct.pack("<I", mask) + prior + data,
                               check=True, stdout=subprocess.PIPE, cwd=exe.parent, timeout=30)

    def test_original_npc_faces_of_shared_head_races_round_trip(self):
        """Per-race real starting records through the fixed LE setters and save reader/writer."""
        esm = os.getenv("SKYRIM_TEST_SKYRIM_ESM")
        owned = os.getenv("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        male = os.getenv("SKYRIM_TEST_ECE_NORD_MALE_NIF")
        if not (esm and owned and male):
            self.skipTest("Requires original master, fixed generation and shared male head")
        from test_ece_head_mesh import shape_source
        from test_mod_ece_profile import EceProfileTests
        root, pairs = self.inputs()
        # The sex-specific NIF and chargen path for each eligible race are
        # checked independently from this NPC bank in test_mod_ece_profile.
        races = {0x13741, 0x13742, 0x13743, 0x13744, 0x13746, 0x13747, 0x13748, 0x13749}
        starts = {}
        records = EceProfileTests().race_parts(esm, (b"NPC_",))
        for kind, rows in records.values():
            row = dict(rows)
            if kind != b"NPC_" or not all(k in row for k in (b"RNAM", b"ACBS", b"NAM9", b"NAMA")):
                continue
            race = int.from_bytes(row[b"RNAM"], "little")
            key = race, row[b"ACBS"][0] & 1
            words = row[b"NAM9"] + row[b"NAMA"]
            if race not in races or key in starts or len(row[b"NAM9"]) != 76 or len(row[b"NAMA"]) != 16:
                continue
            values = struct.unpack_from("<18f", words)
            if any(values) and all(-1 <= v <= 1 for v in values):
                starts[key] = words
        self.assertEqual(len(starts), 16)
        head = Path(male).read_bytes()
        self.assertEqual(hashlib.sha256(head).hexdigest(), "9e41ab7d699aa7bfe8cff273f5c9aa0264b2a626d7f7c77c424f77b1defa49da")
        _, n, _, coords, _ = shape_source(head)
        tri = pinned(root, ASSETS / "maleheadcustomizations.tri", 783120,
                     "8b33d232b12268921eea35a4abd9a283e2c757e4f52ed02ba652a9ffd77774c1")
        _, records = scan(tri, n, 134)
        male_shape = (0, n, 134, struct.pack(f"<{len(coords)}f", *coords),
                      [[lookup(records, k) for k in pair] for pair in pairs])
        female_shape = next(self.parts(root, pairs))
        keys = self.addresses(Path(owned), pairs)
        exe = self.build(Path(owned))
        for (race, sex), prior in sorted(starts.items()):
            for polarity in (-1, 1):
                with self.subTest(race=hex(race), female=sex, polarity=polarity):
                    options = [polarity * (-1 if i % 2 else 1) * (i + 1) / 32 for i in range(18)]
                    document = {"morphs": {"default": {"morphs": options + [0.8125], "presets": [4, 3, 2, 1]}}}
                    slot = subprocess.check_output([exe, "--convert-racemenu", str(race), str(sex)],
                                                   input=json.dumps(document).encode(), cwd=exe.parent, timeout=10)
                    payload = self.stream(female_shape if sex else male_shape, slot, keys)
                    result = subprocess.run([exe, "1", "--loaded-face"] + ([] if sex else ["--male"]),
                        input=struct.pack("<I", 0x3ffff) + prior + payload, capture_output=True, cwd=exe.parent, timeout=30)
                    self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))
                    self.assertGreater(int(result.stdout), 0)

    def test_original_beast_heads_stock_slider_and_save(self):
        """Run original LE functions on original beast NPC morph words and head TRI records."""
        from test_mod_ece_profile import COMMON, EceProfileTests
        from test_mod_ece_face_preview import HEADER
        from test_ece_head_mesh import shape_source
        esm = os.getenv("SKYRIM_TEST_SKYRIM_ESM")
        owned = os.getenv("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        if not (esm and owned):
            self.skipTest("Requires original master and meshes BSA, ECE 1.59 and the fixed Classic lift")
        root, human = self.inputs()
        beast_ini = pinned(root, COMMON / "unSupportedRaces_Slider.ini", 3991,
                           "845d200015531e8db14e50aae401828dacafb21eddce98775969b5888b43e48d")
        fields = {}
        for line in beast_ini.splitlines():
            row = [x.strip() for x in line.split(b"#")[0].split(b",")]
            if len(row) == 5 and row[2] == b"200" and row[1].isdigit():
                self.assertNotIn(int(row[1]), fields)
                fields[int(row[1])] = row[3:]
        pairs = [fields[i] for i in IDS]
        self.assertEqual(pairs, human)
        stock = Path(owned)
        keys = self.addresses(stock, pairs)
        exe = self.build(stock, beast_heads=True)
        archive = Path(esm).with_name("Skyrim - Meshes.bsa")
        def member(path):
            self.assertTrue(path.endswith(b"\0"))
            name = "meshes/" + path[:-1].decode("ascii").replace("\\", "/").lower()
            return subprocess.check_output([exe, "--read-original-member", archive, name], timeout=20)
        records = EceProfileTests().race_parts(esm, (b"RACE", b"HDPT", b"NPC_"))
        inputs = {
            (0x13740, 0): ("5e4ec5e585f20a1dd2e7810fc60b011f82aa7f43a026aa863bea8b0566ec0ba6",
                           "12c0c01e363225d08dfe88c8b7d689550ba473f20d0442ca75d757553f2f0aeb"),
            (0x13740, 1): ("6108c489112b09145dbf43d6d6e2ff7c94700624c07b108056a81fe5e6b0fca3",
                           "9e22530f2ab61dd2f3c177c61b3c9dc17eace5bc8f7dbd6e10cd10d1e6b1b05e"),
            (0x13745, 0): ("0678e4db073d0832352514c5f8554017b4c9093b2181fa29aa6274cea29587b4",
                           "b574ec9ffeb751ac61b3a0c66b96add59b933dc26b2750ae999e508b39b1fb76"),
            (0x13745, 1): ("6dc53dbd5fa6f3d0b11287bd21bdc7f4338acfb8d591789d68604a0bc4377e42",
                           "1b284afac2890eac1cfbea6e87daabae610512ceb9574c3c6a6db176faaf5909"),
        }
        starting = {}
        for kind, rows in records.values():
            npc = dict(rows)
            if kind != b"NPC_" or len(npc.get(b"NAM9", b"")) != 76 or len(npc.get(b"NAMA", b"")) != 16:
                continue
            race = int.from_bytes(npc[b"RNAM"], "little")
            if race not in (0x13740, 0x13745):
                continue
            values = struct.unpack_from("<18f", npc[b"NAM9"])
            if any(values) and all(-1 <= v <= 1 for v in values):
                starting.setdefault((race, npc[b"ACBS"][0] & 1), npc[b"NAM9"] + npc[b"NAMA"])
        self.assertEqual(len(starting), 4)
        for (race, sex), prior in sorted(starting.items()):
            with self.subTest(race=hex(race), sex=sex):
                active, heads = None, []
                for tag, data in records[race][1]:
                    if tag in (b"MNAM", b"FNAM"):
                        active = tag
                    if active == (b"MNAM", b"FNAM")[sex] and tag == b"HEAD":
                        part = records[int.from_bytes(data, "little")][1]
                        if dict(part).get(b"PNAM") == struct.pack("<I", 1):
                            heads.append(part)
                head, = heads
                model = member(dict(head)[b"MODL"])
                tri_path, = [head[i+1][1] for i, row in enumerate(head)
                             if row == (b"NAM0", struct.pack("<I", 2)) and head[i+1][0] == b"NAM1"]
                tri = member(tri_path)
                self.assertEqual((hashlib.sha256(model).hexdigest(), hashlib.sha256(tri).hexdigest()), inputs[race, sex])
                _, n, face_count, coords, indices = shape_source(model)
                self.assertEqual(n, 1219 if race == 0x13740 else (1356, 1342)[sex])
                _, table = scan(tri, n, 52, max_vertices=1356)
                tri_indices = struct.unpack_from(f"<{3 * face_count}I", tri, 64 + 12 * n)
                def oriented(indices):
                    triples = zip(*[iter(indices)] * 3)
                    return sorted(min((a, b, c), (b, c, a), (c, a, b)) for a, b, c in triples)
                self.assertEqual(oriented(indices), oriented(tri_indices))
                signs = [[lookup(table, k) for k in pair] for pair in pairs]
                self.assertTrue(all(entry for pair in signs for entry in pair))
                shape = (0, n, 52, struct.pack(f"<{len(coords)}f", *coords), signs)
                # Pass all 18 coefficients directly to the original math fixture.
                # The app's recipient gate remains closed for these races.
                for polarity in (-1, 1):
                    slot = HEADER + "".join(f"{i},{polarity * (-1)**j * (j+1)/32}\n"
                                   for j, i in enumerate(IDS)).encode()
                    stream = self.stream(shape, slot, keys)
                    if polarity == 1:
                        for packed in (0, 1):
                            output = subprocess.check_output([exe, str(packed)] + ([] if sex else ["--male"]),
                                                             input=stream, timeout=30)
                            counts = list(map(int, output.split()))
                            self.assertEqual(len(counts), 37)
                            self.assertTrue(all(0 < count <= n for count in counts))
                    result = subprocess.check_output([exe, "1", "--loaded-face"] + ([] if sex else ["--male"]),
                        input=struct.pack("<I", 0x3ffff) + prior + stream, timeout=30)
                    self.assertGreater(int(result), 0)

    def test_owned_existing_face_full_and_sparse_round_trip(self):
        owned = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        saved = os.environ.get("SKYRIM_TEST_ECE_ESS_LIST")
        if not owned or not saved:
            self.skipTest("Requires the owned Classic lift and copied LE saves")
        root, pairs = self.inputs()
        nord = pinned(root, NORD, *NORD_PIN)
        stock = Path(owned).resolve()
        paths = Path(saved).read_text(encoding="utf-8").splitlines()
        self.assertTrue(0 < len(paths) <= 32)
        starts = []
        for path in paths:
            face = read_save(path)
            self.assertEqual(face.status, "present")
            words = struct.pack("<23I", *face.morph, *face.preset)
            values = struct.unpack_from("<18f", words)
            if all(-1 <= v <= 1 for v in values) and any(values) and words not in starts:
                starts.append(words)
        self.assertTrue(starts, "No non-neutral supported starting face")
        keys = self.addresses(stock, pairs)
        exe = self.build(stock)
        for shape in self.parts(root, pairs):
            stream = self.stream(shape, nord, keys)
            for i, words in enumerate(starts):
                for mask in (0x3FFFF, 0x15555):
                    with self.subTest(part=shape[0], record=i, mask=mask):
                        scripted = struct.pack("<I", mask) + words + stream
                        result = subprocess.run([exe, "1", "--loaded-face"], input=scripted,
                                                capture_output=True, cwd=exe.parent, timeout=30)
                        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))


if __name__ == "__main__":
    unittest.main()
