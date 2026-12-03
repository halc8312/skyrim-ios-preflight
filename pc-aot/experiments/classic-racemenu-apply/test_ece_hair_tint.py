"""Verify the pinned Classic hair material writer on authored scene nodes."""
# SPDX-License-Identifier: GPL-3.0-only
from hashlib import sha256
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from stage_slider import function_span


HERE = Path(__file__).resolve().parent
PRIVATE = HERE.parents[1] / "private"
HAIR_UNIT = "c7f5ef78c7cf90565f0860c29d26bd983a410fc3c078df8a7c59b8949f84577a"


class EceHairTintTests(unittest.TestCase):
    def test_only_lighting_hair_materials_receive_the_rgb(self):
        owned = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        compiler = shutil.which(os.environ.get("CC", "cc"))
        if not owned or not compiler:
            self.skipTest("Requires the pinned Classic generation and a host C compiler")
        generation = Path(owned)
        gen = generation / "gen"
        runtime = generation / "source/runtime"
        source = (gen / "exe_68.c").read_bytes()
        if sha256(source).hexdigest() != HAIR_UNIT:
            raise ValueError("Expected reviewed Classic hair tint unit")
        if PRIVATE.resolve() != PRIVATE:
            raise ValueError("Generated sources must stay in private/")
        PRIVATE.mkdir(exist_ok=True)
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        with tempfile.TemporaryDirectory(prefix="ece-hair-tint-", dir=PRIVATE) as tmp:
            folder = Path(tmp)
            lifted = b'#include "funcs_exe.h"\n#include "lift_prelude.h"\n'
            for address in ("5A9540", "5A9890"):
                lifted += source[slice(*function_span(source, address))]
            (folder / "hair_tint.inc").write_bytes(lifted)
            entry = folder / "hair_tint.c"
            entry.write_text("#include <hair_tint.inc>\n", encoding="ascii")
            binary = folder / ("hair-tint.exe" if os.name == "nt" else "hair-tint")
            subprocess.run([compiler, *flags, "-isystem", folder, "-isystem", gen,
                            "-isystem", runtime, entry, HERE / "test_ece_hair_tint.c",
                            "-o", binary], check=True, timeout=60)
            subprocess.run([binary], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
