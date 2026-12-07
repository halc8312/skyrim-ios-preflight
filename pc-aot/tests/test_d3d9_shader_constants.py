"""Exercise the pinned D3D9 constant setter and staged replacement against the same draws."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

from test_d3d9_lock_timing import ROOT, SOURCE, adapter, flags


def setter(source):
    declaration = source.index('HRESULT D3D9DeviceEx::SetShaderConstants(')
    start = source.rindex('  template <', 0, declaration)
    end = source.index('\n  }', declaration) + len('\n  }')
    return source[start:end].replace('D3D9DeviceEx::SetShaderConstants(', 'set(')


class ShaderConstantTests(unittest.TestCase):
    def test_real_setters_and_draw_bytes(self):
        compiler = shutil.which(os.environ.get('CXX', 'c++'))
        if not compiler:
            self.skipTest('Native C++ compiler required')
        name = 'src/d3d9/d3d9_device.cpp'
        source = (SOURCE / name).read_text()
        update = (SOURCE / 'src/d3d9/d3d9_state.h').read_text()
        start = update.rindex('  template <', 0, update.index('HRESULT UpdateStateConstants('))
        end = update.index('  struct Direct3DState9', start)
        with tempfile.TemporaryDirectory(prefix='shader-constants-') as tmp:
            work = Path(tmp)
            (work / 'pinned.inc').write_text(setter(source))
            (work / 'staged.inc').write_text(setter(adapter.adapt(name, source)))
            (work / 'update.inc').write_text(update[start:end])
            executable = work / 'constants'
            subprocess.run([compiler, '-std=c++17', '-O2', '-Wno-deprecated-declarations', *flags(),
                            '-I', str(work), '-I', str(SOURCE / 'src/util'), '-I', str(SOURCE / 'include'),
                            str(ROOT / 'tests/native/test_d3d9_shader_constants.cpp'),
                            '-o', str(executable)], check=True)
            subprocess.run([str(executable)], check=True)

    @unittest.skipUnless(os.getenv('SKYRIM_TEST_PINNED_DXVK_BUILD') and shutil.which('xvfb-run'),
                         'Set SKYRIM_TEST_PINNED_DXVK_BUILD to an existing Linux Makefile build of the pinned DXVK')
    def test_vulkan_pixel_readback(self):
        build = Path(os.environ['SKYRIM_TEST_PINNED_DXVK_BUILD']).resolve()
        address = build / 'CMakeFiles/dxvk_d3d9.dir'
        flags_by_name = dict(row.split(' = ', 1) for row in (address / 'flags.make').read_text().splitlines() if ' = ' in row)
        compile_flags = [arg for key in ('CXX_DEFINES', 'CXX_INCLUDES', 'CXX_FLAGS') for arg in shlex.split(flags_by_name[key])]
        link = shlex.split((address / 'link.txt').read_text())
        device_obj = 'CMakeFiles/dxvk_d3d9.dir/src/d3d9/d3d9_device.cpp.o'
        source_name = 'src/d3d9/d3d9_device.cpp'
        source = (SOURCE / source_name).read_text()
        built_src = next(line.split(': ', 1)[1] for line in (address / 'build.make').read_text().splitlines()
                         if line.endswith('/src/d3d9/d3d9_device.cpp') and ': /' in line)
        self.assertEqual(Path(built_src).read_text(), source, 'The existing library must use the pinned D3D9 device.')
        old_set = setter(source)
        staged = adapter.adapt(source_name, source)
        new_set = setter(staged)
        def fvf_setter(text):
            start = text.index('  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetFVF(')
            return text[start:text.index('  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetFVF(', start)]
        # Compile the two actual device translation units and share the unchanged objects.
        # Count actual allocSlice/invalidation operations before the upload.
        before = '    constSet.dirty = false;'
        self.assertEqual(source.count(before), 1)
        instrumented = ('static unsigned long queryCount = 0;\nextern "C" unsigned long constantUploads() { return queryCount; }\n'
                        + source.replace(before, before + '\n    ++queryCount;'))
        with tempfile.TemporaryDirectory(prefix='d3d9-constants-vk-') as tmp:
            temp = Path(tmp)
            results = []
            for variant, body, fvf in [('pinned', old_set, fvf_setter(source)), ('staged', new_set, fvf_setter(staged))]:
                stage = temp / variant
                stage.mkdir()
                unit = stage / 'device.cpp'
                qualified = lambda text: text.replace('HRESULT set(', 'HRESULT D3D9DeviceEx::SetShaderConstants(')
                fvf = fvf.replace('    auto iter = m_fvfTable.find(FVF);', '    ++fvfTableLookups;\n    auto iter = m_fvfTable.find(FVF);')
                unit.write_text('static unsigned fvfTableLookups;\nextern "C" unsigned fvfLookups() { return fvfTableLookups; }\n'
                                + instrumented.replace(qualified(old_set), qualified(body)).replace(fvf_setter(source), fvf))
                obj = stage / 'device.o'
                subprocess.run([link[0], *compile_flags, '-c', str(unit), '-o', str(obj)], check=True, cwd=build)
                command = link[:]
                command[command.index(device_obj)] = str(obj)
                command[command.index('-o')+1] = str(stage / 'libdxvk_d3d9.so')
                subprocess.run(command, check=True, cwd=build)
                exe = stage / 'pixels'
                subprocess.run([link[0], *compile_flags, str(ROOT / 'tests/native/test_d3d9_constant_pixels.cpp'),
                                '-L', str(stage), '-ldxvk_d3d9', '-lSDL2', '-Wl,-rpath,' + str(stage),
                                '-o', str(exe)], check=True)
                config = stage / 'dxvk.conf'
                config.write_text('d3d9.floatEmulation = True\n')
                env = dict(os.environ, DXVK_STATE_CACHE='0', DXVK_CONFIG_FILE=str(config), DXVK_LOG_LEVEL='none')
                output = subprocess.check_output(['xvfb-run', '-a', str(exe)], cwd=stage, env=env, text=True)
                result = next(line for line in output.splitlines() if line.startswith('pixel_checksum='))
                print(variant, result, flush=True)
                fields = dict(token.split('=') for token in result.split())
                fvf_result = next(line for line in output.splitlines() if line.startswith('fvf_lookups='))
                print(variant, fvf_result, flush=True)
                fvf_fields = dict(token.split('=') for token in fvf_result.split())
                self.assertEqual(fvf_fields['fvf_pixels'], '1024')
                results.append((fields['pixel_checksum'], int(fields['uploads']), int(fvf_fields['fvf_lookups'])))
            self.assertEqual(results[0][0], results[1][0])
            self.assertLess(results[1][1], results[0][1])
            self.assertEqual((results[0][2], results[1][2]), (64, 8))


if __name__ == '__main__':
    unittest.main()
