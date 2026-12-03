"""Default human face preview and edits to copies only."""
# SPDX-License-Identifier: GPL-3.0-only
import hashlib
import os
from decimal import Decimal, ROUND_HALF_UP
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER = b"# CharacterMakingExtender face data\n# 'uniqueID, value' pair\n"
IDS = [13, 12, 15, 14, 16, 17, 18, 28, 29, 35, 36, 37, 39, 40, 41, 42, 43, 30]


def bits(x):
    return struct.unpack("<I", struct.pack("<f", float(x)))[0]


class EceStockFaceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("native C compiler required")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.bin = Path(cls.tmp.name) / ("face.exe" if os.name == "nt" else "face")
        port = ROOT / "ios/runtime-port"
        flags = []
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags.extend(["-fno-pie", "-no-pie"])
        subprocess.run([cc,"-std=c11","-Wall","-Wextra","-Werror","-O2",*flags,"-I",port,
                        port/"mod_ece_slot.c",ROOT/"tests/native/test_mod_ece_face_preview.c","-o",cls.bin],check=True)

    def run_file(self, path):
        lines = subprocess.check_output([self.bin,path],text=True).splitlines()
        if int(lines[0]):
            return int(lines[0]), None
        mask, rest = map(int,lines[1].split())
        return 0, (mask,rest,[int(k,16) for k in lines[2].split()])

    def authored(self, text):
        p=Path(self.tmp.name)/"input.slot"
        p.write_bytes(HEADER+text)
        return self.run_file(p)

    def edit(self, source, changes, status=0):
        if isinstance(source, bytes):
            path = Path(self.tmp.name) / "edit-input.slot"
            path.write_bytes(source)
        else:
            path = source
        args = [self.bin, "--edit", path]
        for key, value in changes.items():
            args.extend((str(IDS.index(key)), str(value)))
        process = subprocess.run(args, capture_output=True, timeout=10)
        self.assertEqual(process.returncode, 64 + status if status else 0, process.stderr)
        return process.stdout

    def test_taps_choose_visible_editable_surface_and_ignore_background(self):
        subprocess.run([self.bin, "--preview-taps"], check=True, timeout=10)

    def test_lossless_copy_edits_only_selected_existing_tokens(self):
        prefix = (b"\xef\xbb\xbf" + HEADER.replace(b"\n", b"\r\n") + b"\t# character race: Nord\r\n"
                  b"  +0012 \t, \t")
        middle = (b" \t\r\n+00013, +000.500000000\n-12, 0006\n-8675, 6345543.5\r\n"
                  b"101, +5.000000\n# version: 2.0\r\n 29,")
        ending = b"\t\r\n# odd final line, no newline"
        source = prefix + b"0.00000" + middle + b"-0.125" + ending
        self.assertEqual(self.edit(source, {29: "-0.0", 12: 0.375, 13: 0.75}),
                         prefix + b"0.250000" + middle + b"-0.000000" + ending)
        self.assertEqual(self.edit(source, {}), source)
        self.assertEqual(self.edit(source, {12: 0, 13: .75, 29: -.125}), source)

    def test_legacy_and_modern_rounding_sign_and_extrema(self):
        # Read these lines back through the same API that presents values on iOS.
        for version, value, raw in ((b"", 1, b"0.666667"), (b"", -1, b"-0.666667"),
                                    (b"", "-0.0", b"-0.000000"), (b"", -.375, b"-0.250000"),
                                    (b"", -.01171875, b"-0.007813"),
                                    (b"# version: 2.0\n", 1, b"1.000000"),
                                    (b"# version: 2.0\n", .0078125, b"0.007813"),
                                    (b"# version: 2.0\n", .12345678, b"0.123457"),
                                    (b"# version: 2.0\n", -1e-8, b"-0.000000")):
            with self.subTest(version=version, value=value):
                source = HEADER + version + b"12,+0"
                self.assertEqual(self.edit(source, {12: value}), HEADER + version + b"12," + raw)
                status, (_, _, fields) = self.authored(version + b"12," + raw)
                self.assertEqual(status, 0)
                decoded = struct.unpack("<f", struct.pack("<I", fields[1]))[0]
                self.assertLessEqual(abs(decoded - float(value)), .0000008)

    def test_edit_errors_never_publish_partial_bytes_or_size(self):
        subprocess.run([self.bin, "--edit-contract"], check=True, timeout=10)
        for source, changes, status in [
                (HEADER + b"12,1\n12,0", {12: 0}, 4),
                (HEADER + b"12,0\n# version: 3.1", {12: .4}, 5),
                (HEADER + b"12,1\n-13,0", {12: 0, 13: .5}, 6),
                (HEADER + b"13,0\n12,0", {13: .4, 12: "nan"}, 7),
                (HEADER + b"12,0", {12: "inf"}, 7),
                (HEADER + b"12,0", {12: "-1.1"}, 7),
                (HEADER + b"12,0\n-100,\0", {12: .3}, 2)]:
            with self.subTest(status=status, changes=changes):
                self.assertEqual(self.edit(source, changes, status), b"")

    def test_output_checks_both_file_and_line_boundaries(self):
        source = HEADER + b"12,0" + b" " * (1024 - 4)
        self.assertEqual(self.edit(source, {12: 0}), source)
        self.assertEqual(self.edit(source, {12: .75}, 1), b"")
        rows = HEADER + b"12,0\n13,+000000000.000000000000\n"
        count, rest = divmod((1 << 20) - len(rows), 1024)
        source = rows + (b"#" + b"x" * 1022 + b"\n") * count + (b"#" + b"x" * (rest - 1) if rest else b"")
        self.assertEqual(len(source), 1 << 20)
        self.assertEqual(self.edit(source, {12: .75}, 1), b"")
        self.assertEqual(self.edit(source, {12: .75, 13: -1}),
                         source.replace(b"12,0\n13,+000000000.000000000000\n", b"12,0.500000\n13,-0.666667\n"))

    def test_owned_edited_presets_preserve_every_other_byte_and_decode(self):
        directory = os.environ.get("SKYRIM_TEST_ECE_RELEASE_PRESETS")
        if not directory:
            self.skipTest("owner's ECE 1.59 presets required")
        presets = sorted(Path(directory).glob("*.slot"))
        self.assertEqual(len(presets), 10)
        modified = sources_with_external_rows = 0
        for path in presets:
            data = path.read_bytes()
            _, (mask, other, original_values) = self.run_file(path)
            unchanged = {key: struct.unpack("<f", struct.pack("<I", original_values[i]))[0]
                         for i, key in enumerate(IDS) if mask >> i & 1}
            self.assertTrue(self.edit(path, unchanged) == data, "Formatting changed on a no-op")
            changes = {key: (-1 if i % 2 else 1) * (i + 1) / 23
                       for i, key in enumerate(IDS) if mask >> i & 1}
            legacy = True
            expected = bytearray()
            for line in data.splitlines(keepends=True):
                if line.strip() == b"# version: 2.0":
                    legacy = False
                parts = re.fullmatch(rb"([ \t]*([+-]?[0-9]+)[ \t]*,[ \t]*)([+-]?[0-9.]+)([ \t\r\n]*)", line)
                if parts and int(parts[2]) in changes:
                    target = struct.unpack("<f", struct.pack("<f", changes[int(parts[2])]))[0]
                    decimal = Decimal.from_float(target) / (Decimal("1.5") if legacy else Decimal(1))
                    token = format(decimal.quantize(Decimal(".000001"), rounding=ROUND_HALF_UP), "f").encode()
                    line = parts[1] + token + parts[4]
                    modified += 1
                expected.extend(line)
            actual = self.edit(path, changes)
            self.assertTrue(actual == expected, "Edited bytes differ from independent decimal/file oracle")
            copy = Path(self.tmp.name) / "edited-copy.slot"
            copy.write_bytes(actual)
            status, (result_mask, result_other, values) = self.run_file(copy)
            self.assertEqual((status, result_mask, result_other), (0, mask, other))
            for key, value in changes.items():
                result = struct.unpack("<f", struct.pack("<I", values[IDS.index(key)]))[0]
                self.assertLessEqual(abs(result - value), .0000008)
            sources_with_external_rows += other > 0
            self.assertTrue(path.read_bytes() == data, "Original changed")
        self.assertGreater(modified, 0)
        self.assertGreater(sources_with_external_rows, 0)

    def test_snapshot_sparse_zero_unknown_and_negative_metadata(self):
        status,(mask,other,v)=self.authored(b"13, 0.25\n# version: 2.0\n12, -0.000000\n28, -8\n101, 0.6\n-800, 996\n")
        self.assertEqual((status,mask,other),(0,1|2|128,1))
        self.assertEqual([v[0],v[1],v[7]],[bits(0.375),bits(-0.0),bits(-1)])
        self.assertEqual(self.authored(b"99, 1\n")[1][:2],(0,1))

    def test_failures_leave_destination_untouched(self):
        for src in [b"13, 1\n13, 0\n",b"28, 0.1234567890123\n",b"13, NaN\n",b"# version: 3.0\n13, 1\n",
                    b"15, 1000001\n",b"9, 2\x00\n",b""]:
            if not src: continue  # A valid empty pair section is a zero-field preview.
            self.assertNotEqual(self.authored(src)[0],0)

    def test_all_fields_and_original_inputs_against_independent_oracle(self):
        pre=os.environ.get("SKYRIM_TEST_ECE_RELEASE_PRESETS")
        if not pre: self.skipTest("owner's ECE 1.59 presets required")
        files=sorted(Path(pre).glob("*.slot"))
        self.assertEqual(len(files),10)
        for f in files:
            b=f.read_bytes(); initial=hashlib.sha256(b).digest()
            mask=other=0; vals=[0]*18; legacy=True
            for line in b.decode("utf-8-sig").splitlines():
                line=line.strip()
                if line=="# version: 2.0": legacy=False
                if not line or line.startswith("#"): continue
                k,num=line.split(","); k=int(k)
                if k in IDS:
                    pos=IDS.index(k); self.assertFalse(mask>>pos & 1)
                    mask|=1<<pos
                    v=Decimal(num.strip())*(Decimal("1.5") if legacy else Decimal(1))
                    vals[pos]=bits(max(Decimal(-1),min(Decimal(1),v)))
                elif k>0: other+=1
            self.assertEqual(self.run_file(f),(0,(mask,other,vals)),f.name)
            self.assertEqual(hashlib.sha256(f.read_bytes()).digest(),initial,f.name)

    def test_ids_proven_by_pinned_game_pair_table_and_default_ece_config(self):
        exe=os.environ.get("SKYRIM_TEST_ECE_GAME")
        data=os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        dll=os.environ.get("SKYRIM_TEST_ECE_CME_LIBRARY")
        if not (exe and data and dll): self.skipTest("owner's pinned game, ECE DLL and human slider INI required")
        b=Path(exe).read_bytes()
        self.assertEqual(hashlib.sha256(b).hexdigest(),"d97eb0cc0ceef0923d2234d42b382c0d033853356528b271bc043542b1f5e605")
        pe=struct.unpack_from("<I",b,60)[0]
        self.assertEqual(b[pe:pe+6],b"PE\0\0\x4c\x01")
        base=struct.unpack_from("<I",b,pe+24+28)[0]
        n=struct.unpack_from("<H",b,pe+6)[0]
        table=pe+24+struct.unpack_from("<H",b,pe+20)[0]
        sections=[struct.unpack_from("<IIII",b,table+40*i+8) for i in range(n)]
        def offset(va,size):
            hits=[raw+va-base-rva for _,rva,length,raw in sections if 0<=va-base-rva<=length-size]
            self.assertEqual(len(hits),1)
            return hits[0]
        def text(va):
            start=offset(va,64)
            return b[start:start+64].split(b"\0",1)[0].decode("ascii")
        ini=next(p for p in Path(data).rglob("*.ini") if p.name.lower()=="humanraces_slider.ini").read_bytes()
        self.assertEqual(hashlib.sha256(ini).hexdigest(),"efedb3ae0e1bd7a591b06a0b6316b19ad58ea31029f5df4caa766c3664054ea8")
        rows=[]
        for line in ini.decode("utf-8-sig",errors="replace").splitlines():
            fields=[k.strip() for k in line.partition(";")[0].split(",")]
            if len(fields)==5 and fields[1].isdigit() and fields[2]=="200": rows.append(fields)
        ids=[]
        for i in range(18):
            t,minus,plus=struct.unpack_from("<III",b,offset(0x12593a8+12*i,12)); self.assertEqual(t,2)
            matches=[int(f[1]) for f in rows if f[-2:]==[text(minus),text(plus)]]
            self.assertEqual(len(matches),1); ids+=matches
        self.assertEqual(struct.unpack_from("<I",b,offset(0x12593a8+12*18,4))[0],1)
        self.assertEqual(ids,IDS)
        c_ids=[int(k) for k in subprocess.check_output([self.bin,"--ids"],text=True).split()]
        self.assertEqual(c_ids,ids)
        lib=Path(dll).read_bytes()
        self.assertEqual(hashlib.sha256(lib).hexdigest(),"27522cfe66f2e404c505cd43c79aa618e27ef73221a8e38e17243244f4d038a2")
        self.assertEqual(sorted(struct.unpack_from("<18I",lib,0x4fbb8)),sorted(ids))
        self.assertEqual(struct.unpack_from("<d",lib,0x51e80),(1.5,))


if __name__=="__main__":
    unittest.main()
