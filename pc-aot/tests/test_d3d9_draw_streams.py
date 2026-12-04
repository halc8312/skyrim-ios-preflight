"""Compare the pinned and staged D3D9 vertex-upload commands on the host."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_d3d9_lock_timing import ROOT, SOURCE, adapter, flags


def parts(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)]


def draw_methods(source):
    setter = parts(source, '    auto& vbo = m_state.vertexBuffers[StreamNumber];', '    return D3D_OK;')
    prepare = source.split('void D3D9DeviceEx::PrepareDraw(', 1)[1]
    draw = parts(prepare, '    auto flushUploadStream' if 'auto flushUploadStream' in prepare
                 else '    for (uint32_t i', '    const uint32_t usedSamplerMask')
    resets = [parts(source.split(f'D3D9DeviceEx::{kind}(', 1)[1],
                    '    m_state.vertexBuffers[0].vertexBuffer = nullptr;', '    return D3D_OK;')
              for kind in ('DrawPrimitiveUP', 'DrawIndexedPrimitiveUP')]
    # Strip only the index-buffer unbind; this test compares vertex streams.
    resets[1] = resets[1].split('    m_state.indices = nullptr;')[0]
    return (f'void set(unsigned StreamNumber, Buffer* buffer, unsigned OffsetInBytes, unsigned Stride) {{\n{setter}}}\n'
            f'void draw() {{\n{draw}}}\nvoid up() {{\n{resets[0]}}}\nvoid indexedUp() {{\n{resets[1]}}}\n')


def texture_methods(source):
    begin = '  auto D3D9DeviceEx::MakeTextureBind(' if 'D3D9DeviceEx::MakeTextureBind(' in source else '  void D3D9DeviceEx::BindTexture('
    binds = parts(source, begin, '  void D3D9DeviceEx::UndirtySamplers(')
    update = parts(source, '  void D3D9DeviceEx::UndirtyTextures(', '  void D3D9DeviceEx::MarkTextureBindingDirty(')
    return (binds + update).replace('D3D9DeviceEx::', '')


def command_chunk_methods():
    directory = SOURCE / 'src/dxvk'
    header = (directory / 'dxvk_cs.h').read_text()
    source = (directory / 'dxvk_cs.cpp').read_text()
    # Only the actual command object/chunk definitions need to see our recording context.
    classes = parts(header, '  class DxvkCsCmd {', '  class DxvkCsChunkPool {').rsplit('};', 1)[0] + '};\n'
    methods = parts(source, '  DxvkCsChunk::DxvkCsChunk()', '  DxvkCsChunkPool::DxvkCsChunkPool()')
    return classes + methods


class DrawStreamTests(unittest.TestCase):
    def test_live_stateblock_path_and_upload_predicate(self):
        root = SOURCE / 'src/d3d9'
        source = adapter.adapt('src/d3d9/d3d9_device.cpp', (root / 'd3d9_device.cpp').read_text())
        setter = parts(source, 'D3D9DeviceEx::SetStreamSource(', 'D3D9DeviceEx::GetStreamSource(')
        self.assertLess(setter.index('StreamNumber >= caps::MaxStreams'), setter.index('m_uploadEligibleStreams'))
        self.assertLess(setter.index('return m_recorder->SetStreamSource'), setter.index('m_uploadEligibleStreams'))
        self.assertIn('dst->SetStreamSource(', (root / 'd3d9_stateblock.h').read_text())
        self.assertIn('return m_desc.Pool != D3DPOOL_DEFAULT && !m_dirtyRange.IsDegenerate();',
                      (root / 'd3d9_common_buffer.h').read_text())

    def compare(self, get_methods, native):
        compiler = shutil.which(os.environ.get('CXX', 'c++'))
        if not compiler:
            self.skipTest('Native C++ compiler needed')
        name = 'src/d3d9/d3d9_device.cpp'
        old = (SOURCE / name).read_text()
        new = adapter.adapt(name, old)
        with tempfile.TemporaryDirectory(prefix='d3d9-draw-streams-') as tmp:
            work = Path(tmp)
            for variant, source in [('reference', old), ('candidate', new)]:
                (work / f'{variant}.inc').write_text(get_methods(source))
            if get_methods is texture_methods:
                (work / 'command_chunk.inc').write_text(command_chunk_methods())
            exe = work / 'draw-streams'
            subprocess.run([compiler, '-std=c++17', '-O2', '-Wno-deprecated-declarations', *flags(),
                            '-I', str(work), '-I', str(SOURCE / 'src/util'), '-I', str(SOURCE / 'include'),
                            str(ROOT / 'tests/native' / native), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_upload_and_bind_sequences_match_pinned_device(self):
        self.compare(draw_methods, 'test_d3d9_draw_streams.cpp')

    def test_deferred_image_binds_keep_views_order_and_boundaries(self):
        self.compare(texture_methods, 'test_d3d9_texture_commands.cpp')


if __name__ == '__main__':
    unittest.main()
