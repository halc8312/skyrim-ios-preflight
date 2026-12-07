"""Compare the pinned sampler command stream with the iOS adapter."""
import importlib.util
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

from test_d3d9_lock_timing import ROOT, SOURCE, adapter, flags

DEVICE = 'src/d3d9/d3d9_device.cpp'
HEADER = 'src/d3d9/d3d9_device.h'


def section(source, start, end):
    return source[source.index(start):source.index(end, source.index(start))]


def sampler_methods(source):
    start = ('  auto D3D9DeviceEx::MakeSamplerBind(' if ' D3D9DeviceEx::MakeSamplerBind(' in source
             else '  void D3D9DeviceEx::BindSampler(')
    texture = ('  auto D3D9DeviceEx::MakeTextureBind(' if ' D3D9DeviceEx::MakeTextureBind(' in source
               else '  void D3D9DeviceEx::BindTexture(')
    return (section(source, start, texture),
            section(source, '  void D3D9DeviceEx::UndirtySamplers(', '  void D3D9DeviceEx::UndirtyTextures('))


def instrument(source):
    # Test-only counters, protecting reads across the producer and worker threads.
    counters = '''#include <atomic>
static std::atomic<unsigned> metrics[5]{};
extern "C" unsigned samplerMetric(unsigned i) { return metrics[i].load(); }
'''
    for body in sampler_methods(source):
        counted = body.replace('EmitCs(', '++metrics[0];\n    EmitCs(')
        counted = counted.replace('auto pair = m_samplers.find', '++metrics[1];\n      auto pair = m_samplers.find')
        counted = counted.replace('ctx->bindResourceSampler(', '++metrics[2];\n        ctx->bindResourceSampler(')
        counted = counted.replace('auto sampler = m_dxvkDevice->createSampler', '''
        ++metrics[3];
        if (cKey.AddressU == D3DTADDRESS_MIRROR && !metrics[4].load()) {
          ++metrics[4];
          throw DxvkError("authored sampler failure");
        }
        auto sampler = m_dxvkDevice->createSampler''')
        source = source.replace(body, counted)
    return counters + source


class SamplerCommandTests(unittest.TestCase):
    def test_sparse_masks_queue_and_retries(self):
        compiler = shutil.which(os.environ.get('CXX', 'c++'))
        if not compiler:
            self.skipTest('Native C++ compiler required')
        pinned = (SOURCE / DEVICE).read_text()
        with tempfile.TemporaryDirectory(prefix='sampler-cs-') as tmp:
            work = Path(tmp)
            for variant, src in [('pinned', pinned), ('staged', adapter.adapt(DEVICE, pinned))]:
                body, undirty = sampler_methods(src)
                # Stand-ins only for host state -> normalized sampler key/slot and Vulkan
                # creation info. Keep the real command body, map/cache, iteration and catch.
                a = body.index('    auto& state =')
                b = body.index('samplerInfo.second);', a) + len('samplerInfo.second);')
                body = body[:a] + '    auto key = keys[Sampler]; unsigned slot = Sampler;\n' + body[b:]
                a = body.index('      auto mipFilter =')
                b = body.index('      try {', a)
                body = body[:a] + '      auto info = cKey;\n' + body[b:]
                (work / (variant+'.inc')).write_text((body + undirty).replace('D3D9DeviceEx::',''))
            exe = work / 'samplers'
            subprocess.run([compiler,'-std=c++17','-O2','-Wno-deprecated-declarations',*flags(),
                            '-I',str(work),'-I',str(SOURCE/'src/util'),'-I',str(SOURCE/'include'),
                            str(ROOT/'tests/native/test_d3d9_sampler_commands.cpp'),'-o',str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    @unittest.skipUnless(os.getenv('SKYRIM_TEST_PINNED_DXVK_BUILD') and shutil.which('xvfb-run'),
                         'Set SKYRIM_TEST_PINNED_DXVK_BUILD to an existing Linux Makefile build of the pinned DXVK')
    def test_sampler_vulkan_pixels_and_creation_failure(self):
        build = Path(os.environ['SKYRIM_TEST_PINNED_DXVK_BUILD']).resolve()
        address = build/'CMakeFiles/dxvk_d3d9.dir'
        flag_vars = dict(row.split(' = ',1) for row in (address/'flags.make').read_text().splitlines() if ' = ' in row)
        compile_flags = [f for key in ('CXX_DEFINES','CXX_INCLUDES','CXX_FLAGS') for f in shlex.split(flag_vars[key])]
        link = shlex.split((address/'link.txt').read_text())
        built_unit = Path(next(row.split(': ',1)[1] for row in (address/'build.make').read_text().splitlines()
                               if row.endswith('/'+DEVICE) and ': /' in row))
        originals = {name:(SOURCE/name).read_text() for name in (DEVICE, HEADER)}
        built_root = built_unit.parents[2]
        for name, content in originals.items():
            self.assertEqual((built_root/name).read_text(),content)
        spec = importlib.util.spec_from_file_location('sampler_commands', ROOT/'ios/dependencies/sampler_commands.py')
        sampler_commands = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(sampler_commands)
        with tempfile.TemporaryDirectory(prefix='sampler-pixels-') as tmp:
            results = []
            for variant in ('pinned','staged'):
                stage = Path(tmp)/variant
                # Use a private copy of headers for the class's new private method
                # declaration. No members or virtuals are added to the existing ABI.
                shutil.copytree(built_root/'src',stage/'src')
                for name, content in originals.items():
                    if variant == 'staged':
                        content = sampler_commands.adapt(name,content,adapter.once)
                    (stage/name).write_text(instrument(content) if name == DEVICE else content)
                actual_flags = [f.replace(str(built_root/'src')+'/',str(stage/'src')+'/') for f in compile_flags]
                # Relative include paths in upstream headers refer to Vulkan/native headers.
                for directory in ('include','generated'):
                    (stage/directory).symlink_to(built_root/directory,target_is_directory=True)
                obj = stage/'device.o'
                subprocess.run([link[0],*actual_flags,'-c',str(stage/DEVICE),'-o',str(obj)],cwd=build,check=True)
                command = link[:]
                command[command.index('CMakeFiles/dxvk_d3d9.dir/'+DEVICE+'.o')] = str(obj)
                command[command.index('-o')+1] = str(stage/'libdxvk_d3d9.so')
                subprocess.run(command,cwd=build,check=True)
                exe = stage/'pixels'
                subprocess.run([link[0],*actual_flags,str(ROOT/'tests/native/test_d3d9_sampler_pixels.cpp'),
                                '-L',str(stage),'-ldxvk_d3d9','-lSDL2','-Wl,-rpath,'+str(stage),'-o',str(exe)],check=True)
                env = dict(os.environ,DXVK_STATE_CACHE='0',DXVK_LOG_LEVEL='none')
                output = subprocess.check_output(['xvfb-run','-a',str(exe)],cwd=stage,env=env,text=True)
                line = next(row for row in output.splitlines() if row.startswith('checksum='))
                print(variant,line,flush=True)
                results.append(dict(entry.split('=') for entry in line.split()))
            old, new = results
            for key in ('checksum','pixels','binds','creates','failures'):
                self.assertEqual(old[key],new[key],key)
            self.assertEqual(new['failures'],'1')
            for key in ('commands','lookups'):
                self.assertLess(int(new[key]),int(old[key]),key)
