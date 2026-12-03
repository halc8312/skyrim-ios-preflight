"""Exercise the guest keyboard shortcut with synthetic, observed LE menu transitions."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"


class EceShortcutTests(unittest.TestCase):
    def test_fixed_command_scope_and_review(self):
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not shutil.which(cc[0]):
            self.skipTest("C compiler required")
        flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-pthread"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "shortcut"
            subprocess.run([*cc, *flags, "-I", PORT, "-I", ROOT / "experiments/classic-loading-menu",
                            PORT / "mod_ece_shortcut.c", ROOT / "tests/native/test_ece_shortcut.c",
                            "-o", binary], check=True)
            subprocess.run([binary], check=True)
