"""PC checks for the isolated ECE trial. No UIKit or original saves required."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import prepare

HERE = Path(__file__).resolve().parent
PORT = HERE.parents[1] / "ios/runtime-port"


class TrialProjectTests(unittest.TestCase):
    def test_opt_in_uses_only_opaque_guest_headers(self):
        # Verify project composition on PC. The empty SDK inputs below
        # are only pathname checks and cannot build or run UIKit.
        with tempfile.TemporaryDirectory(prefix="ece-project-") as tmp:
            root = Path(tmp)
            for part in ("include/SDL2/SDL.h", "lib/libarchive.a", "lib/liblzma.a",
                         "vendor/bcdec/bcdec.h", "vendor/stb/stb_dxt.h"):
                path = root / part
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            for enabled in (False, True):
                work = root / ("trial" if enabled else "ordinary")
                settings = {"SKYRIM_IOS_CLASSIC_SKSE": "1", "SKYRIM_TEST_ECE_TRIAL_UI": str(int(enabled))}
                with patch.dict(os.environ, settings), patch.object(prepare, "ROOT", root):
                    prepare.project(work, root, root)
                project = (work / "ModScreens.xcodeproj/project.pbxproj").read_text(encoding="utf-8")
                for item in ("SKYRIM_IOS_ECE_PRESET_EDIT=1", "SKYRIM_IOS_ECE_HEAD_EXPORT=1", "mod_ece_request.c", "mod_ece_trial.c"):
                    self.assertEqual(item in project, enabled)
                for item in ("mod_ece_editor.m", "mod_ece_preview.m", "ece_slot_vertices.c"):
                    self.assertIn(item, project)
                for item in ("SKYRIM_IOS_MOD_HOOKS", "mod_ece_live.c", "ece_nose_edit.c", "mod_ece_head_export_game.h", "mod_ece_head_asset.c"):
                    self.assertNotIn(item, project)
            cc = shutil.which(os.environ.get("CC", "cc"))
            if not cc:
                self.skipTest("Opaque guest header check requires a C compiler")
            args = [cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsyntax-only", "-x", "c",
                    "-I", work / "UIBoundary", "-I", PORT, "-I", PORT.parent / "private-abi",
                    "-I", prepare.ROOT / "experiments/classic-racemenu-apply",
                    "-I", prepare.ROOT / "experiments/fuz-voice", "-"]
            headers = ("PcGuestModHooksABI.h", "ece_nose_edit.h", "mod_ece_live.h", "mod_ece_trial.h")
            subprocess.run(args, input="".join(f'#include "{name}"\n' for name in headers), text=True,
                           check=True, timeout=30)


@unittest.skipUnless(os.name == "posix", "Requires POSIX file descriptors")
class TrialMarkerTests(unittest.TestCase):
    def test_filesystem_failures_and_interruption(self):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            self.skipTest("No host C compiler")
        options = [cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", PORT]
        link = []
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            options += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                options += ["-fno-pie"]
                link += ["-no-pie"]
        with tempfile.TemporaryDirectory(prefix="ece-marker-") as tmp:
            folder = Path(tmp)
            obj, exe = folder / "trial.o", folder / "trial"
            subprocess.run([*options, "-Dfsync=trial_test_fsync", "-Dclose=trial_test_close",
                            "-c", PORT / "mod_ece_trial.c", "-o", obj], check=True, timeout=30)
            subprocess.run([*options, HERE / "trial_marker.c", obj, *link, "-o", exe], check=True, timeout=30)
            subprocess.run([exe], cwd=tmp, check=True, timeout=10)
            self.assertTrue((folder / ".ece-edit-pending").is_file())


if __name__ == "__main__":
    unittest.main()
