"""Triangle reordering of Skyrim LE meshes: the portable core and the NIF walker, on synthetic data only.

No game files are used. A minimal NIF 20.2.0.7 (user version 12, BS version 83) is built here with the
blocks the walker reads, so the exact byte layout it relies on is exercised end to end.
"""
import ctypes
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / 'ios/runtime-port'

PART, SHAPES, SKINNED = 1, 2, 4


class Stats(ctypes.Structure):
    _fields_ = [(n, ctypes.c_uint) for n in ("shapes", "partitions", "reordered", "kept_worse", "skipped_blend",
                                              "skipped_other", "unreadable")] + \
               [(n, ctypes.c_double) for n in ("triangles", "acmr_before", "acmr_after")] + \
               [(n, ctypes.c_uint) for n in ("vertex_reordered", "colors_removed", "welded_vertices", "degenerate_removed", "merged_shapes")] + \
               [(n, ctypes.c_double) for n in ("vertices_before", "vertices_after")]


def compiler(case):
    cc = shutil.which(os.environ.get('CC', 'cc'))
    if not cc:
        case.skipTest('Native C compiler needed; run on WSL/Mac')
    return cc


class NativeTests(unittest.TestCase):
    def test_core_under_sanitizers(self):
        cc = compiler(self)
        with tempfile.TemporaryDirectory(prefix='meshopt-') as tmp:
            binary = Path(tmp) / 'run'
            flags = ['-std=c11', '-D_POSIX_C_SOURCE=200809L', '-O2', '-Wall', '-Wextra', '-Werror']
            if os.getenv('SKYRIM_TEST_SANITIZERS') == '1':
                flags += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
            subprocess.run([cc, *flags, '-I', str(PORT), str(PORT / 'mesh_opt_core.c'),
                            str(ROOT / 'tests/native/test_mesh_opt_core.c'), '-lm', '-o', str(binary)],
                           check=True, capture_output=True, text=True, timeout=120)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('mesh_opt_core=PASS', result.stdout)


# ---- a minimal NIF ---------------------------------------------------------------------------------

def shortless():
    return b'\x00'


def lighting_shader():
    return b'\x00' * 24


def alpha_property(flags):
    return struct.pack('<iIiHB', -1, 0, -1, flags, 128)


def shape_block(data, skin, shader, alpha, segments=None):
    body = struct.pack('<iIiI', -1, 0, -1, 0) + b'\x00' * 52 + struct.pack('<i', -1)
    body += struct.pack('<iiI', data, skin, 0) + struct.pack('<i', -1) + b'\x00' + struct.pack('<ii', shader, alpha)
    if segments is not None:
        body += struct.pack('<I', len(segments))
        for first_triangle, count in segments:
            body += struct.pack('<BII', 0, first_triangle * 3, count)
    return body


def shape_data(nv, triangles):
    body = struct.pack('<iHBB', 0, nv, 0, 0) + b'\x01' + b''.join(struct.pack('<fff', i, 0, 0) for i in range(nv))
    body += struct.pack('<HI', 0, 0) + b'\x00' + b'\x00' * 16 + b'\x00'
    body += struct.pack('<Hi', 0, -1) + struct.pack('<HI', len(triangles), 3 * len(triangles)) + b'\x01'
    body += b''.join(struct.pack('<HHH', *t) for t in triangles)
    return body + struct.pack('<H', 0)


def skin_instance(partition):
    return struct.pack('<iiiII', -1, partition, -1, 0, 0)


def skin_partition(nv, triangles):
    body = struct.pack('<I', 1) + struct.pack('<HHHHH', nv, len(triangles), 0, 0, 4)
    body += b'\x00' + b'\x00' + b'\x01' + b''.join(struct.pack('<HHH', *t) for t in triangles) + b'\x00' + struct.pack('<H', 0)
    return body


def build_nif(blocks, damage_size_of=None):
    """blocks: list of (type name, bytes)."""
    types = []
    for name, _ in blocks:
        if name not in types:
            types.append(name)
    head = b'Gamebryo File Format, Version 20.2.0.7\n' + struct.pack('<IBIII', 0x14020007, 1, 12, len(blocks), 83)
    head += shortless() * 3 + struct.pack('<H', len(types))
    for name in types:
        head += struct.pack('<I', len(name)) + name.encode()
    head += b''.join(struct.pack('<H', types.index(name)) for name, _ in blocks)
    sizes = [len(body) + (4 if i == damage_size_of else 0) for i, (_, body) in enumerate(blocks)]
    head += b''.join(struct.pack('<I', s) for s in sizes) + struct.pack('<III', 0, 0, 0)
    return head + b''.join(body for _, body in blocks) + struct.pack('<I', 0)


def grid(w, h):
    out = []
    for y in range(h - 1):
        for x in range(w - 1):
            a = y * w + x
            out += [(a, a + w, a + 1), (a + 1, a + w, a + w + 1)]
    return out


def shuffled(triangles, seed=7):
    t = list(triangles)
    random.Random(seed).shuffle(t)
    return t


def read_triangles(blob, offset, n):
    v = struct.unpack_from('<%dH' % (3 * n), blob, offset)
    return [tuple(v[3 * i:3 * i + 3]) for i in range(n)]


class WalkerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get('CC', 'cc'))
        if not cc:
            raise unittest.SkipTest('Native C compiler needed; run on WSL/Mac')
        cls.tmp = tempfile.TemporaryDirectory(prefix='meshopt-lib-')
        so = Path(cls.tmp.name) / 'libmeshopt.so'
        subprocess.run([cc, '-std=c11', '-O2', '-shared', '-fPIC', '-Wall', '-Wextra', '-Werror', '-I', str(PORT),
                        str(PORT / 'mesh_opt_core.c'), '-lm', '-o', str(so)], check=True, capture_output=True, text=True)
        cls.lib = ctypes.CDLL(str(so))
        cls.lib.skyrim_meshopt_nif.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint, ctypes.POINTER(Stats)]

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def walk(self, blob, targets):
        buf = ctypes.create_string_buffer(blob, len(blob))
        st = Stats()
        rc = self.lib.skyrim_meshopt_nif(buf, len(blob), targets, ctypes.byref(st))
        return rc, buf.raw[:len(blob)], st

    def offset_of_triangles(self, blob, block_index, kind):
        # recompute independently: the offset of block i from the header, then of the array inside it
        pos = blob.index(b'\n') + 1 + 4 + 1 + 4 + 4 + 4 + 3
        ntypes, = struct.unpack_from('<H', blob, pos)
        pos += 2
        for _ in range(ntypes):
            n, = struct.unpack_from('<I', blob, pos)
            pos += 4 + n
        nblocks, = struct.unpack_from('<I', blob, blob.index(b'\n') + 1 + 4 + 1 + 4)
        pos += 2 * nblocks
        sizes = struct.unpack_from('<%dI' % nblocks, blob, pos)
        pos += 4 * nblocks + 12
        start = pos + sum(sizes[:block_index])
        if kind == 'shape':
            nv, = struct.unpack_from('<H', blob, start + 4)
            return start + 4 + 2 + 2 + 1 + 12 * nv + 2 + 4 + 1 + 16 + 1 + 2 + 4 + 2 + 4 + 1
        return start + 4 + 10 + 3

    def opaque_blocks(self, tris, alpha_flags=None, segments=None, skinned=False):
        nv = max(max(t) for t in tris) + 1
        blocks = [('BSLightingShaderProperty', lighting_shader())]            # 0
        alpha = -1
        if alpha_flags is not None:
            blocks.append(('NiAlphaProperty', alpha_property(alpha_flags)))   # 1
            alpha = 1
        data_index = len(blocks) + 1
        shape_type = 'BSSegmentedTriShape' if segments is not None else 'NiTriShape'
        skin = len(blocks) + 2 if skinned else -1
        blocks.append((shape_type, shape_block(data_index, skin, 0, alpha, segments)))
        blocks.append(('NiTriShapeData', shape_data(nv, tris)))
        if skinned:
            blocks.append(('BSDismemberSkinInstance', skin_instance(len(blocks) + 1)))
            blocks.append(('NiSkinPartition', skin_partition(nv, tris)))
        return blocks, nv

    def test_opaque_shape_is_reordered_and_nothing_else_changes(self):
        tris = shuffled(grid(24, 24))
        blocks, nv = self.opaque_blocks(tris)
        blob = build_nif(blocks)
        rc, out, st = self.walk(blob, SHAPES)
        self.assertEqual(rc, 0)
        self.assertEqual((st.shapes, st.reordered, st.kept_worse, st.skipped_blend, st.unreadable), (1, 1, 0, 0, 0))
        self.assertLess(st.acmr_after, st.acmr_before * 0.6)
        self.assertEqual(len(out), len(blob))
        off = self.offset_of_triangles(blob, 2, 'shape')
        self.assertEqual(read_triangles(blob, off, len(tris)), tris)               # the offset is right
        new = read_triangles(out, off, len(tris))
        self.assertEqual(sorted(new), sorted(tris))                                # same ordered triples
        self.assertNotEqual(new, tris)
        masked_old = blob[:off] + blob[off + 6 * len(tris):]
        masked_new = out[:off] + out[off + 6 * len(tris):]
        self.assertEqual(masked_old, masked_new)                                   # every other byte is identical

    def test_targets_select_what_may_change(self):
        tris = shuffled(grid(16, 16))
        blocks, _ = self.opaque_blocks(tris)
        blob = build_nif(blocks)
        for targets in (0, PART, SKINNED):
            rc, out, st = self.walk(blob, targets)
            self.assertEqual(rc, 0)
            self.assertEqual(out, blob, targets)
            self.assertEqual(st.reordered, 0)
        rc, out, st = self.walk(blob, SHAPES | SKINNED | PART)
        self.assertNotEqual(out, blob)

    def test_alpha_blended_shapes_are_left_alone_but_alpha_tested_ones_are_not(self):
        tris = shuffled(grid(16, 16))
        blocks, _ = self.opaque_blocks(tris, alpha_flags=0x1ED)                    # blend enable bit set
        blob = build_nif(blocks)
        rc, out, st = self.walk(blob, SHAPES)
        self.assertEqual((rc, out, st.skipped_blend, st.reordered), (0, blob, 1, 0))
        blocks, _ = self.opaque_blocks(tris, alpha_flags=0x1EC)                    # test only (bit 0 clear)
        blob = build_nif(blocks)
        rc, out, st = self.walk(blob, SHAPES)
        self.assertEqual((st.skipped_blend, st.reordered), (0, 1))
        self.assertNotEqual(out, blob)

    def test_shape_without_a_lighting_shader_is_left_alone(self):
        tris = shuffled(grid(12, 12))
        blocks, _ = self.opaque_blocks(tris)
        blocks[0] = ('BSEffectShaderProperty', lighting_shader())
        blob = build_nif(blocks)
        rc, out, st = self.walk(blob, SHAPES)
        self.assertEqual((rc, out, st.skipped_other, st.reordered), (0, blob, 1, 0))

    def test_segmented_shape_never_moves_a_triangle_across_a_segment(self):
        tris = shuffled(grid(20, 20))
        half = len(tris) // 2
        blocks, _ = self.opaque_blocks(tris, segments=[(0, half), (half, len(tris) - half)])
        blob = build_nif(blocks)
        rc, out, st = self.walk(blob, SHAPES)
        self.assertEqual((rc, st.reordered), (0, 2))
        off = self.offset_of_triangles(blob, 2, 'shape')
        new = read_triangles(out, off, len(tris))
        self.assertEqual(sorted(new[:half]), sorted(tris[:half]))
        self.assertEqual(sorted(new[half:]), sorted(tris[half:]))
        self.assertNotEqual(new[:half], tris[:half])

    def test_segments_that_overlap_or_leave_the_array_are_refused(self):
        tris = shuffled(grid(12, 12))
        n = len(tris)
        for segments in ([(0, n), (n - 3, 3)], [(0, n + 1)], [(5, n)]):
            blocks, _ = self.opaque_blocks(tris, segments=segments)
            blob = build_nif(blocks)
            rc, out, st = self.walk(blob, SHAPES)
            self.assertEqual((rc, out, st.reordered, st.unreadable), (0, blob, 0, 1), segments)

    def test_skin_partitions_are_reordered_for_skinned_shapes(self):
        tris = shuffled(grid(18, 18))
        blocks, nv = self.opaque_blocks(tris, skinned=True)
        blob = build_nif(blocks)
        rc, out, st = self.walk(blob, PART)
        self.assertEqual((rc, st.partitions, st.reordered, st.unreadable), (0, 1, 1, 0))
        part = self.offset_of_triangles(blob, 4, 'partition')
        self.assertEqual(read_triangles(blob, part, len(tris)), tris)
        new = read_triangles(out, part, len(tris))
        self.assertEqual(sorted(new), sorted(tris))
        self.assertNotEqual(new, tris)
        data = self.offset_of_triangles(blob, 2, 'shape')
        self.assertEqual(out[data:data + 6 * len(tris)], blob[data:data + 6 * len(tris)])   # the data array was not asked for
        rc, out2, st2 = self.walk(blob, PART | SKINNED)
        self.assertEqual(st2.reordered, 2)
        self.assertEqual(sorted(read_triangles(out2, data, len(tris))), sorted(tris))

    def test_blocks_that_do_not_parse_to_their_size_are_counted_and_left_alone(self):
        tris = shuffled(grid(12, 12))
        blocks, _ = self.opaque_blocks(tris)
        blob = build_nif(blocks)
        # make the data block claim 4 more bytes than it has: it must not be touched
        blob_bad = build_nif(blocks[:2] + [('NiTriShapeData', blocks[2][1] + b'\x00\x00\x00\x00')])
        rc, out, st = self.walk(blob_bad, SHAPES)
        self.assertEqual((rc, out, st.reordered, st.unreadable), (0, blob_bad, 0, 1))
        # triangle indices outside the vertex count
        bad_tris = list(tris)
        bad_tris[3] = (0, 1, 60000)
        blocks2, _ = self.opaque_blocks(tris)
        blocks2[2] = ('NiTriShapeData', shape_data(144, bad_tris))
        blob2 = build_nif(blocks2)
        rc, out, st = self.walk(blob2, SHAPES)
        self.assertEqual((rc, out, st.reordered, st.unreadable), (0, blob2, 0, 1))

    def test_other_formats_and_truncations_are_rejected_without_reading_past_the_end(self):
        tris = shuffled(grid(10, 10))
        blocks, _ = self.opaque_blocks(tris, skinned=True)
        blob = build_nif(blocks)
        for cut in list(range(0, 200, 7)) + [len(blob) - 1, len(blob) - 5, len(blob) - 300]:
            rc, out, st = self.walk(blob[:cut], PART | SHAPES | SKINNED)
            if cut < 120:
                self.assertLess(rc, 0, cut)
        for old, new in ((b'20.2.0.7', b'20.2.0.8'),):
            rc, out, st = self.walk(blob.replace(old, new, 1), SHAPES)
        wrong_user = bytearray(blob)
        wrong_user[blob.index(b'\n') + 1 + 4 + 1] = 11                              # user version 11 is not Skyrim LE
        rc, out, st = self.walk(bytes(wrong_user), SHAPES)
        self.assertLess(rc, 0)
        self.assertEqual(out, bytes(wrong_user))
        special = bytearray(blob)
        special[blob.index(b'\n') + 1 + 4 + 1 + 4 + 4] = 100                         # BS version 100 is Special Edition
        rc, out, st = self.walk(bytes(special), SHAPES)
        self.assertLess(rc, 0)

    def test_two_shapes_sharing_one_data_block_are_not_touched(self):
        tris = shuffled(grid(12, 12))
        blocks, nv = self.opaque_blocks(tris)
        blocks.append(('NiTriShape', shape_block(2, -1, 0, -1)))
        blob = build_nif(blocks)
        rc, out, st = self.walk(blob, SHAPES)
        self.assertEqual((rc, out, st.reordered, st.skipped_other), (0, blob, 0, 2))


if __name__ == '__main__':
    unittest.main()
