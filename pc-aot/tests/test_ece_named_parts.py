"""Load each genuine LE part assignment and inspect a signed nostril morph independently."""
import os
from ctypes.util import find_library
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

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
        offset += n + 4
        records.setdefault(name, []).append(any(data[offset:offset+6*vertices]))
        offset += 6*vertices
    assert offset == len(data)
    return (vertices, triangles), records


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

    def test_unknown_or_uninstalled_part(self):
        self.assertEqual(self.run_cases(self.tmp, ["1 1 Meshes/unknown.tri",
            "1 1 Meshes/actors/character/character assets/eyesfemalechargen.tri"]), ["missing", "missing"])

    @unittest.skipUnless(os.getenv("SKYRIM_TEST_ECE_DEFAULT_DATA"), "owned ECE 1.59 required")
    def test_original_full_assignments_and_tampered_source(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = Path(os.environ["SKYRIM_TEST_ECE_DEFAULT_DATA"])
            meshes = next(p for p in source.iterdir() if p.name.lower()=="meshes")
            shutil.copytree(meshes, root/"meshes")
            disk = files_below(root)
            directory = "meshes/charactermakingextender/commontriraces/"
            lines, expected = [], []
            cache = {}
            for group, name in enumerate(("human", "elf", "orc"), 1):
                rows = disk[directory+name+"races_slider.ini"].read_bytes().decode("latin1").splitlines()
                slider = next(parts for row in rows if len(parts := [v.strip() for v in row.split(",")]) == 5
                              and parts[1:3] == ["92", "200"])
                sides = [v.lower() for v in slider[-2:]]
                for row in rows:
                    key, _, rest = row.partition("=")
                    if key.strip().lower() not in ("files", "mfiles"):
                        continue
                    names = [s.strip().replace("\\", "/").lower() for s in rest.split(",")]
                    target = names[0][5:]
                    paths = [target] + [directory+n for n in names[1:]]
                    for p in paths:
                        if p not in cache: cache[p] = read_records(disk[p])
                    shape = cache[target][0]
                    result = []
                    known = 3
                    for sign, side in enumerate(sides):
                        hits = [(s, moved) for p in paths for s, recs in [cache[p]] for moved in recs.get(side, ())]
                        if len(hits)>1 or any(s!=shape for s,_ in hits):
                            known &= ~(1<<sign)
                            result.append(0)
                        else:
                            result.append(int(bool(hits and hits[0][1])))
                    lines.append(f"{group} {int(key.strip().lower()=='files')} {target}")
                    expected.append(f"{known} {result[0]} {result[1]} ok")
            self.assertEqual(len(lines), 202)
            actual = self.run_cases(root, lines)
            self.assertEqual(len(lines), len(actual))
            self.assertEqual([(line,a,e) for line,a,e in zip(lines,actual,expected) if a!=e], [])
            eye = "1 1 meshes/actors/character/character assets/eyesfemalechargen.tri"
            file = disk[directory+"cme_eyesfemale.tri"]
            changed = bytearray(file.read_bytes())
            changed[-1] ^= 1
            file.write_bytes(changed)
            self.assertEqual(self.run_cases(root, [eye]), ["missing"])
            file.unlink()
            self.assertEqual(self.run_cases(root, [eye]), ["missing"])


if __name__ == "__main__":
    unittest.main()
