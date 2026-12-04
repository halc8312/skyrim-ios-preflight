"""Compare signed iPhone sculpt strokes with both original head shapes and LE brush rules."""
import hashlib
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "experiments/classic-racemenu-apply"


class SculptTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.exe = Path(cls.tmp.name) / "brush"
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("C compiler required")
        flags = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"]
        if os.getenv("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        subprocess.run([cc, *flags, "-I", CORE, ROOT / "tests/native/test_ece_sculpt.c", CORE/"ece_sculpt.c",
                        CORE/"ece_slot_vertices.c", CORE/"ece_tri_file.c", "-lm", "-o", cls.exe], check=True)

    def test_reversible_drag_and_unrelated_slot_values(self):
        subprocess.run([self.exe], check=True)

    @unittest.skipUnless(os.getenv("SKYRIM_TEST_ECE_DEFAULT_DATA"), "original LE ECE assets required")
    def test_owned_male_female_directed_seams_and_all_falloffs(self):
        root = Path(os.environ["SKYRIM_TEST_ECE_DEFAULT_DATA"])
        disk = {p.name.lower(): p for p in root.rglob("*") if p.is_file()}
        table = disk["commontri_vertexlist.txt"]
        self.assertEqual(hashlib.sha256(table.read_bytes()).hexdigest(),
                         "14af0a0a99dc1f447307201c86de043ba7bcad3fdd7f7b27ede29cf75389ce37")
        tris = [disk["maleheadcustomizations.tri"], disk["femaleheadchargen.tri"]]
        jobs, expected = [], []
        for sex, (tri, section) in enumerate(zip(tris, ("[MainModel_M]", "[MainModel]"))):
            rows = table.read_text().split(section, 1)[1].split("\n[", 1)[0].splitlines()
            pairs = dict(tuple(map(int,row.split(",")[:2])) for row in rows if row and row[0].isdigit())
            self.assertEqual(len(pairs), [898,888][sex])
            b = tri.read_bytes()
            xyz = list(struct.iter_unpack("<3f", b[64:64+12*len(pairs)]))
            coincident = next(i for i, point in enumerate(xyz) if xyz.count(point)>1)
            asymmetric = next(i for i,j in pairs.items() if j>0 and pairs[j]!=i)
            selected = (coincident, asymmetric, next(i for i,j in pairs.items() if j==0), next(i for i,j in pairs.items() if j<0))
            for center in selected:
                for area in (0, 8, 31):
                    for mode in range(3):
                        for mirror in (0,1):
                            for axis, delta in ((0,-91),(2,77)):
                                radius=area/100*16
                                def wt(i, c):
                                    d=math.dist(xyz[i],xyz[c])
                                    if d>radius: return 0
                                    if not d or mode==2: return 1
                                    f=d/radius
                                    return 1-f if mode==1 else 2*f**3 - 3*f**2 + 1
                                result={}
                                for i in range(len(pairs)):
                                    direct=wt(i,center)
                                    other=wt(i,pairs[center]) if mirror and pairs[center]>0 else 0
                                    w=max(direct,other)
                                    value=int(delta*w) * (-1 if axis==0 and other>direct else 1)
                                    if value: result[i]=value
                                jobs.append((sex,center,area,mode,mirror,axis,delta))
                                expected.append(result)
        commands="".join(" ".join(map(str,row))+"\n" for row in jobs)
        run=subprocess.run([self.exe,table,*tris],input=commands,text=True,capture_output=True,check=True)
        for args,text,wanted in zip(jobs,run.stdout.splitlines(),expected,strict=True):
            actual=dict(tuple(map(int,row.split(":"))) for row in text.split())
            self.assertEqual(actual,wanted,args)

    @unittest.skipUnless(os.getenv("SKYRIM_TEST_ECE_CME_LIBRARY") and shutil.which("objdump"), "original LE DLL and GNU objdump")
    def test_original_le_area_units_overlap_and_integer_quantization(self):
        from test_mod_ece_slot import instructions
        lib=Path(os.environ["SKYRIM_TEST_ECE_CME_LIBRARY"])
        data=lib.read_bytes()
        self.assertEqual(hashlib.sha256(data).hexdigest(),"27522cfe66f2e404c505cd43c79aa618e27ef73221a8e38e17243244f4d038a2")
        code=instructions("objdump",lib,0x10015c4f,0x100165b0)
        for a,s in ((0x10015c5a,"fdiv qword ptr ds:0x10052c48"), (0x10015c66,"fld qword ptr ds:0x10052bf8"),
                    (0x10015c6c,"fmul st(1),st"), (0x10015c6e,"fmulp st(1),st"),
                    (0x10016089,"fchs"),(0x100160e9,"jle 0x10016323"),
                    (0x100161a2,"fdiv qword ptr [esp+0x6c]"),(0x100161b8,"fmul qword ptr ds:0x10052c98"),
                    (0x100161c2,"fadd qword ptr ds:0x10052c08"),(0x100161ca,"cmp eax,0x1"),
                    (0x100161d1,"fsubrp st(1),st"),(0x100161d7,"fld1"),
                    (0x10016501,"je 0x10016575"),(0x1001636e,"call 0x100456f0")):
            self.assertEqual(code[a],s)
        for addr,n in ((0x10052c48,100),(0x10052bf8,4),(0x10052c98,3),(0x10052c08,1),(0x10052d00,31)):
            self.assertEqual(struct.unpack_from("<d",data,addr-0x10000e00)[0],n)
        convert=instructions("objdump",lib,0x100456f0,0x1004570c)
        self.assertEqual(convert[0x10045705],"cvttsd2si eax,qword ptr [esp]")
