"""Verify the signed stock option resolver on authored tables and pinned owner sources."""
# SPDX-License-Identifier: GPL-3.0-only
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tests"))
import test_ece_face_displacement as disp

BASE, EXTENT = 0x10000, 0x14000
ENTRY, TRI, TABLE, ORDER, RECORDS = 0x10000, 0x10100, 0x10200, 0x10300, 0x11000
KEYS, NAMES, OPTIONS = 0x13000, 0x15000, 0x12593A8
FIELDS = 18


def synthetic():
    keys = [(f"Minus{i}".encode(), f"Plus{i}".encode()) for i in range(FIELDS)]
    # Real eye coverage, including one signed option with no positive record.
    rows = [key for i, pair in enumerate(keys) for s, key in enumerate(pair)
            if disp.PRESENT[1][s] & (1 << i)]
    rows += [f"Unused{k}".encode() for k in range(38-len(rows))]
    return Image(176, rows, keys)


class Image:
    def __init__(self, vertices, rows, keys):
        self.rows, self.keys = list(rows), list(keys)
        self.mem, self.options = bytearray(EXTENT), bytearray(FIELDS*12)
        self.fields = [(i, 220-i) for i in range(FIELDS)]
        self.meta = [1, vertices, len(rows), vertices, ENTRY, TRI, 0, 0, 0]
        self.word(ENTRY+0x2c, TRI)
        self.word(TRI+8, TABLE)
        self.word(TRI+0x44, ORDER)
        self.word(TRI+0x48, len(rows))
        self.word(TABLE, RECORDS)
        self.word(TABLE+8, len(rows))
        for i, pair in enumerate(keys):
            a = KEYS + 128*i
            struct.pack_into("<3I", self.options, i*12, 2, a, a+64)
            for s, name in enumerate(pair):
                self.raw(a+s*64, name + b"\0")
        for i, name in enumerate(rows):
            addr = NAMES + 256*i
            self.word(RECORDS+36*i, addr)
            self.raw(addr, name+b"\0")
            self.raw(ORDER+i, bytes((len(rows)-1-i,)))
        for s, key in enumerate(keys[1]):
            if key in rows:
                self.meta[6+s] = RECORDS+36*rows.index(key)

    def raw(self, a, b):
        assert BASE <= a <= BASE + EXTENT-len(b)
        self.mem[a-BASE:a-BASE+len(b)] = b

    def word(self, a, value):
        self.raw(a, struct.pack("<I", value))

    def expected(self):
        return [RECORDS + 36*self.rows.index(key) if key in self.rows else 0
                for field, _ in self.fields for key in self.keys[field]]

    def stream(self):
        return (struct.pack("<10I", len(self.fields), *self.meta)
                + b"".join(struct.pack("<2I", *field) for field in self.fields)
                + self.options + self.mem)


class StockPairTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("Requires a C11 compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / ("stock-pairs.exe" if os.name == "nt" else "stock-pairs")
        flags = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        subprocess.run([cc, *flags, "-I", ROOT/"ios/private-abi", HERE/"ece_stock_pairs.c",
                        HERE/"test_ece_stock_pairs.c", "-o", cls.exe], check=True, timeout=60)

    def check(self, image, failure=0):
        p = subprocess.run([self.exe], input=image.stream(), capture_output=True, timeout=15)
        self.assertEqual(p.returncode, 0, p.stderr.decode(errors="replace"))
        expected = bytes((failure,))
        if not failure:
            expected += b"".join(struct.pack("<I", address) for address in image.expected())
        self.assertEqual(p.stdout, expected)

    def test_full_and_sparse_shuffled_fields(self):
        image = synthetic()
        self.check(image)
        image.fields = [(9, 4), (1, 1), (8, 219), (2, 255)]
        self.check(image)
        self.assertEqual(image.expected()[1], 0)
        self.assertNotEqual(image.expected()[0], 0)

    def test_reject_duplicate_rows_fields_options_and_invalid_names(self):
        for fieldlist in ([], [(1,4)]*19, [(1,4),(3,4)], [(1,1),(1,2)], [(18,0)], [(2,256)]):
            with self.subTest(fields=fieldlist):
                im = synthetic()
                im.fields = fieldlist
                self.check(im, 1)
        for offset, contents in ((0, struct.pack("<I", 1)), (4, struct.pack("<I", 0xfffffff0)),
                                 (8, struct.pack("<I", KEYS+128)), (8, struct.pack("<I", KEYS))):
            with self.subTest(offset=offset, contents=contents):
                im = synthetic()
                im.options[offset:offset+4] = contents
                self.check(im, 1)
        for value in (b"mINUS0\0", b"has space\0", b"A"*64, b"\x7f\0", b"\0"):
            with self.subTest(value=value):
                im = synthetic()
                im.raw(KEYS+64, value)
                self.check(im, 1)

    def test_failure_and_absence_are_distinct(self):
        for pos, value in ((TRI+8,0),(TRI+0x40,0x80000000),(TRI+0x44,0xfffffff0),
                           (TRI+0x48,37),(TABLE,0xffffff00),(TABLE+8,39),(TABLE+0x14,1),
                           (ENTRY+0x2c,TRI+1),(RECORDS+36,0x5000)):
            with self.subTest(address=pos):
                im = synthetic()
                im.word(pos, value)
                self.check(im, 2)
        for byte in (0,38,255):
            im = synthetic()
            im.raw(ORDER, bytes((byte,)))
            self.check(im, 2)
        for meta, value in ((0,0), (1,996), (2,37), (3,141), (6,RECORDS), (7,RECORDS),
                            (8,NAMES+37*256+3),(8,RECORDS+37*36+1),(8,RECORDS+38*36-1),(8,ORDER+37)):
            with self.subTest(meta=meta, value=value):
                im = synthetic()
                im.meta[meta] = value
                self.check(im, 2)

    def test_unknown_names_are_also_validated_and_unique(self):
        for data in (b"\0", b"A"*256, b"Unread\x80\0", b"Unread\t\0",
                     b"Unused1\0", b"uNUSED1\0", b"mINUS9\0", b"Minus9\0",
                     b"Plus9\0"):
            with self.subTest(corruption=data[:12]):
                im = synthetic()
                im.raw(NAMES+37*256, data)
                self.check(im, 2)
        im = synthetic()
        i = im.rows.index(b"Minus9")
        im.raw(NAMES+256*i, b"NewUnused\0")
        self.check(im, 2)
        im = synthetic()
        i = im.rows.index(b"Minus9")
        im.raw(NAMES+256*i, b"mINUS9\0")
        self.check(im, 2)

    def test_distinct_names_with_same_folded_hash(self):
        im = synthetic()
        # These two keys share the same 32-bit FNV-1a.
        im.raw(NAMES+36*256, b"costarring\0")
        im.raw(NAMES+37*256, b"liquid\0")
        self.check(im)

    def test_all_six_authenticated_sources_match_independent_ordinals(self):
        fx = disp.FaceDisplacementTests()
        root, keys = fx.inputs()
        for _part, (rel, size, digest, (v, n, _, _)) in disp.PARTS.items():
            _, records = disp.scan(disp.pinned(root, disp.ASSETS/rel, size, digest), v, n)
            rows = [name for name, _, _ in sorted(records.values(), key=lambda r:r[1])]
            with self.subTest(part=_part):
                self.check(Image(v, rows, keys))

    def test_signed_options_match_owned_classic_image(self):
        owned = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        if not owned:
            self.skipTest("Requires the owned original Classic lift")
        fx = disp.FaceDisplacementTests()
        _, keys = fx.inputs()
        self.assertEqual(len(fx.addresses(Path(owned), keys)), FIELDS)


if __name__ == "__main__":
    unittest.main()
