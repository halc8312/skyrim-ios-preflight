"""Check an owned ECE head's NoseType33 with the original Classic part visitor.

Only the pinned lift and loose TRI enter the probe. The copied runtime record
uses authored sparse offsets, not a port of ECE's complete Windows merge.
"""
# SPDX-License-Identifier: GPL-3.0-only
from fractions import Fraction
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

from test_ece_nose_vertices import HERE, PORT, ROOT, PARTS, ASSETS, fixture_sources, validate_generation
from stage_slider import function_span


def part_input(data, sparse=None):
    """Use known on-disk ordinals. The case addresses only the female head."""
    magic, vertices, faces, _, _, _, uv, _, count = struct.unpack_from("<8s8I", data)
    if magic != b"FRTRI003" or vertices != 996 or not 123 < count < 176:
        raise ValueError("Unexpected ECE model")
    offset = 64 + 12 * vertices + 24 * faces + 8 * uv
    inputs = bytearray()
    for ordinal in range(count):
        length, = struct.unpack_from("<I", data, offset)
        offset += 4
        name = data[offset:offset + length]
        offset += length
        end = offset + 4 + 6 * vertices
        tag = 0
        if ordinal == 12:
            if name != b"NoseDown\0":
                raise ValueError("Unexpected companion record")
            tag = 1
        elif ordinal == 123:
            if name != b"NoseType33\0":
                raise ValueError("Unexpected Type33 record")
            tag = 2
        inputs.append(tag)
        if tag:
            inputs.extend(sparse if tag == 2 and sparse is not None else data[offset:end])
        offset = end
    if offset != len(data):
        raise ValueError("Unexpected TRI extent")
    return count, bytes(inputs) + data[64:64 + 12 * vertices]


def scoped_fixture_sources(gen):
    code = fixture_sources(gen)
    start, end = function_span(code, "5A75F0")
    selector = code[start:end].replace(b"void f_5A75F0(", b"static void scoped_vertex_apply(", 1)
    lookup = b"SPILL(); f_5A7570(c); RELOAD();\n"
    if selector.count(lookup) != 1:
        raise ValueError("Type33 fixture expects exactly one reviewed record lookup")
    # Keep the stock result unless this fixture verifies the synchronous
    # call's lease. This clone is visible only at one part visitor call.
    prototype = b"uint32_t ece_vertex_scope_record(CPU *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);\n"
    selector = prototype + selector.replace(lookup, lookup + b"""    eax = ece_vertex_scope_record(c, esi,
        M32(esp + 0x18u), M32(esp + 0x14u), eax, M32(esp + 0x10u), M32(esp + 0x20u));
""", 1)
    start, end = function_span(code, "5A5B70")
    part = code[start:end]
    site = b"M32(esp) = 0x5A5C79u; SPILL(); f_5A75F0(c); RELOAD();"
    if part.count(site) != 1:
        raise ValueError("Expected the reviewed locked vertex application call")
    part = part.replace(site, site.replace(b"f_5A75F0", b"scoped_vertex_apply"), 1)
    return code[:start] + selector + part + code[end:]


class EceStockVertexTests(unittest.TestCase):
    def owned_inputs(self):
        owner = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        package = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        compiler = shutil.which(os.environ.get("CC", "cc"))
        if not owner or not package or not compiler:
            self.skipTest("Requires the owned Classic lift, ECE 1.59 assets and a host compiler")

        generation = Path(owner).resolve()
        state = json.loads((generation / "generation.json").read_text(encoding="utf-8"))
        validate_generation(state)
        head_name, length, digest, _ = PARTS[1]
        head = Path(package).resolve()
        for part in (ASSETS / head_name).parts:
            head, = [p for p in head.iterdir() if p.name.lower() == part.lower()]
            self.assertFalse(head.is_symlink())
        tri = head.read_bytes()
        self.assertEqual((len(tri), hashlib.sha256(tri).hexdigest()), (length, digest))
        return generation, compiler, tri

    def build_fixture(self, generation, compiler, fixture, source_builder):
        private = ROOT / "private"
        if private.resolve() != private:
            raise ValueError("Generated sources must stay in private/")
        private.mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(prefix="ece-stock-vertex-", dir=private)
        self.addCleanup(temp.cleanup)
        work = Path(temp.name)
        entry = work / "type33.c"
        (work / "type33.inc").write_bytes(source_builder(generation / "gen"))
        entry.write_text("#include <type33.inc>\n", encoding="ascii")
        binary = work / ("type33.exe" if os.name == "nt" else "type33")
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-ffp-contract=off"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        subprocess.run([compiler, *flags, "-I", PORT, "-isystem", work, "-isystem", generation / "gen",
                        "-isystem", generation / "source/runtime", entry,
                        HERE / fixture, HERE / "ece_vertex_record.c", HERE / "ece_nose_preview.c",
                        "-DECE_TEST_MORPH_TRANSFER", HERE / "test_face_morph_save.c",
                        PORT / "mod_ece_slot.c", "-lm", "-o", binary],
                       cwd=work, env={**os.environ, "TMPDIR": temp.name}, check=True, timeout=90)
        return binary

    def test_original_part_visitor_applies_private_type33_record(self):
        generation, compiler, tri = self.owned_inputs()

        # Signed hundredths within ECE's editable portion. Calculate the
        # expected signed shorts independently from the binary32 scale.
        shifts = [0] * (996 * 3)
        shifts[0:3] = [127, -51, 0]
        shifts[887 * 3:888 * 3] = [0, -127, 25]
        scale_bytes = struct.pack("<f", float(Fraction(127, 100 * 32767)))
        scale = Fraction.from_float(struct.unpack("<f", scale_bytes)[0])
        sparse = scale_bytes + struct.pack("<2988h", *(int(Fraction(x, 100) / scale) for x in shifts))
        zero = struct.pack("<f", 1.0) + bytes(6 * 996)

        binary = self.build_fixture(generation, compiler, "test_ece_vertex_stock.c", fixture_sources)
        for data, changed in ((None, 996), (sparse, 2), (zero, 0)):
            count, body = part_input(tri, data)
            for compressed in ("0", "1"):
                with self.subTest(changed=changed, compressed=compressed):
                    subprocess.run([binary, "996", str(count), compressed, str(changed)], input=body,
                                   cwd=binary.parent, check=True, timeout=30)

    def test_scoped_substitute_never_mutates_shared_tri(self):
        generation, compiler, tri = self.owned_inputs()
        binary = self.build_fixture(generation, compiler, "test_ece_vertex_scope.c", scoped_fixture_sources)
        count, body = part_input(tri)
        for compressed in ("0", "1"):
            with self.subTest(compressed=compressed):
                subprocess.run([binary, str(count), compressed], input=body, cwd=binary.parent,
                               check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
