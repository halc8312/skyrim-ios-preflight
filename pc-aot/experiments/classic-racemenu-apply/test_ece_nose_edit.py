"""Check one Classic menu update on authored player and FaceGen state."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from stage_slider import function_span
from test_ece_head_preflight import UNITS, validate_generation

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
PORT = ROOT / "ios" / "runtime-port"

# The public test supplies a bounded address space for its authored keys
# and destinations. The owned build uses the original runtime headers.
RUNTIME = """#pragma once
#include <stdint.h>
#define GUEST_VA_END 0xE0000000u
typedef struct CPU { uint32_t r[8], fs_base; } CPU;
extern uint8_t *MEM;
CPU *rt_current_cpu(void);
uint32_t rt_invoke(CPU *, uint32_t, int, const uint32_t *);
"""


def reviewed_unit(name, data):
    digest, addresses = UNITS[name]
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"Expected the reviewed original Classic lift for {name}")
    # Include the complete persistence tail, without the dry-run transform.
    return b"".join(data[slice(*function_span(data, addr))] for addr in addresses)


class EceNoseEditTests(unittest.TestCase):
    def test_changed_lift_is_rejected(self):
        for name in UNITS:
            with self.assertRaises(ValueError):
                reviewed_unit(name, b"authored")

    def test_edit(self):
        self.run_fixture()

    def test_original_stock_slider(self):
        path = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        if not path:
            self.skipTest("Set SKYRIM_TEST_OWNED_CLASSIC_LIFT to the private Classic generation")
        owner = Path(path)
        state = json.loads((owner / "generation.json").read_bytes())
        validate_generation(state)
        self.assertEqual(state["mode"], "original-guest-bodies")
        self.assertIs(state["generation_finished"], True)
        self.assertIs(state["inputs_unchanged"], True)
        self.assertIs(state["fixed_native_replacements"], False)
        self.run_fixture(owner)

    def run_fixture(self, owner=None):
        compiler = shutil.which(os.environ.get("CC", "cc"))
        if not compiler:
            self.skipTest("No host C compiler")
        private = ROOT / "private"
        if private.resolve() != private:
            raise ValueError("Generated sources must stay inside private/")
        private.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=private, prefix="ece-nose-edit-") as temp:
            tmp = Path(temp)
            args = [compiler, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", PORT,
                    "-I", ROOT / "ios" / "private-abi", "-I", HERE.parent / "fuz-voice", "-isystem", tmp]
            if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
                args += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
                if sys.platform.startswith("linux"):
                    args += ["-fno-pie", "-no-pie"]
            if owner:
                gen = owner / "gen"
                bodies = b'#include "funcs_exe.h"\n#include "lift_prelude.h"\n'
                bodies += b"".join(reviewed_unit(unit, (gen / unit).read_bytes()) for unit in UNITS)
                (tmp / "original.inc").write_bytes(bodies)
                (tmp / "original.c").write_text("#include <original.inc>\n", encoding="ascii")
                args += ["-DECE_TEST_STOCK", "-isystem", gen, "-isystem", owner / "source/runtime",
                         tmp / "original.c"]
            else:
                (tmp / "rt.h").write_text(RUNTIME, encoding="ascii")
                (tmp / "x86.h").write_text('#include "rt.h"\n', encoding="ascii")
                (tmp / "rt_table.h").write_text("typedef struct FnEntry FnEntry;\n", encoding="ascii")
            exe = tmp / ("nose-edit.exe" if os.name == "nt" else "nose-edit")
            args += [HERE / "test_ece_nose_edit.c", HERE / "ece_nose_edit.c", HERE / "ece_nose_preview.c",
                     HERE / "ece_stock_pairs.c",
                     HERE / "ece_tri_lease.c", PORT / "mod_ece_slot.c", "-lm", "-o", exe]
            subprocess.run(args, check=True, timeout=90)
            subprocess.run([exe], check=True, timeout=30)
            failures = subprocess.check_output([exe, "cases"], text=True, timeout=30).splitlines()
            self.assertTrue(failures)
            for issue in failures:
                with self.subTest(issue=issue):
                    subprocess.run([exe, issue], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
