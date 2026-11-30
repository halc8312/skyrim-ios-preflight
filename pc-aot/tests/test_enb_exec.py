"""ENB effect execution on a real D3D9 device (native DXVK on a Vulkan driver), compared pixel by pixel.

Needs a built experiments/enb-exec binary (see its README.md). Set SKYRIM_ENB_EXEC_TEST to that
enb_exec_test binary; Vulkan needs a driver (for example VK_ICD_FILENAMES for lavapipe) and a display
(xvfb-run). Without the variable the check is skipped.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"


class EnbExecTests(unittest.TestCase):
    def test_common_d3d9_compiler_callback(self):
        cxx = shutil.which(os.environ.get("CXX", "c++"))
        if os.name != "posix" or not cxx:
            self.skipTest("A POSIX C++ compiler is required.")
        vendor = Path(os.environ.get("SKYRIM_SKYDREAM_SOURCE", ROOT / "vendor/skydream")) / "third_party"
        native = vendor / "dxvk/include/native"
        vkd3d = vendor / "vkd3d/include"
        if not (native / "directx/d3d9.h").is_file() or not (vkd3d / "vkd3d_shader.h").is_file():
            self.skipTest("Set SKYRIM_SKYDREAM_SOURCE to the pinned Skydream checkout.")
        flags = []
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]

        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "test_enb_shader_compile"
            subprocess.run([
                cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-DDXVK_NATIVE", "-D_WIN32_WINNT=0x0a00",
                *flags, "-I", PORT, "-isystem", native / "directx", "-isystem", native / "windows",
                "-isystem", native, "-isystem", vkd3d, PORT / "enb_shader_compile.cpp",
                ROOT / "tests/native/test_enb_shader_compile.cpp", "-o", binary,
            ], check=True, timeout=120)
            subprocess.run([binary], check=True, timeout=10)

    def test_effects_render_expected_pixels(self):
        binary = os.environ.get("SKYRIM_ENB_EXEC_TEST")
        if not binary or not Path(binary).is_file():
            self.skipTest("Set SKYRIM_ENB_EXEC_TEST to the built enb_exec_test (experiments/enb-exec/README.md).")
        command = [binary]
        if not os.environ.get("DISPLAY") and shutil.which("xvfb-run"):
            command = ["xvfb-run", "-a", binary]
        env = dict(os.environ, SDL_VIDEODRIVER=os.environ.get("SDL_VIDEODRIVER", "x11"))
        run = subprocess.run(command, capture_output=True, text=True, timeout=600, env=env)
        self.assertEqual(run.returncode, 0, run.stdout[-2000:] + run.stderr[-2000:])
        self.assertIn("Verified 24 ENB effect checks", run.stdout)


if __name__ == "__main__":
    unittest.main()
