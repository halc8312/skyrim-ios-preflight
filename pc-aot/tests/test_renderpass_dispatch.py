"""Trace the staged DXVK render-pass descriptors on a native Vulkan device.

Set SKYRIM_TEST_NATIVE_DXVK_BUILD to the dxvk CMake build directory from
the native D3D9 experiment. Select the Vulkan ICD as usual. On a headless
Linux host, run the unittest under xvfb-run with SDL_VIDEODRIVER=x11.
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "ios/dependencies"))
import prepare_dxvk


class VulkanRenderPassDispatchTest(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("SKYRIM_TEST_NATIVE_DXVK_BUILD"), "requires native DXVK and Vulkan")
    def test_discard_descriptors_and_cache(self):
        build = Path(os.environ["SKYRIM_TEST_NATIVE_DXVK_BUILD"]).resolve(strict=True)
        flags = {}
        for line in (build / "CMakeFiles/dxvk_d3d9.dir/flags.make").read_text().splitlines():
            if " = " in line:
                name, values = line.split(" = ", 1)
                flags[name] = shlex.split(values)
        native_source = next(Path(i[2:]).parents[1] for i in flags["CXX_INCLUDES"] if i.endswith("/src/dxvk"))
        with tempfile.TemporaryDirectory() as temp:
            stage = Path(temp) / "dxvk"
            prepare_dxvk.stage(native_source, stage)
            includes = [arg.replace(str(native_source) + "/", str(stage) + "/") for arg in flags["CXX_INCLUDES"]]
            exe = Path(temp) / "capture"
            sdl = shlex.split(subprocess.check_output(["pkg-config", "--libs", "sdl2"], text=True))
            subprocess.run([os.environ.get("CXX", "c++"), *flags["CXX_DEFINES"], *includes, *flags["CXX_FLAGS"],
                            "-std=c++17", "-O0", "-I", str(ROOT / "ios/runtime-port"),
                            "-I", str(ROOT / "ios/dependencies"), str(stage / "src/dxvk/dxvk_renderpass.cpp"),
                            str(ROOT / "tests/native/test_renderpass_dispatch.cpp"), "-L", str(build),
                            "-Wl,-rpath," + str(build), "-ldxvk_d3d9", *sdl, "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
