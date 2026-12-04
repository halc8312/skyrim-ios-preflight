"""Check an owned ECE head's NoseType33 with the original Classic part visitor.

Only the pinned lift and loose TRI enter the probe. The copied runtime record
uses authored sparse offsets, not a port of ECE's complete Windows merge.
"""
# SPDX-License-Identifier: GPL-3.0-only
import csv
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
from stage_ece_vertex_visit import bodies


def part_input(data, sparse=None, auxiliary=False):
    """Use known on-disk ordinals. Use the shipped last record of either authenticated head."""
    magic, vertices, faces, _, _, _, uv, _, count = struct.unpack_from("<8s8I", data)
    if magic != b"FRTRI003" or not 0 < vertices <= 996 or not 1 < count <= 134:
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
        if ordinal == (0 if auxiliary else 12):
            if not auxiliary and name != b"NoseDown\0":
                raise ValueError("Unexpected companion record")
            tag = 1
        elif ordinal == count-1:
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
    probe = b"""
bool test_vertex_scratch(CPU *c, const SkyrimEceVertexTarget *t, float scale,
                         const int16_t *d, unsigned n, bool *consumed) {
    return ece_vertex_scratch_apply(c,t,scale,d,n,consumed);
}
"""
    return (fixture_sources(gen) + bodies(gen) + b'#include "PcGuestEceEdit.h"\n#include <math.h>\n'
            + (HERE / "ece_vertex_scratch.c.in").read_bytes() + probe)


class EceStockVertexTests(unittest.TestCase):
    def owned_inputs(self, male=False):
        owner = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        package = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        compiler = shutil.which(os.environ.get("CC", "cc"))
        if not owner or not package or not compiler:
            self.skipTest("Requires the owned Classic lift, ECE 1.59 assets and a host compiler")

        generation = Path(owner).resolve()
        state = json.loads((generation / "generation.json").read_text(encoding="utf-8"))
        validate_generation(state)
        head_name, length, digest = ("maleHeadCustomizations.tri", 783120,
            "8b33d232b12268921eea35a4abd9a283e2c757e4f52ed02ba652a9ffd77774c1") if male else PARTS[1][:3]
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
        subprocess.run([compiler, *flags, "-I", PORT, "-I", ROOT / "ios/private-abi", "-I", HERE, "-isystem", work, "-isystem", generation / "gen",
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

    def test_scoped_original_visits_for_all_authenticated_auxiliary_parts(self):
        generation, compiler, _ = self.owned_inputs()
        root = Path(os.environ["SKYRIM_TEST_ECE_DEFAULT_DATA"])
        by_name = {p.relative_to(root).as_posix().lower(): p for p in root.rglob("*") if p.is_file()}
        entries = [(p, size, pin, info[0], info[1]) for p, size, pin, info in PARTS.values()]
        for line in (PORT/"ece_part_identities.h").read_text(encoding="ascii").splitlines():
            if line.startswith("ECE_EXTRA_PART("):
                fields, = csv.reader([line[len("ECE_EXTRA_PART("):-1]],skipinitialspace=True)
                entries.append((fields[3],int(fields[4]),fields[5],int(fields[6]),int(fields[7])))
        self.assertEqual(len({row[0].lower() for row in entries}),74)
        binary = self.build_fixture(generation,compiler,"test_ece_vertex_scope.c",scoped_fixture_sources)
        checked = 0
        for name,size,pin,n,records in entries:
            if n in (898,996):
                continue  # Both original heads are exercised separately below.
            source = by_name[(ASSETS/name).as_posix().lower()].read_bytes()
            self.assertEqual((len(source),hashlib.sha256(source).hexdigest()), (size,pin), name)
            self.assertEqual(struct.unpack_from("<I",source,8)[0],n)
            count, body = part_input(source,auxiliary=True)
            self.assertEqual(count,records)
            for packed in (0,1):
                with self.subTest(part=name,vertices=n,packed=packed):
                    subprocess.run([binary,str(n),str(count),str(packed)],input=body,
                                   cwd=binary.parent,check=True,timeout=30)
            checked += 1
        self.assertEqual(checked,72)

    def test_scoped_substitute_never_mutates_shared_tri(self):
        generation, compiler, tri = self.owned_inputs()
        binary = self.build_fixture(generation, compiler, "test_ece_vertex_scope.c", scoped_fixture_sources)
        for n,head in ((996,tri),(898,self.owned_inputs(male=True)[2])):
            count, body = part_input(head)
            for compressed in ("0", "1"):
                with self.subTest(vertices=n,compressed=compressed):
                    subprocess.run([binary, str(n),str(count),compressed],input=body,cwd=binary.parent,
                                   check=True,timeout=30)


if __name__ == "__main__":
    unittest.main()
