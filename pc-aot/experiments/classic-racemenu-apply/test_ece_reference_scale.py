"""Exercise the pinned LE reference-scale path with authored actor records."""
# SPDX-License-Identifier: GPL-3.0-only
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from stage_slider import function_span


HERE = Path(__file__).resolve().parent
PINS = {
    "exe_05.c": "69a36b000a0edbdd5763929b761229bf19e079e4ae89e414127c20c168a3f360",
    "exe_13.c": "241b94201c60f31d2b607542497a4bb52e48c89fc248cd5c61cdfa997af315b1",
    "exe_34.c": "8a6afcb2625c22fbd9490fb4716cff3d6a9772075dd723b15a183e592d348bca",
    "exe_35.c": "ca8f181c1f0ba88c727f1e406308336248400fa68e4b157318daf51fb389fec4",
    "exe_45.c": "d1bfe3c30a10c223a435510718bee8ec75bdf7105fbb6f2ea2370518154c1e8d",
    "exe_466.c": "1520350b650f70fc03e7e5145146a83c3afb5556c4b8db6744006de85234c624",
}


def lifted(unit, address):
    return unit[slice(*function_span(unit, address))]


def slice_for_test(unit, address, name, start, end):
    body = lifted(unit, address)
    prologue = body[:body.index(f"L_{address}:\n".encode())]
    prologue = prologue.replace(f"f_{address}(".encode(), name.encode() + b"(", 1)
    region = body[body.index(f"L_{start}:\n".encode()):body.index(f"L_{end}:\n".encode())]
    return prologue + region + f"L_{end}:\n    SPILL(); return;\n}}\n".encode()


class EceReferenceScaleTests(unittest.TestCase):
    def test_set_and_round_trip_le_reference_scale(self):
        directory = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not directory or not cc:
            self.skipTest("Requires the reviewed private generation and a native C compiler")
        source = Path(directory)
        gen, runtime = source / "gen", source / "source/runtime"
        units = {name: (gen / name).read_bytes() for name in PINS}
        self.assertEqual({name: hashlib.sha256(data).hexdigest() for name, data in units.items()}, PINS)
        reference = units["exe_34.c"]
        fixture = b'#include "funcs_exe.h"\n#include "lift_prelude.h"\n'
        fixture += lifted(units["exe_05.c"], "420630")
        fixture += lifted(units["exe_45.c"], "51CBD0")  # LE SetScale console callback.
        fixture += lifted(units["exe_13.c"], "455920") + lifted(units["exe_466.c"], "F5269C")
        for address in ("4D48A0", "4D5230", "4D7A50"):
            fixture += lifted(reference, address)
        fixture += slice_for_test(reference, "4D4C00", "test_write_scale", "4D4C25", "4D4C58")
        fixture += slice_for_test(units["exe_35.c"], "4DE9E0", "test_read_scale", "4DEAAA", "4DEAF7")
        private = HERE.parents[1] / "private"
        self.assertEqual(private.resolve(), private)
        private.mkdir(exist_ok=True)
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        with tempfile.TemporaryDirectory(prefix="ece-reference-scale-", dir=private) as work:
            root = Path(work)
            (root / "reference_scale.inc").write_bytes(fixture)
            native = root / "lifted_scale.c"
            native.write_text("#include <reference_scale.inc>\n", encoding="ascii")
            exe = root / ("reference-scale.exe" if os.name == "nt" else "reference-scale")
            subprocess.run([cc, *flags, "-isystem", root, "-isystem", runtime, "-isystem", gen, native,
                            HERE / "test_ece_reference_scale.c", "-o", exe, "-lm"], check=True, timeout=60)
            subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
