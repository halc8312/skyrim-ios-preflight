"""Exercise the ECE UI and menu owner's one-shot request without game files."""
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios" / "runtime-port"


@unittest.skipUnless(os.name == "posix", "Requires pthreads and a POSIX C compiler")
class EceRequestTests(unittest.TestCase):
    def test_request(self):
        compiler = shutil.which(os.environ.get("CC", "cc"))
        if not compiler:
            self.skipTest("No host C compiler")
        flags = ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O2", "-pthread",
                 "-Dclock_gettime=test_clock_gettime"]
        mode = os.environ.get("SKYRIM_TEST_SANITIZERS")
        command = []
        if mode == "1":
            flags += ["-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        elif mode == "thread":
            flags += ["-g", "-fsanitize=thread", "-fno-omit-frame-pointer"]
            if os.environ.get("SKYRIM_TSAN_DISABLE_ASLR") == "1":
                command += ["setarch", platform.machine(), "-R"]
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "ece-request"
            subprocess.run([compiler, *flags, "-I", PORT, ROOT / "tests/native/test_mod_ece_request.c",
                            PORT / "mod_ece_request.c", "-lm", "-o", binary], check=True, timeout=45)
            command.append(binary)
            subprocess.run(command, check=True, timeout=30)
            for failure in ("close", "reset", "load", "expiry", "collision", "actor", "cleanup", "unconfirmed",
                            "early", "publication", "missing_mark", "duplicate", "missing_refresh",
                            "missing_cleanup", "failed_cleanup"):
                with self.subTest(failure=failure):
                    subprocess.run([*command, failure], check=True, timeout=20)


if __name__ == "__main__":
    unittest.main()
