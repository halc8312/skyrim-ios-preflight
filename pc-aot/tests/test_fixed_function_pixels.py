"""Optional offscreen A/B on Mesa using a completed Linux DXVK CMake build."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "ios/dependencies"))
import prepare_dxvk


class FixedFunctionPixelsTests(unittest.TestCase):
    def test_combiner_rgba(self):
        tree = os.environ.get("SKYRIM_TEST_NATIVE_DXVK_BUILD")
        if not tree or not shutil.which("xvfb-run"):
            self.skipTest("requires a Linux native DXVK Makefiles build, SDL2, Xvfb and Mesa Vulkan")
        build = Path(tree).resolve(strict=True)
        target = build / "CMakeFiles/dxvk_d3d9.dir"
        flags = dict(line.split(" = ", 1) for line in (target / "flags.make").read_text().splitlines()
                     if " = " in line)
        options = shlex.split(flags["CXX_DEFINES"] + " " + flags["CXX_INCLUDES"] + " " + flags["CXX_FLAGS"])
        link = shlex.split((target / "link.txt").read_text())
        compiler = link[0]
        source = next(Path(arg[2:]).parent for arg in options if arg.endswith("/src/d3d9"))
        pinned = ROOT / "vendor/skydream/third_party/dxvk"
        with tempfile.TemporaryDirectory(prefix="skyrim-combiner-pixels-") as tmp:
            work = Path(tmp)
            exe = work / "probe"
            subprocess.run([compiler, "-std=c++17", *options,
                            str(ROOT / "tests/native/test_fixed_function_pixels.cpp"), "-L", str(build),
                            "-ldxvk_d3d9", "-lSDL2", "-o", str(exe)], check=True)
            environment = dict(os.environ, DXVK_STATE_CACHE="0", SDL_VIDEODRIVER="x11")
            outputs = []
            for tag in ("pinned", "candidate"):
                folder = work / tag
                shutil.copytree(source, folder / "src")
                for filename in ("d3d9_fixed_function.cpp", "d3d9_fixed_function.h"):
                    name = "src/d3d9/" + filename
                    code = (pinned / name).read_text()
                    (folder / name).write_text(prepare_dxvk.adapt(name, code) if tag == "candidate" else code)
                obj = folder / "d3d9_fixed_function.cpp.o"
                local_options = [x.replace(str(source) + "/", str(folder / "src") + "/") for x in options]
                subprocess.run([compiler, "-std=c++17", *local_options, "-c",
                                str(folder / "src/d3d9/d3d9_fixed_function.cpp"), "-o", str(obj)], check=True)
                # Relink the same native DXVK with only the emitter object replaced.
                command = list(link)
                indices = [i for i, arg in enumerate(command) if arg.endswith("/d3d9_fixed_function.cpp.o")]
                self.assertEqual(len(indices), 1)
                command[indices[0]] = str(obj)
                command[command.index("-o") + 1] = str(folder / "libdxvk_d3d9.so")
                subprocess.run(command, cwd=build, check=True)
                output = folder / "rgba.bin"
                env = dict(environment, LD_LIBRARY_PATH=str(folder) + os.pathsep + environment.get("LD_LIBRARY_PATH", ""))
                process = subprocess.run(["xvfb-run", "-a", str(exe), str(output)], env=env, cwd=folder,
                                         capture_output=True, text=True, timeout=180)
                self.assertEqual(process.returncode, 0, process.stderr[-3000:])
                raw = output.read_bytes()
                case_bytes = 16 * 16 * 4
                self.assertEqual(len(raw), 225 * case_bytes)
                cases = [raw[i:i+case_bytes] for i in range(0, len(raw), case_bytes)]
                # Distinct readbacks and a known first textured/diffuse result
                # detect an identical empty image or stale target on both runs.
                self.assertGreater(len(set(cases)), 40)
                # The first pixel center samples 1/32 along X and Y on
                # triangle zero. D3D color interpolation may round one LSB.
                diffuse = [round((30 * a + b + c) / 32) for a,b,c in
                           zip(bytes.fromhex("e3c28150"), bytes.fromhex("995544f0"), bytes.fromhex("11226630"))]
                self.assertTrue(all(abs(a-b) <= 1 for a,b in zip(cases[0][:4], diffuse)))
                self.assertEqual(cases[3][:3], bytes.fromhex("1d244b"))
                self.assertLessEqual(abs(cases[3][3] - diffuse[3]), 1)
                outputs.append(cases)
            for i, (reference, candidate) in enumerate(zip(*outputs)):
                self.assertTrue(reference == candidate, f"op={2+i//9} texture_argument={(i//3)%3} path={i%3}")


if __name__ == "__main__":
    unittest.main()
