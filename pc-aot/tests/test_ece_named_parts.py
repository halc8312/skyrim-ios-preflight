"""Load each genuine LE part assignment and inspect a signed slider records independently."""
from hashlib import sha256
import os
from ctypes.util import find_library
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
CORE = ROOT / "experiments/classic-racemenu-apply"


def files_below(path):
    return {p.relative_to(path).as_posix().lower(): p for p in path.rglob("*") if p.is_file()}


def read_records(path):
    data = path.read_bytes()
    vertices, faces, _, _, _, uvs, _, count = struct.unpack_from("<8I", data, 8)
    triangles = data[64 + 12*vertices:64 + 12*vertices + 12*faces]
    offset = 64 + 12*vertices + 24*faces + 8*uvs
    records = {}
    for _ in range(count):
        n, = struct.unpack_from("<I", data, offset)
        offset += 4
        name = data[offset:offset+n-1].decode("ascii").lower()
        scale, = struct.unpack_from("<f", data, offset+n)
        offset += n + 4
        records.setdefault(name, []).append(scale != 0 and any(data[offset:offset+6*vertices]))
        offset += 6*vertices
    assert offset == len(data)
    return (vertices, triangles), records


# Eighteen original engine face fields are handled by the stock slider path.
STOCK = {12, 13, 14, 15, 16, 17, 18, 28, 29, 30, 35, 36, 37, 39, 40, 41, 42, 43}


def expected_banks(root):
    disk = files_below(root)
    directory = "meshes/charactermakingextender/commontriraces/"
    cache = {}
    cases, possible = [], {}
    for group, name in enumerate(("human", "elf", "orc"), 1):
        rows = [s.strip() for s in disk[directory+name+"races_slider.ini"].read_bytes().decode("latin1").splitlines()
                if s.strip() and not s.lstrip().startswith(("#", ";"))]
        for female in (0, 1):
            definitions = {}
            ids = set()
            for row in rows:
                cells = [s.strip() for s in row.split(",")]
                if len(cells) != 5 or cells[2] not in ("0", "100", "200"): continue
                label, id_, family, neg, pos = cells
                id_ = int(id_)
                if id_ in STOCK: continue
                ids.add(id_)
                if family != "200" and family != ("0" if female else "100"): continue
                definitions.setdefault(id_, []).append((label, neg.lower(), pos.lower()))
            assert len(ids) == 106
            possible[group, female] = {id_: 0 for id_ in sorted(ids)}
            for row in rows:
                key, sep, spec = row.partition("=")
                if not sep or key.strip().lower() != ("files" if female else "mfiles"): continue
                names = [s.strip().replace(chr(92), "/").lower() for s in spec.split(",")]
                target = names[0][5:]
                paths = [target] + [directory+n for n in names[1:]]
                for path in paths:
                    if path not in cache: cache[path] = read_records(disk[path])
                expected = {}
                for id_ in sorted(ids):
                    aliases = definitions.get(id_, ())
                    known = moving = 0
                    for sign in (0, 1):
                        if not aliases: continue
                        assert len({a[0] for a in aliases}) == 1
                        side = aliases[0][1+sign]
                        hits = [] if side=="nomorph" else [(shape, moved) for p in paths
                            for shape, records in [cache[p]] for moved in records.get(side, ())]
                        if len(hits)>1 or any(shape != cache[target][0] for shape, _ in hits): continue
                        known |= 1 << sign
                        if hits and hits[0][1]:
                            moving |= 1 << sign
                    possible[group, female][id_] |= moving
                    expected[id_] = (aliases[0][0] if aliases else "", known, moving)
                cases.append((group, female, target, expected))
    return cases, possible


@unittest.skipUnless(os.name == "posix", "POSIX profile directories")
class NamedPartTests(unittest.TestCase):
    maxDiff = None
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.tmp = Path(tmp.name)
        cls.exe = cls.tmp / "named-parts"
        cc = os.getenv("CC", "cc")
        flags = ["-O2", "-std=c11", "-Wall", "-Wextra", "-Werror"]
        if os.getenv("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
        sources = [PORT / (n + ".c") for n in ("mod_ece_profile", "mod_ece_named_parts")]
        sources += [CORE / (n + ".c") for n in ("ece_extra_preview", "ece_tri_file", "ece_quest_face", "ece_slot_vertices")]
        crypto = []
        if sys.platform != "darwin":
            library = find_library("crypto")
            if not library: raise unittest.SkipTest("system SHA-256 library unavailable")
            crypto = ["-l:" + library]
        subprocess.run([cc, *flags, "-I", PORT, "-I", CORE, ROOT / "tests/native/test_ece_named_parts.c",
                        *sources, "-lm", *crypto, "-o", cls.exe], check=True)

    def run_cases(self, directory, lines):
        out = subprocess.run([self.exe, directory], input="\n".join(lines)+"\n", text=True,
                             capture_output=True, check=True, timeout=180)
        return out.stdout.splitlines()

    def test_authored_sex_scope_aliases_and_explicit_zero(self):
        sys.path.insert(0, str(CORE))
        try:
            from test_ece_extra_preview import tri
        finally:
            sys.path.remove(str(CORE))
        path = self.tmp / "authored.tri"
        # Even an actual, nonzero record called NoMorph must stay unused.
        path.write_bytes(tri(("Left", "Right", "NoMorph")))
        subprocess.run([self.exe, "--fixture", path], check=True, timeout=10)

    def test_unknown_or_uninstalled_part(self):
        self.assertEqual(self.run_cases(self.tmp, ["1 1 Meshes/unknown.tri",
            "1 1 Meshes/actors/character/character assets/eyesfemalechargen.tri"]), ["missing", "missing"])

    @unittest.skipUnless(os.getenv("SKYRIM_TEST_ECE_DEFAULT_DATA") and shutil.which("objdump"),
                         "owned LE ECE 1.59 and GNU objdump required")
    def test_shipped_duplicate_lookup_and_menu_serialize_one_value(self):
        from test_mod_ece_slot import action_body, instructions, pushed_pool_names

        disk = files_below(Path(os.environ["SKYRIM_TEST_ECE_DEFAULT_DATA"]))
        dll = disk["skse/plugins/charactermakingextender_plugin.dll"]
        self.assertEqual(sha256(dll.read_bytes()).hexdigest(),
                         "27522cfe66f2e404c505cd43c79aa618e27ef73221a8e38e17243244f4d038a2")
        # Existing descriptor ID and sex must match. A same-label alias merges
        # only its category mask into the earlier record; the later type = 99.
        stage = instructions("objdump", dll, 0x1000e893, 0x1000e9b2)
        for address, op in ((0x1000e8d5, "cmp edx,dword ptr [ebp+0x20]"), (0x1000e8d8, "jne 0x1000e913"),
                (0x1000e90a, "cmp ecx,dword ptr [eax+esi*1+0xc0]"), (0x1000e911, "je 0x1000e981"),
                (0x1000e991, "call 0x10023900"), (0x1000e998, "je 0x1000eeb6"),
                (0x1000e99e, "call 0x10018fd0"), (0x1000e9a3, "mov ecx,dword ptr [ebp+0x24]"),
                (0x1000e9a6, "add eax,0x24"), (0x1000e9a9, "or dword ptr [eax],ecx"),
                (0x1000e9ab, "mov dword ptr [ebp+0x70],0x63")):
            self.assertEqual(stage[address], op)
        lookup = instructions("objdump", dll, 0x10004146, 0x100041f0)
        self.assertEqual(lookup[0x1000417e], "cmp dword ptr [edx+ebx*1+0x70],0x63")
        self.assertEqual(lookup[0x10004183], "je 0x100041b6")
        self.assertEqual(lookup[0x100041b4], "jne 0x100041e9")
        # Shipped GFx skips type 99 before appending the row to entryList. The
        # quest exporter emits one uniqueID and one position per remaining row.
        gfx = disk["interface/exported/racesex_menu.gfx"].read_bytes()
        self.assertEqual(sha256(gfx).hexdigest(),"d53811b1c2c5a5b12a10742eb473867e2333113e8cd52e7434a8ddeca74d226d")
        code = zlib.decompress(gfx[8:])
        pool = action_body(code, 0x73ec0, 0x88)[2:].split(bytes(1))
        for address, key in ((0x7a5d8,b"type"),(0x7a779,b"entryList"),(0x7a77f,b"push"),
                             (0x7f560,b"uniqueID"),(0x7f589,b"position")):
            self.assertIn(key, pushed_pool_names(action_body(code,address,0x96),pool))
        self.assertEqual(action_body(code,0x7a5df,0x96), bytes([7])+struct.pack("<i",99))
        self.assertEqual(code[0x7a5e7:0x7a5ea], bytes([0x49,0x12,0x12]))  # Equals2, Not, Not
        self.assertEqual(0x7a5ef+struct.unpack("<h",action_body(code,0x7a5ea,0x9d))[0], 0x7a786)
        self.assertEqual(code[0x7a784:0x7a786],bytes([0x52,0x17]))  # CallMethod, Pop
        # Two distributed ygNord presets each contain the shared ID only once.
        for name in ("ygnordpreset1.slot","ygnordpreset2.slot"):
            path = "meshes/charactermakingextender/presets/"+name
            values = [row.split(",")[1].strip() for row in disk[path].read_text().splitlines() if row.startswith("907,")]
            self.assertEqual(values, ["0.000000"])

    @unittest.skipUnless(os.getenv("SKYRIM_TEST_ECE_DEFAULT_DATA"), "owned ECE 1.59 required")
    def test_original_full_assignments_and_tampered_source(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = Path(os.environ["SKYRIM_TEST_ECE_DEFAULT_DATA"])
            meshes = next(p for p in source.iterdir() if p.name.lower()=="meshes")
            shutil.copytree(meshes, root/"meshes")
            cases, possible = expected_banks(root)
            self.assertEqual(len(cases), 202)
            lines = [f"{group} {female} {path}" for group, female, path, _ in cases]
            for actual, (group, female, path, expected) in zip(self.run_cases(root, lines), cases, strict=True):
                parsed = {}
                for row in actual.split(";"):
                    id_, label, known, moved, potential = row.split("|")
                    parsed[int(id_)] = (label, int(known), int(moved), int(potential))
                wanted = {id_: (*values, possible[group, female][id_]) for id_, values in expected.items()}
                self.assertEqual(parsed, wanted, (group, female, path))
            eye = "1 1 meshes/actors/character/character assets/eyesfemalechargen.tri"
            disk = files_below(root)
            directory = "meshes/charactermakingextender/commontriraces/"
            file = disk[directory+"cme_eyesfemale.tri"]
            changed = bytearray(file.read_bytes())
            changed[-1] ^= 1
            file.write_bytes(changed)
            self.assertEqual(self.run_cases(root, [eye]), ["missing"])
            file.unlink()
            self.assertEqual(self.run_cases(root, [eye]), ["missing"])


if __name__ == "__main__":
    unittest.main()
