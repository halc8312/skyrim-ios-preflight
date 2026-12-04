"""Check native character lighting and camera against stock LE and ECE 1.59."""
from hashlib import sha256
import math
import os
from pathlib import Path
import re
from struct import pack, unpack
import subprocess
import sys
import tempfile
import unittest

from stage_slider import function_span

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parents[1]
PORT = PROJECT / "ios/runtime-port"
FUNCTIONS = (
    (277, "AB8F30", "cd4d1373354e56f2b144884ec89f509ee2478d7b4743530ca53b3ee085cf0831"),
    (277, "AB8640", "a75e06da9f565006b60624e7ec5a7e9638d8c4c7fbeda8b111c02a04bdc96f3e"),
    (276, "AB53E0", "2fcbeeb5695da7c67810671a8e28f25296afd95d80b60ac5724f3db1fe2b36b1"),
    (276, "AB5370", "890ff2c103ba55b24d8d8a8717bdc9b212512a87027497878d6ad913cf54e63d"),
    (37, "4EC9C0", "e9cd3da5326b696d32287ce9c16da4d32ef7a0e8d19124ba7b63634aa0801fe0"),
    (11, "447ED0", "766f386511671fd391ed6d26b9b193e3a13d1fc2f5f16997d4afd81c2360e99b"),
    (18, "474CD0", "376c1edb3bbeec96651024380db28d60dbc5c38366a92623d00484a35d078cf5"),
)


def original_pose(instructions, x, y):
    """Evaluate only the original, straight-line x87 Euler matrix arithmetic."""
    def f32(value):
        return unpack("<f", pack("<f", value))[0]

    def index(reg):
        return 0 if reg == "st" else int(re.fullmatch(r"st\((\d)\)", reg)[1])

    scratch = {0x1c: f32(f32(math.radians(x)) + math.pi / 2),
               0x20: f32(math.radians(y)), 0x24: f32(math.pi / 2)}
    stack, matrix = [], {}
    for op, operands in instructions:
        address = re.search(r"\[(esp|esi)\+0x([0-9a-f]+)\]", operands)
        if op == "mov":
            continue
        if op == "call":
            func = {"0x10045910": math.cos, "0x100457e0": math.sin}[operands]
            stack[0] = func(stack[0])
        elif address:
            target = scratch if address[1] == "esp" else matrix
            offset = int(address[2], 16)
            if op == "fld":
                stack.insert(0, target[offset])
            elif op == "fmul":
                stack[0] *= target[offset]
            else:
                assert op == "fstp", (op, operands)
                v = stack.pop(0)
                target[offset] = f32(v) if operands.startswith("DWORD") else v
        elif op == "fld":
            stack.insert(0, stack[index(operands)])
        elif op == "fxch":
            i = index(operands)
            stack[0], stack[i] = stack[i], stack[0]
        elif op == "fchs":
            stack[0] = -stack[0]
        else:
            i, j = map(index, operands.split(","))
            a, b = stack[i], stack[j]
            if op in ("fmul", "fmulp"):
                stack[i] = a * b
            elif op == "faddp":
                stack[i] = a + b
            elif op == "fsubp":
                stack[i] = a - b
            else:
                assert op == "fsubrp"
                stack[i] = b - a
            if op.endswith("p"):
                stack.pop(0)
    assert not stack and len(matrix) == 9
    return [matrix[0x20 + 4*i] for i in range(9)]


class EceCameraTests(unittest.TestCase):
    @staticmethod
    def compile(where, owner=None):
        exe = where / "camera"
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", "-I", PORT]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        if owner:
            gen = owner / "gen"
            lifted = [b'#include "funcs_exe.h"\n#include "lift_prelude.h"\n']
            for group, address, expected in FUNCTIONS:
                source = (gen / f"exe_{group}.c").read_bytes()
                fn = source[slice(*function_span(source, address))]
                if sha256(fn).hexdigest() != expected:
                    raise ValueError(f"Unreviewed original camera helper {address}")
                lifted.append(fn)
            (where / "stock.inc").write_bytes(b"\n".join(lifted))
            facade = where / "stock.c"
            facade.write_text("#include <stock.inc>\n")
            flags += ["-DOWNED_CAMERA", "-isystem", where, "-isystem", gen,
                      "-isystem", owner / "source/runtime", facade]
        subprocess.run([os.environ.get("CC", "cc"), *flags, HERE / "test_ece_camera.c",
                        "-lm", "-o", exe], check=True, timeout=90)
        return exe

    def test_control_scope_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([self.compile(Path(tmp))], check=True, timeout=10)

    def test_real_game_projection(self):
        owner = os.getenv("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        if not owner:
            self.skipTest("Requires the pinned owner-generated Classic game")
        private = PROJECT / "private"
        private.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=private) as tmp:
            subprocess.run([self.compile(Path(tmp), Path(owner))], check=True, timeout=20)

    def test_original_ece_159_camera_angles(self):
        data = os.getenv("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not data:
            self.skipTest("Requires the owner's ECE 1.59 original plug-in")
        dll = Path(data) / "SKSE/Plugins/CharacterMakingExtender_plugin.dll"
        self.assertEqual(sha256(dll.read_bytes()).hexdigest(),
                         "27522cfe66f2e404c505cd43c79aa618e27ef73221a8e38e17243244f4d038a2")
        output = subprocess.check_output(["objdump", "-d", "-M", "intel", "--no-show-raw-insn",
                                          "--start-address=0x10016aef", "--stop-address=0x10016bd4", dll],
                                         text=True)
        ops = re.findall(r"^\s*[0-9a-f]+:\s+(\w+)[ \t]*([^\n]*)$", output, re.M)
        with tempfile.TemporaryDirectory() as tmp:
            exe = self.compile(Path(tmp))
            for x in range(-15, 16, 5):
                for y in range(-10, 11, 5):
                    actual = list(map(float, subprocess.check_output([exe, str(x), str(y)], text=True).split()))
                    expected = original_pose(ops, x, y)
                    self.assertEqual(len(actual), 9)
                    self.assertLess(max(abs(a-b) for a, b in zip(actual, expected)), 1e-6, (x, y))



    def test_original_light_assets_and_quest(self):
        data = os.getenv("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not data:
            self.skipTest("Requires the owner's ECE 1.59 original light and quest data")
        root = Path(data)
        esp = (root / "CharacterMakingExtender.esp").read_bytes()
        self.assertEqual(sha256(esp).hexdigest(), "60b64df88b0d2b4cbf99d4220e28c683968455f954e6596efa2eba282736c058")
        for name, rgb in ((b"zzExCharGenLight", (255, 255, 255)), (b"zzExCharGenLight2", (254, 235, 160))):
            mark = name + bytes([0])
            pos = esp.index(mark)
            self.assertEqual(esp[pos-30:pos-26], b"LIGH")
            pos += len(mark)
            while esp[pos:pos+4] != b"DATA":
                pos += 6 + int.from_bytes(esp[pos+4:pos+6], "little")
            self.assertEqual(unpack("<iIBBB", esp[pos+6:pos+17]), (-1, 256, *rgb))
        quest = next(root.rglob("zzCharacterMakingExtenderScript.psc")).read_text(encoding="latin1")
        self.assertIn('RegisterForModEvent("ExCharGen_SetLight", "OnExCharGen_SetLight")', quest)
        event = quest.split("Event OnExCharGen_SetLight(", 1)[1].split("EndEvent", 1)[0]
        for n, name, distance in ((1, "lightObject", 180), (2, "lightObject2", 180),
                                  (3, "lightObject", 100), (4, "lightObject2", 100)):
            arm = event.split(f"ElseIf (numArg == {n})", 1)[1].split("ElseIf", 1)[0]
            self.assertIn(name + ".EnableNoWait()", arm)
            self.assertRegex(arm, name + r"\.MoveTo\(_player,.*\*\s*" + str(distance))
        off = event.split("if (numArg == 0)", 1)[1].split("ElseIf", 1)[0]
        end = quest.split("Event OnExCharGen_PreExitMenu(", 1)[1].split("EndEvent", 1)[0]
        for light in ("lightObject", "lightObject2"):
            self.assertIn(light + ".DisableNoWait()", off)
            self.assertIn(light + ".Delete()", end)
