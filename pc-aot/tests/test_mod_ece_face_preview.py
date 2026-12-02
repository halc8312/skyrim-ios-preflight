"""Read-only default human face values. No original input is written or published."""
# SPDX-License-Identifier: GPL-3.0-only
import hashlib
import os
from decimal import Decimal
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
