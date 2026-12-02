"""Compare the original Classic vertex path with ECE prediction on owned data."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from stage_slider import function_span
from test_racemenu_apply import face_morph_sources
from test_ece_head_preflight import HERE, PORT, ROOT, UNITS as BASE, validate_generation

sys.path.insert(0, str(ROOT / "tests"))
from test_mod_ece_part import ASSETS, PARTS


UNITS = {
    **BASE,
    "exe_09.c": ("316b04f74d5c93286c8e602565e6807f2880602846dfa6a5e5642c4a7590bc2e", ("43B790",)),
    "exe_12.c": ("c3043212335f627e2674517e7610619355eef51fd376297c4e2563413f1dbb34", ("451000",)),
    "exe_55.c": ("7c6f3a9e0937884e5f6950b11baa533e2aab0b4703188fdbb93f31e98678c172", ("55B970",)),
    "exe_101.c": ("8ec90cddea6c81f16123a5f9fbc7ae7f9059295712fac1383565ce2abdeb697b", ("678A80", "678B10")),
    "exe_259.c": ("842247dde6c84c461377e75ba002b3b7dc1779bd33524489176820c9477b02f0", ("A4BC20", "A4C220")),
    "exe_260.c": ("9d9ae9b0e211456c682c9bcc78f4ae7d5a95a6f9f4f9940157cab79e21e03c73", ("A50950", "A50AC0")),
    "exe_276.c": ("8aa6fb0986cb60f615cdecf9dd49545f400da8091c5449fbb51c6010caf0b116", ("AB45F0",)),
    "exe_278.c": ("759448551ea37dfa631e32d22a679403103025fa99482b3f0f7178b18f5ab2fe", ("AC2790",)),
}
for unit, more in (("exe_67.c", ("5A4070", "5A5B70", "5A6C80")),
                   ("exe_68.c", ("5A7170", "5A73A0", "5A75F0")),
                   ("exe_185.c", ("87EDF0",)),
                   ("exe_285.c", ("AEDE90", "AEDF80", "AEF400"))):
    pin, addresses = UNITS[unit]
    UNITS[unit] = pin, addresses + more


def fixture_sources(gen):
    result = bytearray(b'#include "funcs_exe.h"\n#include "lift_prelude.h"\n')
    for name, (pin, addresses) in UNITS.items():
        source = (gen / name).read_bytes()
        if hashlib.sha256(source).hexdigest() != pin:
            raise ValueError(f"Expected reviewed original Classic lift for {name}")
        for address in addresses:
            start, end = function_span(source, address)
            result.extend(source[start:end])
    result.extend(face_morph_sources(gen, include_setter=False))
    return result


class EceNoseVertexTests(unittest.TestCase):
    def read_part(self, source, spec):
        name, length, pin, (n, count, up, down) = spec
        for component in (ASSETS / name).parts:
            source, = [p for p in source.iterdir() if p.name.lower() == component.lower()]
            self.assertFalse(source.is_symlink())
        data = source.read_bytes()
        self.assertEqual(len(data), length)
        self.assertEqual(hashlib.sha256(data).hexdigest(), pin)
        magic, vertices, faces, q, x, y, uv, flags, records, *rest = struct.unpack_from("<8s14I", data)
        self.assertEqual((magic, vertices, q, x, y, flags, records, *rest),
                         (b"FRTRI003", n, 0, 0, 0, 1, count, *([0] * 6)))
        # Send the identities, two signed input vectors and base vertices
        # directly to the local fixture without writing an asset copy.
        off = 64 + n * 12 + faces * 24 + uv * 8
        inputs = bytearray()
        for index in range(count):
            size, = struct.unpack_from("<I", data, off)
            off += 4
            self.assertTrue(1 < size <= 256 and off + size + 4 + 6 * n <= len(data))
            self.assertEqual(data[off + size - 1], 0)
            key = data[off:off + size - 1].decode("ascii").lower()
            self.assertNotIn("\0", key)
            tag = {"nosedown": 1, "noseup": 2}.get(key, 0)
            self.assertEqual(tag, 1 if index == down else 2 if index == up else 0)
            inputs.append(tag)
            off += size
            if tag:
                inputs.extend(data[off:off + 4 + 6 * n])
            off += 4 + 6 * n
        self.assertEqual(off, len(data))
        return bytes(inputs) + data[64:64 + n * 12]

    def test_stock_vertices(self):
        owner = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        data = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        compiler = shutil.which(os.environ.get("CC", "cc"))
        if not owner or not data or not compiler:
            self.skipTest("Requires the owned Classic lift, ECE default assets and a host compiler")
        generation = Path(owner).resolve()
        state = json.loads((generation / "generation.json").read_text(encoding="utf-8"))
        validate_generation(state)
        self.assertEqual(state["mode"], "original-guest-bodies")
        self.assertIs(state["generation_finished"], True)
        self.assertIs(state["inputs_unchanged"], True)
        self.assertIs(state["fixed_native_replacements"], False)
        # Confirm the guest constants and selector names used by the host fixture.
        candidate = Path(state["candidate"]).read_bytes()
        self.assertEqual(hashlib.sha256(candidate).hexdigest(), state["candidate_sha256"])
        self.assertEqual(struct.unpack_from("<3I", candidate, 0xE573B4), (2, 0x10A53D4, 0x10A53CC))
        self.assertEqual(candidate[0xCA3BCC:0xCA3BDD], b"NoseUp\0\0NoseDown\0")
        for offset, value in ((0xC76214, -1.0), (0xC78B04, float.fromhex("0x1.fffffep+127")),
                              (0xD81944, 0.01)):
            self.assertEqual(candidate[offset:offset + 4], struct.pack("<f", value))

        private = ROOT / "private"
        if private.resolve() != private:
            raise ValueError("Generated sources must stay in private/")
        private.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="ece-nose-vertices-", dir=private) as tmp:
            directory = Path(tmp)
            entry = directory / "vertices.c"
            (directory / "vertices.inc").write_bytes(fixture_sources(generation / "gen"))
            entry.write_text("#include <vertices.inc>\n", encoding="ascii")
            binary = directory / ("vertices.exe" if os.name == "nt" else "vertices")
            flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-ffp-contract=off"]
            if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
                flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
                if sys.platform.startswith("linux"):
                    flags += ["-fno-pie", "-no-pie"]
            subprocess.run([compiler, *flags, "-I", PORT, "-isystem", directory,
                            "-isystem", generation / "gen", "-isystem", generation / "source/runtime",
                            entry, HERE / "test_ece_nose_vertices.c", HERE / "ece_nose_preview.c",
                            "-DECE_TEST_MORPH_TRANSFER", HERE / "test_face_morph_save.c",
                            "-I", PORT, PORT / "mod_ece_slot.c",
                            "-lm", "-o", binary], cwd=directory, env={**os.environ, "TMPDIR": tmp},
                           check=True, timeout=90)
            presets = []
            if release := os.environ.get("SKYRIM_TEST_ECE_RELEASE_PRESETS"):
                for name in ("Nordpreset1.slot", "ygNordpreset1.slot", "ygNordpreset2.slot"):
                    slot, = Path(release).rglob(name)
                    self.assertFalse(slot.is_symlink())
                    presets.append(slot.resolve())
            kept = {1: 188, 2: 0, 3: 0, 4: 2, 5: 70, 6: 79}
            for part, spec in PARTS.items():
                inputs = self.read_part(Path(data), spec)
                n, count, up, _ = spec[3]
                for packed in (1, 0):
                    with self.subTest(part=spec[0], packed=packed):
                        result = subprocess.run([binary, str(n), str(count), str(packed), *presets], input=inputs,
                                                cwd=directory, capture_output=True, timeout=30)
                        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))
                        dn_count, up_count, rounded = (int(v) for v in result.stdout.split())
                        expected = kept[part] if packed else n if up >= 0 else 0
                        self.assertEqual((dn_count, up_count), (expected, expected))
                        if part == 1:
                            self.assertGreater(rounded, 0)
                        if not expected:
                            self.assertEqual(rounded, 0)


if __name__ == "__main__":
    unittest.main()
