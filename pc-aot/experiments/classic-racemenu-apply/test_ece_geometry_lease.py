"""Exercise retained FaceGen models and CPU geometry against the original Classic lift."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

from stage_slider import function_span
from test_ece_head_geometry import HERE, ROOT, UNITS as GEOMETRY_UNITS, validate_generation


EXTRA = {
    "exe_09.c": ("316b04f74d5c93286c8e602565e6807f2880602846dfa6a5e5642c4a7590bc2e", "43BA00"),
    "exe_29.c": ("e864c4c7d7d87412d4402fd6233415fc590b66b21fa633830c99b52130a50a70", "4B7A20"),
    "exe_67.c": ("35d39d44e2c52e54108f5431ee35b497a72c3ea6b72eafe7a73c6971591bdec6",
                 "5A3F20 5A4070 5A4790 5A5B70 5A61D0 5A6230 5A6620"),
    "exe_68.c": ("c7f5ef78c7cf90565f0860c29d26bd983a410fc3c078df8a7c59b8949f84577a", "5A73A0 5A7650"),
    "exe_69.c": ("9859d6b660e72d1e1610a44ceff5b55a0af285a55f5f0dd2bc884d0aa8e88c20", "5B1390"),
    "exe_90.c": ("d8c6b5771119c4676e383e6b4d0f368b5e042a58b338a01b018cde28ae9a9044", "633580"),
    "exe_259.c": ("842247dde6c84c461377e75ba002b3b7dc1779bd33524489176820c9477b02f0",
                  "A4A570 A4AED0 A4AEE0 A4AFC0 A4B040 A4B0F0 A4B100"),
    "exe_260.c": (GEOMETRY_UNITS["exe_260.c"][0], "A50950 A50AC0"),
    "exe_276.c": ("8aa6fb0986cb60f615cdecf9dd49545f400da8091c5449fbb51c6010caf0b116", "AB45F0 AB5360"),
    "exe_278.c": ("759448551ea37dfa631e32d22a679403103025fa99482b3f0f7178b18f5ab2fe",
                  "AC1010 AC1070 AC10B0 AC2790"),
}
UNITS = dict(GEOMETRY_UNITS)
UNITS.update({name: (digest, addresses.split()) for name, (digest, addresses) in EXTRA.items()})


class EceGeometryLeaseTests(unittest.TestCase):
    def test_original_cached_visitor_and_buffer_locks(self):
        source = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        compiler = shutil.which(os.environ.get("CC", "cc"))
        if not source or not compiler:
            self.skipTest("Set SKYRIM_TEST_OWNED_CLASSIC_LIFT and use a host compiler")
        generation = Path(source)
        state = json.loads((generation / "generation.json").read_text(encoding="utf-8"))
        validate_generation(state)
        self.assertEqual(state["mode"], "original-guest-bodies")
        self.assertIs(state["generation_finished"], True)
        self.assertIs(state["inputs_unchanged"], True)
        self.assertIs(state["fixed_native_replacements"], False)
        gen, runtime = generation / "gen", generation / "source/runtime"
        table = (gen / "exe_table.c").read_bytes()
        for addr in "4B7A20 A4AFC0 A4B0F0 A4B040 A4B100 AB5360 5A8A60 C9E200 AC34D0 5A6140 5A5E40 5A7820".split():
            self.assertEqual(table.count(f"{{0x{addr}u, f_{addr}}}".encode()), 1)
        bodies = []
        for name, (digest, addresses) in UNITS.items():
            raw = (gen / name).read_bytes()
            self.assertEqual(hashlib.sha256(raw).hexdigest(), digest, "Expected the reviewed original Classic lift")
            for address in addresses:
                start, end = function_span(raw, address)
                bodies.append(raw[start:end])
        body = b"".join(bodies)
        callees = sorted(set(re.findall(rb"\bf_[A-F0-9]+(?=\(c\))", body)))
        declarations = b"".join(b"void " + name + b"(CPU *);\n" for name in callees)
        private = ROOT / "private"
        if private.resolve() != private:
            raise ValueError("Generated sources must stay in private/")
        private.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="ece-lease-", dir=private) as temp:
            folder = Path(temp)
            (folder / "lifted.inc").write_bytes(b'#include "lift_prelude.h"\n' + declarations + body)
            src = folder / "entry.c"
            src.write_text("#include <lifted.inc>\n", encoding="ascii")
            binary = folder / ("geometry.exe" if os.name == "nt" else "geometry")
            flags = ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O2"]
            if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
                flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
                if sys.platform.startswith("linux"):
                    flags += ["-fno-pie", "-no-pie"]
            subprocess.run([compiler, *flags, "-DSKYRIM_IOS_ECE_HEAD_EXPORT", "-I", ROOT / "ios/runtime-port",
                            "-isystem", folder, "-isystem", gen, "-isystem", runtime,
                            src, HERE / "test_ece_geometry_lease.c", HERE / "ece_geometry_lease.c",
                            HERE / "ece_head_geometry.c", "-o", binary], check=True, timeout=90)
            subprocess.run([binary], check=True, timeout=20)


if __name__ == "__main__":
    unittest.main()
