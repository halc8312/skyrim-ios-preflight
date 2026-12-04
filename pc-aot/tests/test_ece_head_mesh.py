"""Reopen a detached Skyrim LE head, checking the rendered geometry and graph."""
import ctypes as C
import errno
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
from test_mesh_opt import build_nif, shape_block, shape_data

PORT = Path(__file__).resolve().parents[1] / "ios/runtime-port"
P = C.c_void_p
U = C.c_uint
F = C.c_float
H = C.c_uint16
T = C.c_char
Reader = C.CFUNCTYPE(C.c_int, P, C.c_char_p, C.POINTER(P), C.POINTER(C.c_size_t))


class Shape(C.Structure):
    _fields_ = [("model", T*260), ("name", T*256), ("face", C.c_bool),
                ("n", U), ("nt", U), ("local", F*13), ("xyz", C.POINTER(F)),
                ("normals", C.POINTER(F)), ("arrays", U), ("kind", U), ("tint", F*3),
                ("has_textures", C.c_bool), ("textures", (T*260)*9), ("indices", C.POINTER(H))]


class Mesh(C.Structure):
    _fields_ = [("count", U), ("shapes", Shape*32)]


def unpack_nif(blob):
    """Read tables and footer independently of the encoder."""
    pos = blob.index(b'\n')+1
    def take(fmt):
        nonlocal pos
        values = struct.unpack_from('<'+fmt, blob, pos)
        pos += struct.calcsize('<'+fmt)
        return values if len(values)!=1 else values[0]

    def text(fmt):
        nonlocal pos
        size=take(fmt)
        s=blob[pos:pos+size]
        pos+=size
        return s
    version, little, user, n, stream = take('IBIII')
    assert (version,little,user,stream)==(0x14020007,1,12,83)
    for _ in range(3):
        text('B')
    types=[text('I').decode() for _ in range(take('H'))]
    ids=[take('H') for _ in range(n)]
    sizes=[take('I') for _ in range(n)]
    ns=take('I')
    take('I')
    names=[text('I') for _ in range(ns)]
    for _ in range(take('I')):
        take('I')
    blocks=[]
    for i,l in zip(ids,sizes):
        blocks.append((types[i],blob[pos:pos+l]))
        pos+=l
    assert take('I')==1 and take('I')<n and pos==len(blob)
    return names,blocks


def shape_source(blob):
    names,blocks=unpack_nif(blob)
    _,s=next(b for b in blocks if b[0]=='NiTriShape')
    name,extras=struct.unpack_from('<iI',s)
    di=struct.unpack_from('<I',s,72+4*extras)[0]
    _,b=blocks[di]
    n=struct.unpack_from('<H',b,4)[0]
    xyz=list(struct.unpack_from(f'<{3*n}f',b,9))
    p=9+12*n
    flags=struct.unpack_from('<H',b,p)[0]
    norm=b[p+6]
    p+=7+n*12*norm*(3 if flags&4096 else 1)+16
    colors=b[p]
    p+=1+n*16*colors+(8*n if flags&1 else 0)+6
    nt=struct.unpack_from('<H',b,p)[0]
    inds=struct.unpack_from(f'<{3*nt}H',b,p+7)
    return names[name] if name>=0 else b'Authored', n, nt, xyz, inds


def sample():
    tri=[(0,1,2)]
    # test_mesh_opt fixtures use zero footer roots; supply the single shape root.
    return build_nif([('NiTriShape', shape_block(1,-1,-1,-1)),('NiTriShapeData',shape_data(3,tri))])[:-4]+struct.pack('<II',1,0)


@unittest.skipUnless(os.name=="posix", "Requires a POSIX C/C++ host compiler")
class HeadMesh(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc=shutil.which(os.getenv('CC','cc'))
        cpp=shutil.which(os.getenv('CXX','c++'))
        if not cc or not cpp or os.name!='posix':
            raise unittest.SkipTest("POSIX C and C++ compilers required")
        cls.libc=C.CDLL(None)
        cls.libc.malloc.argtypes=[C.c_size_t]
        cls.libc.malloc.restype=P
        cls.libc.free.argtypes=[P]
        tmp=tempfile.TemporaryDirectory(prefix='ece-head-')
        cls.addClassCleanup(tmp.cleanup)
        base=Path(tmp.name)
        flags=['-fPIC','-O2','-Wall','-Wextra','-Werror']
        subprocess.run([cc,'-std=c11',*flags,'-c',PORT/'mesh_opt_core.c','-o',base/'core.o'],check=True)
        subprocess.run([cpp,'-std=c++17',*flags,'-shared',PORT/'mod_ece_head_mesh.cpp',base/'core.o','-o',base/'head.so'],check=True)
        cls.lib=C.CDLL(str(base/'head.so'))
        cls.lib.skyrim_ece_encode_head_nif.argtypes=[C.POINTER(Mesh),Reader,P,C.POINTER(P),C.POINTER(C.c_size_t)]

    def encode(self,assets,mutation=None):
        m=Mesh()
        keep=[]
        for i,(path,blob) in enumerate(assets.items()):
            name,n,nt,xyz,inds=shape_source(blob)
            s=m.shapes[i]
            s.model=path; s.face=i==0; s.name=name; s.n=n; s.nt=nt
            s.local[0]=s.local[4]=s.local[8]=s.local[12]=1
            xyz[2]+=.3125
            v=(F*(3*n))(*xyz); idx=(H*(nt*3))(*inds)
            keep.extend((v,idx)); s.indices=idx; s.xyz=v
            m.count+=1
        if mutation:
            mutation(m)
        @Reader
        def read(_,name,data,length):
            if name not in assets:
                return errno.ENOENT
            raw=assets[name]; p=self.libc.malloc(len(raw)); C.memmove(p,raw,len(raw))
            data[0]=p; length[0]=len(raw); return 0
        data=P(); size=C.c_size_t()
        err=self.lib.skyrim_ece_encode_head_nif(C.byref(m),read,None,C.byref(data),C.byref(size))
        try:
            return err,C.string_at(data,size.value) if data else None
        finally:
            self.libc.free(data)

    def test_authored_head(self):
        assets={b'head.nif':sample()}
        err,out=self.encode(assets)
        self.assertEqual(err,0)
        _,blocks=unpack_nif(out)
        self.assertEqual([t for t,b in blocks],['BSFadeNode','NiNode','NiTriShape','NiTriShapeData'])
        _,_,_,xyz,idx=shape_source(out)
        self.assertEqual(xyz,[0,0,.3125,1,0,0,2,0,0])
        self.assertEqual(idx,(0,1,2))
        self.assertEqual(self.encode(assets,lambda m:setattr(m.shapes[0],'model',b'missing.nif')),(errno.ENOENT,None))
        self.assertEqual(self.encode(assets,lambda m:setattr(m.shapes[0],'face',False)),(errno.ESTALE,None))
        self.assertEqual(self.encode(assets,lambda m:m.shapes[0].indices.__setitem__(1,0)),(errno.ESTALE,None))

    def test_owned_khajiit_mouths(self):
        directory=os.environ.get('SKYRIM_TEST_ECE_EXPORT_DATA')
        if not directory:
            self.skipTest("Set SKYRIM_TEST_ECE_EXPORT_DATA to the privately extracted original models")
        for head,eyes,mouth in [('maleheadkhajiit','eyeskhajiit','mouthkhajiit'),
                                ('femaleheadkhajiit','eyeskhajiitfemale','mouthkhajiitfemale')]:
            with self.subTest(head=head):
                assets={name.encode(): (Path(directory)/(name+'.nif')).read_bytes() for name in (head,eyes,mouth)}
                err,out=self.encode(assets)
                self.assertEqual(err,0)
                names,blocks=unpack_nif(out)
                self.assertEqual(sum(kind=='NiTriShape' for kind,_ in blocks),3)
                if mouth=='mouthkhajiit':
                    source_names,source_blocks=unpack_nif(assets[mouth.encode()])
                    data=next(b for k,b in source_blocks if k=='BSWArray')
                    index=next(i for i,(k,b) in enumerate(blocks) if k=='BSWArray')
                    cloned=blocks[index][1]
                    self.assertEqual(cloned[4:],data[4:])
                    self.assertEqual(names[struct.unpack_from('<I',cloned)[0]],source_names[struct.unpack_from('<I',data)[0]])
                    self.assertTrue(any(k=='NiTriShape' and struct.unpack_from('<II',b,4)==(1,index) for k,b in blocks))

    def test_owned_five_parts(self):
        directory=os.environ.get('SKYRIM_TEST_ECE_EXPORT_DATA')
        if not directory:
            self.skipTest("Set SKYRIM_TEST_ECE_EXPORT_DATA to the privately extracted original models")
        assets={f.encode(): (Path(directory)/f).read_bytes() for f in
                ('femalehead.nif','eyesfemale.nif','mouthhumanf.nif','femalebrows.nif','hairlonghumanm.nif')}
        err,out=self.encode(assets)
        self.assertEqual(err,0)
        names,blocks=unpack_nif(out)
        self.assertEqual(sum(t=='NiTriShape' for t,_ in blocks),5)
        for blob in assets.values():
            name,n,nt,xyz,indices=shape_source(blob)
            _,s=next(b for b in blocks if b[0]=='NiTriShape' and names[struct.unpack_from('<I',b[1])[0]]==name)
            extras=struct.unpack_from('<I',s,4)[0]
            data=blocks[struct.unpack_from('<I',s,72+4*extras)[0]][1]
            actual=struct.unpack_from(f'<{n*3}f',data,9)
            xyz[2]=F(xyz[2]+.3125).value
            self.assertEqual(tuple(xyz),actual)
        self.assertIn('BSDismemberSkinInstance',{t for t,_ in blocks})

        def material_and_normal(m):
            hair=m.shapes[4]
            hair.kind=6
            hair.tint[:]=(.125,.25,.5)
            hair.has_textures=True
            hair.textures[0].value=b'textures/test/new-hair.dds'
            # Normals, binormals and tangents are separate arrays in LE.
            normals=(F*(3*hair.n*3))()
            normals[0]=.75
            hair.normals=normals
            hair.arrays=3

        err,result=self.encode(assets,material_and_normal)
        self.assertEqual(err,0)
        names,blocks=unpack_nif(result)
        hair_name=shape_source(assets[b'hairlonghumanm.nif'])[0]
        _,shape=next(b for b in blocks if b[0]=='NiTriShape' and names[struct.unpack_from('<I',b[1])[0]]==hair_name)
        shader=blocks[struct.unpack_from('<I',shape,len(shape)-8)[0]][1]
        self.assertEqual(struct.unpack_from('<3f',shader,len(shader)-12),(.125,.25,.5))
        self.assertTrue(any(b'textures/test/new-hair.dds' in body for kind,body in blocks if kind=='BSShaderTextureSet'))
        extras=struct.unpack_from('<I',shape,4)[0]
        vertices=blocks[struct.unpack_from('<I',shape,72+4*extras)[0]][1]
        n=struct.unpack_from('<H',vertices,4)[0]
        self.assertEqual(struct.unpack_from('<f',vertices,9+12*n+7)[0],.75)
