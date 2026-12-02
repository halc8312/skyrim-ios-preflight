"""Scoped stock TRI ownership and bounded selector tests. No game files are changed."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from stage_ece_nose_witness import DIGESTS
from stage_slider import function_span

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from classic_skse_guest import validate_generation

UNITS = {
    "exe_66.c": (DIGESTS["exe_66.c"], ("5A08B0", "5A0660")),
    "exe_67.c": (DIGESTS["exe_67.c"], ("5A2B40",)),
    "exe_68.c": (DIGESTS["exe_68.c"], ("5A7570", "5A75F0")),
    "exe_285.c": ("d44f89f39fca50b0f56aac0fbdd8bd394c6c75f2489327038acc6bcfb2f1d075",
                  ("AEE130", "AEE3D0")),
}

# Ordinary file metadata only. These don't identify the in-game resource winner.
ASSETS = {
    "femaleheadchargen": (996, 124, True, "39f940fcf6f2b3cb3f9ffefca09e5bc82ea676ec12251e4e61cf1abd5df09475"),
    "faceparts/femaleheadbrowschargen": (102, 89, True,
        "f626014f74aa20230f5c083e03c76ea9aec2bbd63ea2983b320d0473b39969f1"),
    "faceparts/femaleheadmaskleftsidechargen": (150, 124, True,
        "d76f25391c9fb7896dc3860288ef74b934a20ea344a71f62e97c7a4b9878062a"),
    "faceparts/femaleheadmaskrightsidechargen": (151, 124, True,
        "550a2ed70c4582bddc3613c2c121bed518fa9a812517a09126417be5aed24508"),
    "eyesfemalechargen": (176, 38, False, "1647decdc667dd725bf75af0561be570591181afc843203a96c6a2de66e815d7"),
    "faceparts/eyesfemaleleftchargen": (88, 38, False,
        "2f2396dc8d0f9ad1ba1ad5b668b9958c45250fab40d78881e6c3c40068062418"),
    "faceparts/eyesfemalerightchargen": (88, 38, False,
        "fb5f020d8b1e3580e9cff329dc225f2bb15dc261576511f33f292640517b54e2"),
    "mouth/mouthhumanfchargen": (141, 27, False,
        "6d651ab2a21dd9356a81f58ab1d82157b5a09547d9bc591e7343f8065ebe16eb"),
}


def reviewed_unit(name, data):
    digest, addresses = UNITS[name]
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError("Unreviewed Classic input")
    return b"".join(data[slice(*function_span(data, addr))] for addr in addresses)


class EceTriLeaseTests(unittest.TestCase):
    def test_changed_lift_is_rejected(self):
        for unit in UNITS:
            with self.assertRaises(ValueError):
                reviewed_unit(unit, b"authored")

    def test_scoped_lease(self):
        self.run_fixture()

    def test_stock_lookup_release_and_selector(self):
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
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            self.skipTest("No host C compiler")
        private = ROOT / "private"
        if private.resolve() != private:
            raise ValueError("Generated sources must stay inside private/")
        private.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=private, prefix="ece-tri-lease-") as temp:
            tmp = Path(temp)
            args = [cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror"]
            if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
                args += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
                if sys.platform.startswith("linux"):
                    args += ["-fno-pie", "-no-pie"]
            if owner:
                gen = owner / "gen"
                bodies = b'#include "funcs_exe.h"\n#include "lift_prelude.h"\n'
                bodies += b"".join(reviewed_unit(unit, (gen / unit).read_bytes()) for unit in UNITS)
                dispatch = (owner / "source/runtime/dispatch.c").read_bytes()
                self.assertEqual(hashlib.sha256(dispatch).hexdigest(),
                                 "17c9508a10b2174a7efc24b26f94de0f6c9ce58eee9fa966fe74b68140ba7ac0")
                start = dispatch.index(b"uint32_t rt_invoke(CPU *")
                bodies += dispatch[start:dispatch.index(b"\n}", start) + 2] + b"\n"
                (tmp / "original.inc").write_bytes(bodies)
                (tmp / "original.c").write_text("#include <original.inc>\n", encoding="ascii")
                args += ["-DECE_TEST_STOCK", "-isystem", tmp, "-isystem", gen,
                         "-isystem", owner / "source/runtime", tmp / "original.c",
                         HERE / "ece_tri_lease_stock.c"]
            exe = tmp / ("lease.exe" if os.name == "nt" else "lease")
            args += [HERE / "ece_tri_lease.c", HERE / "test_ece_tri_lease.c", "-o", exe]
            subprocess.run(args, check=True, timeout=90)
            subprocess.run([exe], check=True, timeout=30)

    def test_owned_default_nose_records(self):
        folder = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not folder:
            self.skipTest("Set SKYRIM_TEST_ECE_DEFAULT_DATA to the private ECE 1.59 default Data")
        for key, (vertices, count, both, digest) in ASSETS.items():
            with self.subTest(asset=key):
                path = Path(folder)
                for part in ("meshes/actors/character/character assets/" + key + ".tri").split("/"):
                    files = [p for p in path.iterdir() if p.name.lower() == part]
                    self.assertEqual(len(files), 1)
                    path = files[0]
                    self.assertFalse(path.is_symlink())
                self.assertLessEqual(path.stat().st_size, 1 << 20)
                data = path.read_bytes()
                self.assertEqual(hashlib.sha256(data).hexdigest(), digest)
                h = struct.unpack_from("<8s14I", data)
                self.assertEqual((h[0], h[1], h[8]), (b"FRTRI003", vertices, count))
                self.assertFalse(any(h[i] for i in (3, 4, 5, 9, 10, 11, 12, 13, 14)))
                pos = 64 + 12 * vertices + 24 * h[2] + 8 * h[6]
                found = []
                for i in range(count):
                    size, = struct.unpack_from("<I", data, pos)
                    pos += 4
                    self.assertTrue(1 < size <= len(data) - pos)
                    name = data[pos:pos + size]
                    self.assertEqual(name.count(b"\0"), 1)
                    self.assertTrue(name.endswith(b"\0"))
                    if name.lower() in (b"nosedown\0", b"noseup\0"):
                        found.append((i, name))
                    pos += size + 4 + 6 * vertices
                self.assertEqual(pos, len(data))
                self.assertEqual(found, [(12, b"NoseDown\0"), (13, b"NoseUp\0")] if both else [])


if __name__ == "__main__":
    unittest.main()
