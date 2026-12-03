"""Exercise the actual ECE menu bridge on a private, authored guest scene."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from test_mod_ece_face_preview import IDS

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
APPLY = ROOT / "experiments/classic-racemenu-apply"
SLOT = (b"# CharacterMakingExtender face data\n# character race: Nord\n"
        b"# version: 2.0\n# 'uniqueID, value' pair\n12, 0.75\n")
RT = """#pragma once
#include <stdint.h>
#define GUEST_VA_END 0x1C00000u
typedef struct CPU { uint32_t r[8], fs_base; } CPU;
extern uint8_t *MEM;
CPU *rt_current_cpu(void);
uint32_t rt_invoke(CPU *, uint32_t, int, const uint32_t *);
"""


@unittest.skipUnless(os.name == "posix", "Requires POSIX directory descriptors and pthreads")
class EceLiveTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("No host C compiler")
        tmp = tempfile.TemporaryDirectory(prefix="ece-live-")
        cls.addClassCleanup(tmp.cleanup)
        build = Path(tmp.name)
        (build / "rt.h").write_text(RT, encoding="ascii")
        (build / "x86.h").write_text('#include "rt.h"\n', encoding="ascii")
        (build / "rt_table.h").write_text("typedef struct FnEntry FnEntry;\n", encoding="ascii")
        cls.driver = build / "ece-live"
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
                 "-I", build, "-I", PORT, "-I", APPLY, "-I", ROOT / "ios/private-abi",
                 "-I", APPLY.parent / "fuz-voice", "-ffunction-sections", "-fdata-sections",
                 "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        files = [PORT / (name + ".c") for name in (
            "mod_ece_live", "mod_ece_menu", "mod_ece_request", "mod_ece_slot", "mod_ece_trial", "mod_deploy")]
        files += [APPLY / (name + ".c") for name in ("ece_nose_edit", "ece_nose_preview", "ece_tri_lease", "ece_stock_pairs")]
        subprocess.run([cc, *flags, ROOT / "tests/native/test_mod_ece_live.c", *files,
                        "-lm", "-o", cls.driver], check=True, timeout=60)

    def run_cases(self, mode, cases):
        for case in cases.split():
            with self.subTest(case=case), tempfile.TemporaryDirectory(prefix="ece-trial-") as tmp:
                root = Path(tmp)
                imported = root / "profile/Documents/My Games/Skyrim/CME_save/_1_commonTriRaces.slot"
                bundled = root / "Data/meshes/CharacterMakingExtender/Presets/Nordpreset1.slot"
                imported.parent.mkdir(parents=True)
                bundled.parent.mkdir(parents=True)
                preset = SLOT
                if case.startswith("face_"):
                    fields = (IDS[0], IDS[1], IDS[4]) if case == "face_sparse" else IDS
                    preset = SLOT[:SLOT.rfind(b"12,")] + b"".join(f"{field}, 0.75\n".encode() for field in fields)
                imported.write_bytes(preset)
                bundled.write_bytes(SLOT.replace(b"0.75", b"0.750"))
                chosen = bundled if case == "bundled" else imported
                digest = hashlib.sha256(chosen.read_bytes()).hexdigest()
                marker = root / "profile/.ece-edit-pending"
                if case == "existing":
                    marker.touch()
                run=subprocess.run([self.driver, sys.executable, case, digest, mode], check=True, timeout=15,
                                   cwd=tmp, capture_output=True, text=True)
                records=[s for s in run.stderr.splitlines() if s.startswith("IOS_ECE_EDIT ")]
                if mode=="success" or case in ("unchanged","missing","partial"):
                    expected=6 if mode=="success" else {"unchanged":7,"missing":8,"partial":13}[case]
                    self.assertEqual(records,[f"IOS_ECE_EDIT schema=1 status={expected}"])
                for rec in records:
                    self.assertRegex(rec,r"^IOS_ECE_EDIT schema=1 status=(?:[6-9]|1[0-4])$")
                self.assertEqual(marker.exists(), mode == "discard" or case == "existing")
                self.assertEqual(bundled.read_bytes(), SLOT.replace(b"0.75", b"0.750"))
                if case not in ("missing", "bytes"):
                    self.assertEqual(imported.read_bytes(), preset)

    def test_one_complete_menu_update(self):
        self.run_cases("success", "imported bundled")

    def test_no_writes(self):
        self.run_cases("before", "existing other_profile bytes value missing source unchanged cancel ticket "
                       "pre_load pre_reset pre_root pre_morphs pre_bits")

    def test_discard_incomplete_trial(self):
        self.run_cases("discard", "partial duplicate double_ui no_mark post_load post_reset post_root post_bits "
                       "post_npc post_shown post_pointer marker")

    def test_apply_existing_face_and_preserve_omitted_fields(self):
        self.run_cases("success", "face_all face_sparse face_draft")

    def test_face_requires_the_same_load_and_unambiguous_live_rows(self):
        self.run_cases("before", "face_other_save face_missing_slider face_duplicate face_tamper")

    def test_partial_face_stops_remaining_sliders(self):
        self.run_cases("discard", "face_partial")


if __name__ == "__main__":
    unittest.main()
