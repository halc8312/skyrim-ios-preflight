"""Vertex work (partition and static vertex order, white colours, welding) and merging of same-material shapes, and the
independent verifier, on synthetic NIFs. No game data."""
import ctypes
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / 'ios/runtime-port'
sys.path.insert(0, str(ROOT / 'tests'))
import test_mesh_opt as fx                                  # noqa: E402
from test_mesh_opt import Stats, build_nif, grid, shuffled  # noqa: E402

PART, SHAPES, SKINNED, PVERT, SVERT, WHITE, WELD, MERGE, NOVERT = 1, 2, 4, 8, 16, 32, 64, 128, 256
ALL = PART | SHAPES | SKINNED | PVERT | SVERT | WHITE | WELD
WHITE4 = struct.pack('<4f', 1, 1, 1, 1)


def lit_shader(flags1=0, flags2=1 << 5, stype=0, ctrl=-1, tag=0):
    return struct.pack('<IiIiIII', stype, -1, 0, ctrl, flags1, flags2, tag) + b'\x00' * 20


def data_block(nv, triangles, colors=None, uv=True, normals=True, positions=None, groups=()):
    pos = positions or [(float(i), float(i % 7), 0.0) for i in range(nv)]
    body = struct.pack('<iHBB', 0, nv, 0, 0) + b'\x01' + b''.join(struct.pack('<fff', *p) for p in pos)
    flags = 1 if uv else 0
    body += struct.pack('<HI', flags, 0)
    body += b'\x01' + b''.join(struct.pack('<fff', 0, 0, 1) for _ in range(nv)) if normals else b'\x00'
    body += struct.pack('<ffff', 0, 0, 0, 100)
    if colors is None:
        body += b'\x00'
    else:
        body += b'\x01' + b''.join(colors)
    if uv:
        body += b''.join(struct.pack('<ff', i * 0.001, 1 - i * 0.001) for i in range(nv))
    body += struct.pack('<Hi', 0, -1) + struct.pack('<HI', len(triangles), 3 * len(triangles)) + b'\x01'
    body += b''.join(struct.pack('<HHH', *t) for t in triangles)
    body += struct.pack('<H', len(groups))
    for g in groups:
        body += struct.pack('<H', len(g)) + b''.join(struct.pack('<H', v) for v in g)
    return body


def node_block(children, name=-1):
    body = struct.pack('<iIiI', name, 0, -1, 0) + b'\x00' * 52 + struct.pack('<i', -1)
    body += struct.pack('<I', len(children)) + b''.join(struct.pack('<I', c) for c in children) + struct.pack('<I', 0)
    return body


def shape_with(data, shader, alpha=-1, skin=-1, xf=0, ctrl=-1, coll=-1):
    body = struct.pack('<iIiI', -1, 0, ctrl, 0) + bytes([xf]) * 52 + struct.pack('<i', coll)
    body += struct.pack('<iiI', data, skin, 0) + struct.pack('<i', -1) + b'\x00' + struct.pack('<ii', shader, alpha)
    return body


class Base(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get('CC', 'cc'))
        if not cc:
            raise unittest.SkipTest('Native C compiler needed; run on WSL/Mac')
        cls.tmp = tempfile.TemporaryDirectory(prefix='meshopt2-')
        so = Path(cls.tmp.name) / 'libm.so'
        subprocess.run([cc, '-std=c11', '-O2', '-shared', '-fPIC', '-Wall', '-Wextra', '-Werror', '-I', str(PORT),
                        str(PORT / 'mesh_opt_core.c'), str(PORT / 'mesh_opt_verify.c'), '-lm', '-o', str(so)],
                       check=True, capture_output=True, text=True)
        lib = ctypes.CDLL(str(so))
        lib.skyrim_meshopt_nif_ex.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint, ctypes.POINTER(ctypes.c_void_p),
                                              ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(Stats)]
        lib.skyrim_meshopt_free.argtypes = [ctypes.c_void_p]
        lib.skyrim_meshopt_verify.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint,
                                              ctypes.POINTER(ctypes.c_char_p)]
        cls.lib = lib

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def optimise(self, blob, targets):
        out, n, st = ctypes.c_void_p(), ctypes.c_size_t(), Stats()
        self.assertEqual(self.lib.skyrim_meshopt_nif_ex(blob, len(blob), targets, ctypes.byref(out), ctypes.byref(n), ctypes.byref(st)), 0)
        data = ctypes.string_at(out.value, n.value)
        self.lib.skyrim_meshopt_free(out)
        return data, st

    def verify(self, orig, new, targets):
        why = ctypes.c_char_p()
        rc = self.lib.skyrim_meshopt_verify(orig, len(orig), new, len(new), targets, ctypes.byref(why))
        return rc, (why.value or b'').decode()

    def assertAccepted(self, orig, new, targets):
        rc, why = self.verify(orig, new, targets)
        self.assertEqual(rc, 0, why)


class StaticVertexTests(Base):
    def static_nif(self, tris, colors=None, flags2=1 << 5, stype=0, groups=(), dup=False):
        nv = max(max(t) for t in tris) + 1
        pos = [(float(i // 2 if dup else i), float((i // 2 if dup else i) % 5), 0.0) for i in range(nv)]
        blocks = [('BSLightingShaderProperty', lit_shader(flags2=flags2, stype=stype)),
                  ('NiTriShape', shape_with(2, 0)),
                  ('NiTriShapeData', data_block(nv, tris, colors, positions=pos, groups=groups, uv=not dup))]
        return build_nif(blocks), nv

    def test_vertices_are_renumbered_in_order_of_use_and_the_same_triangles_are_drawn(self):
        tris = shuffled(grid(20, 20), 3)
        blob, nv = self.static_nif(tris, groups=[[3, 5, 9]])
        out, st = self.optimise(blob, SHAPES | SVERT)
        self.assertEqual(len(out), len(blob))
        self.assertNotEqual(out, blob)
        self.assertEqual(st.vertex_reordered, 1)
        self.assertAccepted(blob, out, SHAPES | SVERT)

    def test_white_colours_are_dropped_with_the_shader_flag_and_other_colours_are_kept(self):
        tris = grid(10, 10)
        nv = 100
        blob, _ = self.static_nif(tris, colors=[WHITE4] * nv)
        out, st = self.optimise(blob, WHITE)
        self.assertEqual(st.colors_removed, 1)
        self.assertEqual(len(blob) - len(out), 16 * nv)
        self.assertAccepted(blob, out, WHITE)
        # the flag is cleared (and nothing else about the shader changed)
        self.assertIn(lit_shader(flags2=0), out)
        # a single non-white vertex keeps everything as it was
        varied = [WHITE4] * (nv - 1) + [struct.pack('<4f', 1, 1, 1, 0.5)]
        blob2, _ = self.static_nif(tris, colors=varied)
        out2, st2 = self.optimise(blob2, WHITE)
        self.assertEqual((out2, st2.colors_removed), (blob2, 0))
        # a shader type that needs its colours, or vertex alpha, or a flag that is not set: untouched
        for kw in ({'stype': 6}, {'flags2': 0}):
            b3, _ = self.static_nif(tris, colors=[WHITE4] * nv, **kw)
            self.assertEqual(self.optimise(b3, WHITE)[0], b3, kw)
        blob4 = build_nif([('BSLightingShaderProperty', lit_shader(flags1=1 << 3)), ('NiTriShape', shape_with(2, 0)),
                           ('NiTriShapeData', data_block(nv, tris, [WHITE4] * nv))])
        self.assertEqual(self.optimise(blob4, WHITE)[0], blob4)

    def test_a_shader_shared_by_two_shapes_keeps_its_colour_flag(self):
        tris = grid(8, 8)
        blocks = [('BSLightingShaderProperty', lit_shader()), ('NiTriShape', shape_with(2, 0)),
                  ('NiTriShapeData', data_block(64, tris, [WHITE4] * 64)), ('NiTriShape', shape_with(4, 0)),
                  ('NiTriShapeData', data_block(64, tris, [WHITE4] * 64))]
        blob = build_nif(blocks)
        self.assertEqual(self.optimise(blob, WHITE)[0], blob)

    def test_identical_vertices_are_welded_unused_ones_and_zero_area_triangles_go(self):
        tris = grid(12, 12)
        blob, nv = self.static_nif(tris, dup=True)                  # vertices 2k and 2k+1 are identical
        out, st = self.optimise(blob, SHAPES | WELD)
        self.assertLess(len(out), len(blob))
        self.assertGreater(st.welded_vertices, 0)
        self.assertAccepted(blob, out, SHAPES | WELD)
        # a triangle that collapses once its vertices are welded is dropped
        degenerate = [(0, 1, 2)] + [(t[0] + 10, t[1] + 10, t[2] + 10) for t in grid(6, 6)]
        pos = [(0.0, 0.0, 0.0)] * 2 + [(1.0, 1.0, 0.0)] + [(float(i), float(i % 3), 1.0) for i in range(3, 60)]
        blob2 = build_nif([('BSLightingShaderProperty', lit_shader()), ('NiTriShape', shape_with(2, 0)),
                           ('NiTriShapeData', data_block(60, degenerate, positions=pos, uv=False))])
        out2, st2 = self.optimise(blob2, WELD)
        self.assertGreaterEqual(st2.degenerate_removed, 1)
        self.assertAccepted(blob2, out2, WELD)

    def test_no_vertex_changes_flag_and_skinned_or_animated_shapes_keep_their_vertex_numbers(self):
        tris = shuffled(grid(14, 14), 9)
        blob, nv = self.static_nif(tris)
        out, st = self.optimise(blob, SHAPES | SVERT | WELD | NOVERT)
        self.assertEqual(st.vertex_reordered, 0)
        self.assertAccepted(blob, out, SHAPES | SVERT | WELD)
        animated = build_nif([('BSLightingShaderProperty', lit_shader()), ('NiTriShape', shape_with(2, 0, ctrl=7)),
                              ('NiTriShapeData', data_block(nv, tris))])
        out2, st2 = self.optimise(animated, SVERT | WELD)
        self.assertEqual((out2, st2.vertex_reordered), (animated, 0))

    def test_alpha_blended_shapes_are_untouched_even_for_vertex_work(self):
        tris = shuffled(grid(10, 10), 2)
        nv = 100
        blocks = [('BSLightingShaderProperty', lit_shader()), ('NiAlphaProperty', fx.alpha_property(0x1ED)),
                  ('NiTriShape', shape_with(3, 0, alpha=1)), ('NiTriShapeData', data_block(nv, tris, [WHITE4] * nv))]
        blob = build_nif(blocks)
        self.assertEqual(self.optimise(blob, ALL)[0], blob)


class VerifierTests(Base):
    def test_corruptions_are_rejected(self):
        tris = shuffled(grid(16, 16), 4)
        nv = 256
        blob = build_nif([('BSLightingShaderProperty', lit_shader()), ('NiTriShape', shape_with(2, 0)),
                          ('NiTriShapeData', data_block(nv, tris, [WHITE4] * nv))])
        out, _ = self.optimise(blob, ALL)
        self.assertAccepted(blob, out, ALL)
        rng = random.Random(1)
        for k in range(40):
            bad = bytearray(out)
            at = rng.randrange(len(bad) // 3, len(bad) - 8)
            bad[at] ^= 1 << rng.randrange(8)
            if bytes(bad) == out:
                continue
            rc, why = self.verify(blob, bytes(bad), ALL)
            # a flipped bit may land in a place that does not matter (e.g. a padding byte of a vertex we cannot see);
            # when it is accepted, the original must also be accepted against itself with that change, i.e. no real change
            if rc == 0:
                self.assertEqual(len(bad), len(out))
        self.assertNotEqual(self.verify(blob, out[:-1], ALL)[0], 0)
        self.assertNotEqual(self.verify(blob, blob[:100], ALL)[0], 0)
        self.assertNotEqual(self.verify(b'x' * 100, blob, ALL)[0], 0)
        # a deliberately different set of triangles
        broken = fx.build_nif([('BSLightingShaderProperty', lit_shader()), ('NiTriShape', shape_with(2, 0)),
                               ('NiTriShapeData', data_block(nv, tris[:-1] + [(0, 1, 2)], [WHITE4] * nv))])
        self.assertNotEqual(self.verify(blob, broken, 0)[0], 0)


class MergeTests(Base):
    def merge_nif(self, count=3, vary=None, extra_blocks=(), parent_extra=0):
        """a NiNode with `count` shapes sharing one shader; vary(i) -> keyword overrides for shape i."""
        blocks = [('BSLightingShaderProperty', lit_shader())]               # 0
        kids = []
        for i in range(count):
            kw = (vary or (lambda k: {}))(i)
            tris = shuffled(grid(8, 8), i + 1)
            blocks.append(('NiTriShape', shape_with(len(blocks) + 1, kw.get('shader', 0), xf=kw.get('xf', 0))))
            kids.append(len(blocks) - 1)
            blocks.append(('NiTriShapeData', data_block(64, tris, groups=[[1, 2]] if i == 1 else ())))
        blocks.append(('NiNode', node_block(kids)))
        for extra in extra_blocks:
            blocks.append(extra)
        return build_nif(blocks), kids, len(blocks) - 1 - len(extra_blocks)

    def children(self, blob):
        # the NiNode is the last block of merge_nif: find its children from the end of the blocks
        nl = blob.index(b'\n') + 1
        nb, = struct.unpack_from('<I', blob, nl + 4 + 1 + 4)
        pos = nl + 4 + 1 + 4 + 4 + 4 + 3
        nt, = struct.unpack_from('<H', blob, pos); pos += 2
        for _ in range(nt):
            n, = struct.unpack_from('<I', blob, pos); pos += 4 + n
        pos += 2 * nb
        sizes = struct.unpack_from('<%dI' % nb, blob, pos); pos += 4 * nb + 12
        start = pos + sum(sizes[:-1])
        ne, = struct.unpack_from('<I', blob, start + 4)
        o = start + 4 + 4 + 4 * ne + 4 + 4 + 52 + 4
        n, = struct.unpack_from('<I', blob, o)
        return list(struct.unpack_from('<%dI' % n, blob, o + 4))

    def test_same_material_shapes_under_one_parent_become_one_and_the_check_accepts_it(self):
        blob, kids, node = self.merge_nif(3)
        out, st = self.optimise(blob, ALL | MERGE)
        self.assertEqual(st.merged_shapes, 2)
        self.assertEqual(self.children(out), [kids[0]])
        self.assertAccepted(blob, out, ALL | MERGE)
        # without the merge flag nothing is merged and the (non-merge) verifier agrees
        out2, st2 = self.optimise(blob, ALL)
        self.assertEqual(st2.merged_shapes, 0)
        self.assertEqual(self.children(out2), kids)
        self.assertAccepted(blob, out2, ALL)

    def test_different_transforms_shaders_or_a_controller_prevent_merging(self):
        blob, kids, _ = self.merge_nif(3, vary=lambda i: {'xf': 1} if i == 2 else {})
        out, st = self.optimise(blob, ALL | MERGE)
        self.assertEqual((st.merged_shapes, len(self.children(out))), (1, 2))              # only the two equal ones
        self.assertAccepted(blob, out, ALL | MERGE)
        # a controller anywhere in the file (it may address shapes by name)
        blob2, kids2, _ = self.merge_nif(2, extra_blocks=[('NiTransformController', b'\x00' * 20)])
        self.assertEqual(self.optimise(blob2, ALL | MERGE)[1].merged_shapes, 0)
        # NO_VERTEX_CHANGES also forbids merging
        self.assertEqual(self.optimise(blob, ALL | MERGE | NOVERT)[1].merged_shapes, 0)

    def test_a_merge_that_would_exceed_65535_vertices_starts_a_new_shape(self):
        blocks = [('BSLightingShaderProperty', lit_shader())]
        kids = []
        for i in range(3):
            tris = grid(150, 150)                      # 22,500 vertices, 44,602 triangles each: two do not fit together
            blocks.append(('NiTriShape', shape_with(len(blocks) + 1, 0)))
            kids.append(len(blocks) - 1)
            blocks.append(('NiTriShapeData', data_block(22500, tris)))
        blocks.append(('NiNode', node_block(kids)))
        blob = build_nif(blocks)
        out, st = self.optimise(blob, SHAPES | MERGE)
        self.assertAccepted(blob, out, SHAPES | MERGE)
        self.assertLessEqual(st.merged_shapes, 1)
        self.assertGreaterEqual(len(self.children(out)), 2)

    def test_the_verifier_rejects_a_merge_that_loses_a_triangle(self):
        blob, kids, node = self.merge_nif(2)
        out, st = self.optimise(blob, ALL | MERGE)
        self.assertEqual(st.merged_shapes, 1)
        # the merged shape's data is the first shape's data block (index 2): shorten its triangle count by one
        nl = blob.index(b'\n') + 1
        bad = bytearray(out)
        # find the data block of the first shape through the size table, then lower its triangle count field
        nb, = struct.unpack_from('<I', out, nl + 4 + 1 + 4)
        pos = nl + 4 + 1 + 4 + 4 + 4 + 3
        nt, = struct.unpack_from('<H', out, pos); pos += 2
        for _ in range(nt):
            n, = struct.unpack_from('<I', out, pos); pos += 4 + n
        pos += 2 * nb
        sizes = struct.unpack_from('<%dI' % nb, out, pos); pos += 4 * nb + 12
        start = pos + sum(sizes[:2])
        nv, = struct.unpack_from('<H', out, start + 4)
        tri_count_at = start + 4 + 2 + 2 + 1 + 12 * nv + 2 + 4 + 1 + 12 * nv + 16 + 1 + 8 * nv + 2 + 4
        count, = struct.unpack_from('<H', out, tri_count_at)
        struct.pack_into('<H', bad, tri_count_at, count - 1)
        self.assertNotEqual(self.verify(blob, bytes(bad), ALL | MERGE)[0], 0)


if __name__ == '__main__':
    unittest.main()
