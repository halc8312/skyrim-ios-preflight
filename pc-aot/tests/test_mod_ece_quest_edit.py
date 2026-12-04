"""Check original-quest edit/ack decisions against the real codec and VM epoch."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
APPLY = ROOT / "experiments/classic-racemenu-apply"


class QuestEditTests(unittest.TestCase):
    def test_verified_quest_vm_reader_and_target(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "vm"
            flags = ["-fsanitize=address,undefined"] if os.getenv("SKYRIM_TEST_SANITIZERS") else []
            subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-DSKYRIM_IOS_MOD_HOOKS", "-O1",
                            "-Werror", "-Wall", "-Wextra", "-pthread", *flags, "-I", PORT,
                            ROOT / "tests/native/test_ece_quest_vm.c", "-o", exe], check=True)
            subprocess.run([exe], check=True)

    def test_scoped_original_readback(self):
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp)
            (dest / "rt.h").write_text(
                "#pragma once\ntypedef struct CPU { unsigned r[8]; } CPU;\nCPU *rt_current_cpu(void);\n"
            )
            files = [PORT / (n + ".c") for n in ("mod_ece_quest_edit", "mod_ece_quest", "classic_vm_epoch")]
            files += [APPLY / (n + ".c") for n in ("ece_quest_face", "ece_vertex_record", "ece_slot_vertices")]
            flags = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"] if os.getenv("SKYRIM_TEST_SANITIZERS") else []
            exe = dest / "quest"
            subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror",
                            *flags, "-pthread", "-I", dest, "-I", PORT, "-I", APPLY,
                            ROOT / "tests/native/test_mod_ece_quest_edit.c", *files, "-lm", "-o", exe], check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
