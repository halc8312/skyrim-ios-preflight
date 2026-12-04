import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class HeadAssetTests(unittest.TestCase):
    def run_reader(self, generation=None):
        source = Path(os.environ.get("SKYRIM_SKYDREAM_SOURCE", ROOT / "vendor/skydream")) / "runtime"
        if generation:
            source = generation / "source/runtime"
        if not (source / "x86.h").is_file():
            self.skipTest("pinned Skydream runtime headers needed")
        with tempfile.TemporaryDirectory() as directory:
            exe = Path(directory) / "reader"
            flags = []
            if generation:
                data = (generation / "gen/exe_289.c").read_bytes()
                self.assertEqual(hashlib.sha256(data).hexdigest(),
                                 "1898018ff23f7a04e24285c8c8591890c6fd4a20a1696779983ebda053a8d385")
                start = data.index(b"void f_B083E0(CPU *c) {")
                end = data.index(b"\n}", start)+2
                unit = Path(directory) / "read.c"
                unit.write_bytes(b'#include "lift_prelude.h"\n'+data[start:end])
                flags.extend(["-DTEST_LIFT", str(unit)])
            subprocess.run([os.environ.get("CC","cc"), "-std=gnu11", "-O2", "-I", ROOT/"ios/private-abi",
                            "-I", ROOT/"experiments/fuz-voice", "-I", ROOT/"ios/runtime-port",
                            "-isystem", source, *flags, ROOT/"tests/native/test_ece_head_asset.c",
                            ROOT/"ios/runtime-port/mod_ece_head_asset.c", "-lm", "-o", exe], check=True)
            subprocess.run([exe], check=True)

    def test_resolving_and_short_reads(self):
        self.run_reader()

    @unittest.skipUnless(os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT"), "owner's fixed guest required")
    def test_stock_classic_reader(self):
        self.run_reader(Path(os.environ["SKYRIM_TEST_OWNED_CLASSIC_LIFT"]))
