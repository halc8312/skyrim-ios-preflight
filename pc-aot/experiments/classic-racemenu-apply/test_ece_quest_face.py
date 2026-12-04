"""Check the ECE quest payload that survives a Papyrus save and reload."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


class QuestFaceTests(unittest.TestCase):
    def test_edit_roundtrip_preserves_unrelated_rows_and_quest_limit(self):
        here = Path(__file__).resolve().parent
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp) / ("quest.exe" if os.name == "nt" else "quest")
            flags = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"]
            if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
                flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
            subprocess.run([os.environ.get("CC", "cc"), *flags, here / "test_ece_quest_face.c",
                            here / "ece_quest_face.c", here / "ece_slot_vertices.c", "-lm", "-o", exe],
                           check=True, timeout=60)
            subprocess.run([exe], check=True, timeout=15)
