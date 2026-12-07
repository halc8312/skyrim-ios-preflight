"""Check exact ECE 1.59 winners in a hosted copy of the deployed Data view."""
import os
import mmap
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

from test_mod_ece_face_preview import IDS

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
MESHES = Path("meshes")
CME = MESHES / "CharacterMakingExtender"
COMMON = CME / "CommonTriRaces"
FACE = MESHES / "actors/character/character assets/FemaleHeadCharGen.tri"
RACE = CME / "CME_VanillaRaces.ini"
SLIDERS = COMMON / "HumanRaces_Slider.ini"
MATCH, MISSING, NONDEFAULT, UNREADABLE = range(4)

# These files contain authored marker bytes, which the test's digest callback
# replays. Only the optional private test hashes the actual packaged assets.
MARKERS = {
    FACE: (803424, "39f940fcf6f2b3cb3f9ffefca09e5bc82ea676ec12251e4e61cf1abd5df09475"),
    RACE: (2832, "694fb7b161e4df9857b3139e27c6376c0444a00c3fd42f4d202a9467927c3723"),
    SLIDERS: (31405, "efedb3ae0e1bd7a591b06a0b6316b19ad58ea31029f5df4caa766c3664054ea8"),
    COMMON / "baseHeadFemale.tri": (803424, "acb351463ee77cd7a68cbe227adc651f43490cb42ef405b43e5233a7a57fe57c"),
    COMMON / "CME_HeadFemale.tri": (564171, "0491beb8586d8ac705d7ca246a4890f9f826cb45e8b0382eb7ee2a557b28c312"),
    COMMON / "ECEHeadFemale.tri": (1344402, "0ef14130814522db82ead87331ba017a59b9cd27dafcdacc04bdd06e0a421508"),
    COMMON / "RANs_HeadFemale.tri": (468274, "9282f9667ffde39aba8e758fe1dc8d9e435a6883dccba8d27b38313d8518bd85"),
    COMMON / "femalehead.tri": (323838, "35319e40e7d801ec7d644c3a30db047b93228e4b0f1366c2438e840f6f1e3e47"),
}


@unittest.skipUnless(os.name == "posix", "Requires a POSIX C build toolchain")
class EceProfileTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("C compiler unavailable")
        build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(build.cleanup)
        cls.binary = Path(build.name) / "ece-profile"
        flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-I", PORT]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        geometry = ROOT / "experiments/classic-racemenu-apply"
        subprocess.run([cc, *flags, "-I", geometry, ROOT / "tests/native/test_mod_ece_profile.c",
                        PORT / "mod_ece_profile.c", PORT / "mod_ece_slot.c", geometry / "ece_stock_part_preview.c",
                        geometry / "ece_tri_file.c", "-lm", "-o", cls.binary], check=True, timeout=60)

    def test_reference_selection(self):
        for text, count, expected in (
            ("# SkyrimIOS race: BretonRace\n# SkyrimIOS sex: 0", 0, (1,898,0)),
            ("# SkyrimIOS race: OrcRace\r\n# SkyrimIOS sex: 1", 996, (3,996,0)),
            ("# character race: YgNord\n1, 0.000000", 898, (1,898,0)),
            ("# character race: Nord\n1, 1", 0, (1,996,1)),
            ("# character race: Dark Elf\n1, 0", 0, (2,898,0)),
            ("12, 0.5", 0, (1,996,1)), ("# SkyrimIOS race: NordRace", 0, (0,0,0)),
            ("1, 1\n-800, 996", 996, (1,996,0)),
            ("# SkyrimIOS race: ArgonianRace\n# SkyrimIOS sex: 0", 0, (0,0,0)),
            ("# SkyrimIOS race: unknown\n# SkyrimIOS sex: 0", 898, (0,0,0)),
            ("# character race: Nord", 0, (1,996,1)),
            ("# SkyrimIOS race: ImperialRaceVampire\n# SkyrimIOS sex: 1", 996, (1,996,0)),
            ("# character race: Nord\n1, 1\n-800, 999", 0, (0,0,0)),
            ("# SkyrimIOS race: YgNordRace\n# SkyrimIOS sex: 0", 0, (1,898,0)),
            ("# character race: Nord\n# SkyrimIOS race: BretonRace\n1, 1", 0, (0,0,0)),
            ("# character race: YgNord\n1, 1", 898, (0,0,0)),
            ("# SkyrimIOS race: NordRace\n# SkyrimIOS sex: 1\n1, 0", 996, (0,0,0)),
        ):
            with self.subTest(text=text, count=count):
                raw = subprocess.check_output([self.binary, "select", text, str(count)])
                self.assertEqual(tuple(map(int, raw.split())), expected)

    def test_owned_reference_for_both_sexes_and_supported_race_groups(self):
        data = os.getenv("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not data:
            self.skipTest("owner's default ECE 1.59 Data files required")
        # Non-human live application uses the same 18 signed morphs as
        # the authenticated human table. Other slider IDs can differ.
        tables = []
        for group in ("Human", "Elf", "Orc"):
            ini = self.release_file(Path(data), COMMON / f"{group}Races_Slider.ini")
            table = {}
            for row in ini.read_text(encoding="utf-8-sig").splitlines():
                cols = [s.strip() for s in row.split("#")[0].split(";")[0].split(",")]
                if len(cols) == 5 and cols[1] in map(str, IDS):
                    key = int(cols[1])
                    self.assertEqual(cols[2], "200")
                    self.assertEqual(table.setdefault(key, cols[3:]), cols[3:])
            self.assertEqual(set(table), set(IDS))
            tables.append(table)
        self.assertEqual(tables[0], tables[1])
        self.assertEqual(tables[0], tables[2])
        for race in ("Nord", "Breton", "Imperial", "Redguard", "YgNord", "Dark Elf", "High Elf", "Wood Elf", "Orc"):
            for sex, vertices in ((0,898), (1,996)):
                with self.subTest(race=race, sex=sex):
                    subprocess.run([self.binary, data, "reference", sys.executable,
                                    f"# character race: {race}\n1, {sex}", str(vertices)], check=True)

    def race_parts(self, path, groups=(b"RACE", b"HDPT")):
        records = {}
        with open(path, "rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
            p = 0
            while p < len(data):
                kind, size = struct.unpack_from("<4sI", data, p)
                if kind != b"GRUP":
                    p += 24 + size
                    continue
                end = p + size
                self.assertTrue(p + 24 <= end <= len(data))
                if data[p+8:p+12] not in groups:
                    p = end
                    continue
                p += 24
                while p < end:
                    kind, length, flags, form = struct.unpack_from("<4sIII", data, p)
                    block = data[p+24:p+24+length]
                    p += 24 + length
                    if flags & 0x40000:
                        block = zlib.decompress(block[4:])
                    sub = 0
                    rows = []
                    while sub < len(block):
                        tag, n = struct.unpack_from("<4sH", block, sub)
                        sub += 6
                        rows.append((tag, block[sub:sub+n]))
                        sub += n
                    self.assertEqual(sub, len(block))
                    records[form] = kind, rows
                self.assertEqual(p, end)
        return records

    def test_owned_matching_race_head_parts(self):
        path = os.getenv("SKYRIM_TEST_SKYRIM_ESM")
        if not path:
            self.skipTest("owner's Skyrim LE master required")
        records = self.race_parts(path)
        verified = 0
        for form, (kind, rows) in records.items():
            if kind != b"RACE":
                continue
            for sex, head_nif, tri in ((0, b"malehead", b"MaleHeadCustomizations.tri"),
                                      (1, b"femalehead", b"FemaleHeadCharGen.tri")):
                selected = int(subprocess.check_output([self.binary, "head", str(form), str(sex)]))
                if not selected:
                    continue
                self.assertEqual(records[selected][0], b"HDPT")
                side = None
                heads = []
                for tag, value in rows:
                    if tag in (b"MNAM", b"FNAM"):
                        side = tag
                    if tag == b"HEAD" and side == (b"FNAM" if sex else b"MNAM"):
                        part = int.from_bytes(value, "little")
                        if dict(records[part][1]).get(b"PNAM") == struct.pack("<I", 1):
                            heads.append(part)
                self.assertEqual(heads, [selected])
                head = records[selected][1]
                prefix = b"actors\\character\\character assets\\"
                self.assertEqual(dict(head)[b"MODL"].lower(), prefix + head_nif + b".nif\0")
                tri_paths = [head[j+1][1].lower() for j, item in enumerate(head)
                             if item == (b"NAM0", struct.pack("<I", 2)) and head[j+1][0] == b"NAM1"]
                self.assertEqual(tri_paths, [prefix + tri.lower() + b"\0"])
                verified += 1
        self.assertEqual(verified, 32)

    @unittest.skipUnless(os.getenv("SKYRIM_TEST_SKYRIM_ESM"), "owner's original Skyrim.esm required")
    def test_excluded_beasts_have_distinct_head_and_chargen_assets(self):
        records = self.race_parts(os.environ["SKYRIM_TEST_SKYRIM_ESM"])
        for race, label in ((0x13740, "argonian"), (0x13745, "khajiit")):
            rows = records[race][1]
            for sex, prefix in enumerate(("male", "female")):
                active = None
                head = []
                for tag, value in rows:
                    if tag in (b"MNAM", b"FNAM"):
                        active = tag
                    if tag == b"HEAD" and active == (b"MNAM", b"FNAM")[sex]:
                        part = records[int.from_bytes(value, "little")][1]
                        if dict(part).get(b"PNAM") == struct.pack("<I", 1):
                            head.append(part)
                            if race == 0x13740 and sex == 1:
                                self.assertEqual(int.from_bytes(value, "little"), 0x51613)
                self.assertEqual(len(head), 1)
                stem = (prefix + "head" + label).encode()
                self.assertTrue(dict(head[0])[b"MODL"].lower().endswith(stem + b".nif\0"))
                self.assertEqual([head[0][i+1][1].lower().split(b"\\")[-1] for i, row in enumerate(head[0])
                                  if row == (b"NAM0", struct.pack("<I", 2))], [stem + b"chargen.tri\0"])
                self.assertEqual(int(subprocess.check_output([self.binary, "head", str(race), str(sex)])), 0)

    def test_owned_optional_ygnord_head_and_paths(self):
        source = os.getenv("SKYRIM_TEST_ECE_YGNORD_ESP")
        if not source:
            self.skipTest("owner's ECE 1.59 optional ygNord ESP required")
        records = self.race_parts(source)
        for race in (0x04002894, 0x040038bb):
            kind, rows = records[race]
            self.assertEqual(kind, b"RACE")
            for sex, side, model, tri in ((0,b"MNAM",b"malehead",b"maleheadcustomizations"),
                                          (1,b"FNAM",b"femalehead",b"femaleheadchargen")):
                active = False
                found = []
                selected = int(subprocess.check_output([self.binary, "head", str(race), str(sex)]))
                for tag, value in rows:
                    if tag in (b"MNAM", b"FNAM"):
                        active = tag == side
                    if active and tag == b"HEAD":
                        found.append(int.from_bytes(value, "little"))
                self.assertIn(selected, found)
                part = records[selected][1]
                self.assertEqual(dict(part)[b"PNAM"], struct.pack("<I",1))
                self.assertEqual(dict(part)[b"MODL"].replace(b"\\",b"/").lower(),
                                 b"actors/character/ygnord/"+model+b".nif\0")
                self.assertEqual([part[j+1][1].replace(b"\\",b"/").lower() for j,e in enumerate(part)
                                  if e==(b"NAM0",struct.pack("<I",2))],
                                 [b"actors/character/character assets/"+tri+b".tri\0"])

    def setUp(self):
        view = tempfile.TemporaryDirectory()
        self.addCleanup(view.cleanup)
        self.data = Path(view.name)
        for relative, (size, digest) in MARKERS.items():
            path = self.data / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("wb") as stream:
                stream.write(bytes.fromhex(digest))
                stream.truncate(size)

    def checked(self, data=None):
        command = [self.binary, self.data, "replay"] if data is None else [self.binary, data, "sha256", sys.executable]
        return tuple(map(int, subprocess.check_output(command, text=True, timeout=10).split()))

    def preview(self, root=None, *, real=False, refuse_second=False):
        command = [self.binary, root or self.data]
        if real:
            command.extend(["preview-sha256", sys.executable])
        else:
            command.append("preview-refuse-second" if refuse_second else "preview-replay")
        return tuple(map(int, subprocess.check_output(command, text=True, timeout=10).split()))

    def release_file(self, root, relative):
        source = root
        for component in relative.parts:
            candidates = [p for p in source.iterdir() if p.name.lower() == component.lower()]
            self.assertEqual(len(candidates), 1)
            source = candidates[0]
        return source

    def test_preview_returns_both_authenticated_buffers(self):
        # The C driver checks the consumed buffers and lengths against those
        # presented to the digest callback, even when filenames differ in case.
        ini = self.data / SLIDERS
        ini.rename(ini.with_name(ini.name.lower()))
        self.assertEqual(self.preview(), (MATCH, 2, MARKERS[SLIDERS][0], MARKERS[FACE][0]))
        self.assertEqual(self.preview(refuse_second=True), (UNREADABLE, 2, 0, 0))

    def test_preview_missing_ini_or_bad_head_never_exposes_partial_assets(self):
        head = self.data / FACE
        with head.open("r+b") as stream:
            stream.write(b"wrong same-length head")
        self.assertEqual(self.preview(), (NONDEFAULT, 2, 0, 0))
        head.write_bytes(b"truncated")
        self.assertEqual(self.preview(), (NONDEFAULT, 1, 0, 0))
        head.unlink()
        self.assertEqual(self.preview(), (MISSING, 1, 0, 0))
        ini = self.data / SLIDERS
        ini.unlink()
        self.assertEqual(self.preview(), (MISSING, 0, 0, 0))
        ini.symlink_to(head)
        self.assertEqual(self.preview(), (UNREADABLE, 0, 0, 0))

    def test_preview_reads_exact_pinned_bytes_and_rejects_a_changed_last_byte(self):
        directory = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not directory:
            self.skipTest("owner's default ECE 1.59 Data files required")
        root = Path(directory)
        expected = (MATCH, 2, MARKERS[SLIDERS][0], MARKERS[FACE][0])
        self.assertEqual(self.preview(root, real=True), expected)
        for relative in (FACE, SLIDERS):
            shutil.copyfile(self.release_file(root, relative), self.data / relative)
        self.assertEqual(self.preview(real=True), expected)
        for relative, checked in ((FACE, 2), (SLIDERS, 1)):
            with (self.data / relative).open("r+b") as copy:
                copy.seek(-1, os.SEEK_END)
                last = copy.read(1)
                copy.seek(-1, os.SEEK_END)
                copy.write(bytes([last[0] ^ 1]))
            self.assertEqual(self.preview(real=True), (NONDEFAULT, checked, 0, 0))

    def test_default_files_and_case_variations(self):
        self.assertEqual(self.checked(), (MATCH, len(MARKERS)))
        (self.data / FACE).rename(self.data / FACE.with_name(FACE.name.lower()))
        (self.data / COMMON).rename(self.data / COMMON.with_name("commontriraces"))
        self.assertEqual(self.checked(), (MATCH, len(MARKERS)))

    def test_missing_effective_winner(self):
        (self.data / FACE).unlink()
        self.assertEqual(self.checked(), (MISSING, 0))

    def test_refuses_wrong_tri_even_with_expected_length(self):
        path = self.data / FACE
        with path.open("r+b") as stream:
            stream.write(b"other same-length TRI winner")
        self.assertEqual(self.checked(), (NONDEFAULT, 1))
        path.write_bytes(b"shorter TRI")
        self.assertEqual(self.checked(), (NONDEFAULT, 0))

    def test_refuses_modified_configuration_or_added_slider_scale(self):
        path = self.data / SLIDERS
        with path.open("r+b") as stream:
            stream.write(b"other same-length slider configurations")
        self.assertEqual(self.checked(), (NONDEFAULT, 3))
        (self.data / CME / "sLiDeRsCaLe.InI").write_bytes(b"SliderScale=2")
        self.assertEqual(self.checked(), (NONDEFAULT, 1))

    def test_refuses_additional_race_ini_and_alternate_source_tri(self):
        extra = self.data / CME / "CME_OtherRaces.INI"
        extra.write_bytes(b"EDID = NordRace")
        self.assertEqual(self.checked(), (NONDEFAULT, 1))
        extra.unlink()
        (self.data / COMMON / "ECEHeadFemale.tri").write_bytes(b"alternate morph source")
        self.assertEqual(self.checked(), (NONDEFAULT, 5))

    def test_refuses_linked_asset_or_directory(self):
        path = self.data / FACE
        original = path.with_name("actual.tri")
        path.rename(original)
        path.symlink_to(original)
        self.assertEqual(self.checked(), (UNREADABLE, 0))
        path.unlink()
        original.rename(path)
        directory = self.data / CME
        original = directory.with_name("other")
        directory.rename(original)
        directory.symlink_to(original, target_is_directory=True)
        self.assertEqual(self.checked(), (UNREADABLE, 1))

    def test_refuses_case_ambiguous_winner(self):
        path = self.data / FACE
        other = path.with_name(path.name.lower())
        if other.exists():
            self.skipTest("Case-insensitive test directory")
        other.write_bytes(b"conflicting loose file")
        self.assertEqual(self.checked(), (UNREADABLE, 0))

    def test_prepared_skydream_reads_the_qualified_tri(self):
        from test_directory_index import kernel_file_fixture
        with tempfile.TemporaryDirectory(prefix="ece-tri-read-") as folder:
            root = Path(folder)
            data = root / "Data"
            shutil.copytree(self.data, data)
            shutil.copyfile(data / FACE, data / "other.tri")
            with (data / FACE.with_name("EyesFemaleCharGen.tri")).open("wb") as eye:
                eye.write(bytes.fromhex("1647decdc667dd725bf75af0561be570591181afc843203a96c6a2de66e815d7"))
                eye.truncate(48571)
            digest = bytes.fromhex("01e4816a1ea6c5bcb6a4c3bf62c9cdca6574600ddc441b95341b4942df3bdf03")
            (data / "Effect.pex").write_bytes(digest + b"\0" * (5875 - len(digest)))
            (data / "OtherEffect.pex").write_bytes(b"\0" * 5875)
            binary = kernel_file_fixture(root, ece_witness=True)
            entry = r"Data\meshes\Actors\Character\Character Assets\FemaleHeadCharGen.tri"
            completed = subprocess.run([binary, root, entry], capture_output=True, check=True, timeout=30)
            self.assertEqual(completed.stdout, (self.data / FACE).read_bytes())
            lines = [line for line in completed.stderr.decode().splitlines() if line.startswith("IOS_ECE_TRI")]
            self.assertEqual(lines, [
                "IOS_ECE_TRI schema=1 source=1 parsed=1",
                "IOS_ECE_TRI schema=1 source=2 parsed=1",
                "IOS_ECE_TRI schema=1 source=0 parsed=0",
                "IOS_ECE_TRI schema=1 source=0 parsed=1",
            ])
            nose = [line for line in completed.stderr.decode().splitlines() if line.startswith("IOS_ECE_NOSE")]
            self.assertEqual(nose, [
                "IOS_ECE_NOSE schema=1 female_nord=1 head=1 geometry=1 path=1 fresh=1 record=1",
                "IOS_ECE_NOSE schema=1 female_nord=1 head=1 geometry=1 path=1 fresh=0 record=1",
            ])
            cache = [line for line in completed.stderr.decode().splitlines() if line.startswith("IOS_ECE_CACHE")]
            self.assertEqual(cache, ["IOS_ECE_CACHE schema=1 verified=0", "IOS_ECE_CACHE schema=1 verified=1"])
            probe = subprocess.run([binary, root, entry], capture_output=True, check=True, timeout=30,
                                   env={**os.environ, "SKYRIM_TEST_ARGONIAN_PHASES": "1"})
            case = None
            argonian = []
            members = []
            for line in probe.stderr.decode().splitlines():
                if line.startswith("TEST_ARGONIAN case="):
                    case = int(line.split("=")[1])
                elif line.startswith("IOS_ECE_ARGONIAN "):
                    argonian.append((case, line))
                elif line.startswith("IOS_ECE_ARGONIAN_MEMBER "):
                    members.append((case, line))
            self.assertEqual(argonian, [
                (i, "IOS_ECE_ARGONIAN schema=1 " + fields) for i, fields in enumerate((
                    "stream=archive entry=1", "stream=none entry=1", "stream=loose entry=1",
                    "stream=other entry=1", "stream=none entry=0"), start=6)])
            self.assertEqual(members, [(i, "IOS_ECE_ARGONIAN_MEMBER schema=1 layout=" + state)
                                       for i, state in ((12, "unknown"), (19, "different"), (21, "matches"))])
            heels = [line for line in completed.stderr.decode().splitlines() if line.startswith("IOS_CLASSIC_HIGHHEEL_PEX")]
            self.assertEqual(heels, [
                "IOS_CLASSIC_HIGHHEEL_PEX schema=1 phase=0 verified=0",
                "IOS_CLASSIC_HIGHHEEL_PEX schema=1 phase=0 verified=1",
                "IOS_CLASSIC_HIGHHEEL_PEX schema=1 phase=1 verified=1",
            ])

    def test_private_owned_default_and_modified_effective_tri(self):
        private = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not private:
            self.skipTest("Set SKYRIM_TEST_ECE_DEFAULT_DATA to the private Data contents from ECE 1.59 00 Main.")
        root = Path(private)
        self.assertEqual(self.checked(root), (MATCH, len(MARKERS)))
        for path in MARKERS:
            target = self.data / path
            # Preserve the release member's original spelling for private staged input.
            shutil.copyfile(self.release_file(root, path), target)
        self.assertEqual(self.checked(self.data), (MATCH, len(MARKERS)))
        with (self.data / FACE).open("r+b") as stream:
            stream.seek(-1, os.SEEK_END)
            last = stream.read(1)
            stream.seek(-1, os.SEEK_END)
            stream.write(bytes([last[0] ^ 1]))
        self.assertEqual(self.checked(self.data), (NONDEFAULT, 1))


if __name__ == "__main__":
    unittest.main()
