"""Dense, detached ECE 1.59 standard face preview and packed LE comparison fixtures."""
# SPDX-License-Identifier: GPL-3.0-only
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

import test_ece_face_displacement as disp
from test_ece_extra_preview import read_owned
from test_mod_archive import ECE_BUNDLED, ECE_PRESETS
from test_mod_ece_face_preview import IDS

HERE, PORT = disp.HERE, disp.PORT
F = (1 << len(IDS)) - 1
OK, INPUT, NO_SOURCE, FORMAT, UNSUPPORTED, MISMATCH, CAPACITY, NUMERIC = range(8)
HEADER = b"# CharacterMakingExtender face data\n# version: 2.0\n# 'uniqueID, value' pair\n"
INI = b"".join(f"S{i},{k},200,D{i},U{i}\n".encode() for i, k in enumerate(IDS))
BASE = (1, 0, 2, -2, -1, -2, 0, 1, 5)
DELTAS = (3, 5, -2, -1, 10, 1, 11, 6, -4)


def triangle(rows=None):
    if rows is None:
        rows = (("D0", 0.25, DELTAS), ("U0", 0.5, DELTAS), ("U1", 0.25, DELTAS))
    b = bytearray(struct.pack("<8s14I", b"FRTRI003", 3, 1, 0, 0, 0, 3, 1, len(rows), *([0]*6)))
    b += struct.pack("<9f3I6f3I", *BASE, 0, 1, 2, 0, 0, 1, 0, 0, 1, 0, 1, 2)
    for name, scale, vec in rows:
        key = name.encode() + b"\0"
        b += struct.pack("<I", len(key)) + key + struct.pack("<f9h", scale, *vec)
    return bytes(b)


def coefficients(slot):
    legacy = True
    values = {}
    for line in slot.lstrip(b"\xef\xbb\xbf").splitlines():
        if line.strip() == b"# version: 2.0":
            legacy = False
        if b"," in line and not line.lstrip().startswith(b"#"):
            key, raw = line.split(b",", 1)
            if int(key) in IDS:
                v = min(1.0, max(-1.0, float(raw)*(1.5 if legacy else 1)))
                values[IDS.index(int(key))] = f32(v)
    return values


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def reference(base, signs, slot):
    values = coefficients(slot)
    original = list(struct.unpack(f"<{len(base)//4}f", base))
    points = original[:]
    applied = absent = deadband = 0
    for i, pair in enumerate(signs):
        if i not in values:
            continue
        value = values[i]
        hit = pair[int(value >= 0)]
        if abs(value) <= f32(.01):
            deadband |= 1 << i
            if value or hit is None:
                continue
            weight = -0.0
        elif hit is None:
            absent |= 1 << i
            continue
        else:
            applied |= 1 << i
            weight = abs(value)
        raw = hit[1]
        scale = f32(weight * struct.unpack_from("<f", raw)[0])
        for k, (change,) in enumerate(struct.iter_unpack("<h", raw[4:])):
            points[k] = f32(points[k] + scale * change)
    count = sum(original[i:i+3] != points[i:i+3] for i in range(0, len(points), 3))
    return (count, applied, absent, deadband, F ^ sum(1 << i for i in values)), struct.pack(f"<{len(points)}f", *points)


class StockPartPreviewTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("C11 compiler required")
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.bin = Path(cls.temp.name) / ("preview.exe" if os.name == "nt" else "preview")
        flags = ["-std=c11", "-O2", "-Werror", "-Wall", "-Wextra", "-ffp-contract=off"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags.extend(["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"])
            if sys.platform.startswith("linux"):
                flags.extend(["-fno-pie", "-no-pie"])
        subprocess.run([cc, *flags, "-I", PORT, PORT/"mod_ece_slot.c", HERE/"ece_tri_file.c",
                        HERE/"ece_stock_part_preview.c", HERE/"test_ece_stock_part_preview.c", "-lm", "-o", cls.bin],
                       check=True, timeout=60)

    def run_preview(self, slot=HEADER, tri=None, expected=(3, 3, 2, -1), ini=INI, mode="normal"):
        if tri is None:
            tri = triangle()
        data = struct.pack("<HHhh", *expected)
        for blob in (slot, ini, tri):
            data += struct.pack("<I", len(blob)) + blob
        out = subprocess.run([self.bin, mode], input=data, capture_output=True, timeout=30)
        self.assertEqual(out.returncode, 0, out.stderr.decode(errors="replace"))
        status, = struct.unpack_from("<I", out.stdout)
        if status:
            self.assertEqual(len(out.stdout), 4)
            return status
        n, faces, *summary = struct.unpack_from("<7I", out.stdout, 4)
        end = 32 + n*12
        idx = out.stdout[end:]
        self.assertEqual(len(idx), 0 if mode == "omit-indices" else 6*faces)
        return (n, faces, *summary), out.stdout[32:end], tuple(x[0] for x in struct.iter_unpack("<H", idx))

    def test_signed_combination_sparse_rows_and_source_triangle_order(self):
        rows = [b"12, +0.5", b"999, 123", b"28, -0.5", b"15, 0.01", b"13, -1.00"]
        a = self.run_preview(HEADER + b"\n".join(rows))
        self.assertEqual(a, self.run_preview(HEADER + b"\n".join(reversed(rows))))
        summary, xyz, idx = a
        self.assertEqual(summary, (3, 1, 3, 3, 128, 4, F ^ (3 | 128 | 4)))
        self.assertEqual(idx, (0, 1, 2))
        self.assertEqual(struct.unpack("<9f", xyz), tuple(x + y*0.375 for x, y in zip(BASE, DELTAS)))
        without = self.run_preview(HEADER + b"\n".join(rows), mode="omit-indices")
        self.assertEqual(without, (summary, xyz, ()))

    def test_zero_missing_and_proven_absence(self):
        self.assertEqual(self.run_preview()[0], (3, 1, 0, 0, 0, 0, F))
        s, xyz, _ = self.run_preview(HEADER + b"12,-1\n13,0.000\n30,-0.00999\n")
        self.assertEqual(s, (3, 1, 0, 0, 2, (1 << 17) | 1, F ^ ((1 << 17) | 3)))
        self.assertEqual(xyz, struct.pack("<9f", *BASE))

    def test_incomplete_or_conflicting_config_is_distinct_from_absence(self):
        self.assertEqual(self.run_preview(ini=INI + INI.splitlines(keepends=True)[0]), self.run_preview())
        for ini, st in ((INI + b"S,13,200,Dx,Ux", MISMATCH), (INI.replace(b",D0,", b",U1,"), MISMATCH),
                        (INI.replace(b",200,", b",20,", 1), UNSUPPORTED), (INI.replace(b",12,", b",0,"), UNSUPPORTED),
                        (b"x"*1026, FORMAT), (b"A\0B", FORMAT)):
            with self.subTest(status=st):
                self.assertEqual(self.run_preview(ini=ini), st)
        self.assertEqual(self.run_preview(mode="missing-ini"), NO_SOURCE)
        self.assertEqual(self.run_preview(mode="missing-tri"), NO_SOURCE)

    def test_corrupt_resource_never_publishes_partial_output(self):
        tri = triangle()
        for bad, status in ((tri[:-1], FORMAT), (tri+b"\0", FORMAT), (tri.replace(b"U1\0", b"d0\0"), MISMATCH),
                            (tri.replace(b"D0\0", b"d0\0"), MISMATCH), (tri[:100]+struct.pack("<I", 3)+tri[104:], FORMAT),
                            (tri[:64]+struct.pack("<f", math.inf)+tri[68:], FORMAT), (b"x"*16 + tri[16:], UNSUPPORTED)):
            with self.subTest(status=status):
                self.assertEqual(self.run_preview(tri=bad), status)
        for spec in ((4, 3, 2, -1), (3, 4, 2, -1), (3, 3, 1, -1), (3, 3, 2, -2)):
            self.assertEqual(self.run_preview(expected=spec), MISMATCH)
        tri = triangle((("D0", 0.125, DELTAS), ("U0", 0.125, DELTAS), ("U1", 1.0e38, DELTAS)))
        self.assertEqual(self.run_preview(HEADER+b"13,-0.5\n12,1\n", tri), NUMERIC)
        for mode in ("nan", "range", "mask", "overlap", "short", "short-indices"):
            with self.subTest(mode=mode):
                self.assertEqual(self.run_preview(mode=mode), CAPACITY if mode.startswith("short") else INPUT)

    def owner_parts(self):
        # Reuse its independent package/INI validation and per-direction manifest.
        fixture = disp.FaceDisplacementTests()
        root, pairs = fixture.inputs()
        ini = disp.pinned(root, disp.SLIDERS, *disp.MARKERS[disp.SLIDERS])
        return fixture, root, pairs, ini

    def test_ten_owned_presets_all_parts_against_independent_dense_math(self):
        fixture, root, pairs, ini = self.owner_parts()
        for part, n, _, base, signs in fixture.parts(root, pairs):
            name, size, digest, expected = disp.PARTS[part]
            tri = disp.pinned(root, disp.ASSETS / name, size, digest)
            faces, = struct.unpack_from("<I", tri, 12)
            indices = struct.unpack_from(f"<{3*faces}I", tri, 64+n*12)
            for name in ECE_BUNDLED:
                with self.subTest(part=part, preset=name):
                    slot = read_owned(root, ECE_PRESETS/name)
                    summary, xyz, topology = self.run_preview(slot, tri, expected, ini)
                    counts, independent = reference(base, signs, slot)
                    self.assertEqual(summary, (n, faces, *counts))
                    self.assertTrue(xyz == independent, "Output vertices differ from independent signed table")
                    self.assertEqual(topology, indices)
                    if name == "Nordpreset1.slot":
                        self.assertEqual(summary[2], disp.NORD_MOVED[0][part-1])

    def test_nord_coordinates_bit_for_bit_against_original_dense_setter(self):
        owned = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        if not owned:
            self.skipTest("Requires the owner's original Classic lift")
        fixture, root, pairs, ini = self.owner_parts()
        self.addCleanup(fixture.doCleanups)
        slot = disp.pinned(root, disp.NORD, *disp.NORD_PIN)
        stock = Path(owned).resolve()
        keys = fixture.addresses(stock, pairs)
        exe = fixture.build(stock)
        for part, n, count, base, signs in fixture.parts(root, pairs):
            name, size, digest, expected = disp.PARTS[part]
            tri = disp.pinned(root, disp.ASSETS/name, size, digest)
            with self.subTest(part=part):
                _, xyz, _ = self.run_preview(slot, tri, expected, ini)
                stream = bytearray(struct.pack("<III", n, count, len(slot)) + slot)
                for i, pair in enumerate(signs):
                    stream.extend(struct.pack("<I", IDS[i]))
                    for va, hit in zip(keys[i], pair):
                        stream.extend(struct.pack("<II", va, 0 if hit is None else hit[0]+1))
                        if hit is not None:
                            stream.extend(hit[1])
                stream.extend(base)
                run = subprocess.run([exe, "0", "--dense-xyz"], input=stream, capture_output=True,
                                     cwd=exe.parent, timeout=30)
                self.assertEqual(run.returncode, 0, run.stderr.decode(errors="replace"))
                self.assertTrue(xyz == run.stdout, "Output differs from original LE per-vertex result")


if __name__ == "__main__":
    unittest.main()
