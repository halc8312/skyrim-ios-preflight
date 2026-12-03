"""Run the stock Classic actor weight save/load slices on private fixtures."""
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
ACTOR_UNIT = "88c59a751160e2e98d5729e5fd5619289f4bb12477d51a17d44f6b4bb93a23cc"


def weight_slice(source, entry, name, begin, end):
    start, stop = function_span(source, entry)
    function = source[start:stop]
    prologue, body = function.split(f"L_{entry}:\n".encode("ascii"), 1)
    low = body.index(begin)
    high = body.index(end, low + len(begin))
    return (prologue.replace(f"f_{entry}(".encode("ascii"), name + b"(", 1)
            + body[low + len(begin):high] + b"    SPILL(); return;\n}\n")


def fixture(gen):
    source = (gen / "exe_117.c").read_bytes()
    if sha256(source).hexdigest() != ACTOR_UNIT:
        raise ValueError("Expected reviewed Classic actor save and load unit")
    # Start after the preceding 4-byte scalar read/write. End after the
    # stock weight store and scene lookups, before the next actor field.
    write = weight_slice(
        source, "6DB980", b"test_save_weight",
        b"    esp -= 4; M32(esp) = 0x6DBB4Eu; SPILL(); f_686E30(c); RELOAD();\n",
        b"    { uint32_t v_ = ebx; esp -= 4; M32(esp) = v_; }\n"
        b"    { uint32_t v_ = ecx; esp -= 4; M32(esp) = v_; }\n",
    )
    read = weight_slice(
        source, "6DBE00", b"test_load_weight",
        b"    esp -= 4; M32(esp) = 0x6DBFCBu; SPILL(); f_685E20(c); RELOAD();\n",
        b"    { uint32_t v_ = edx; esp -= 4; M32(esp) = v_; }\n"
        b"    ecx = (uint32_t)(edi);\n    esp -= 4; M32(esp) = 0x6DC056u;",
    )
    return b'#include "funcs_exe.h"\n#include "lift_prelude.h"\n' + write + read


class EceWeightRoundTripTests(unittest.TestCase):
    def test_weight_bytes_restore_to_the_target_actor_base(self):
        owned = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        compiler = shutil.which(os.environ.get("CC", "cc"))
        if not owned or not compiler:
            self.skipTest("Requires the pinned Classic generation and a host C compiler")
        generation = Path(owned)
        gen = generation / "gen"
        runtime = generation / "source/runtime"
        if PRIVATE.resolve() != PRIVATE:
            raise ValueError("Generated sources must stay in private/")
        PRIVATE.mkdir(exist_ok=True)
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        with tempfile.TemporaryDirectory(prefix="ece-weight-", dir=PRIVATE) as tmp:
            folder = Path(tmp)
            (folder / "actor_weight.inc").write_bytes(fixture(gen))
            entry = folder / "actor_weight.c"
            entry.write_text("#include <actor_weight.inc>\n", encoding="ascii")
            binary = folder / ("actor-weight.exe" if os.name == "nt" else "actor-weight")
            subprocess.run([compiler, *flags, "-isystem", folder, "-isystem", gen,
                            "-isystem", runtime, entry, HERE / "test_ece_weight_roundtrip.c",
                            "-o", binary], check=True, timeout=60)
            subprocess.run([binary], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
