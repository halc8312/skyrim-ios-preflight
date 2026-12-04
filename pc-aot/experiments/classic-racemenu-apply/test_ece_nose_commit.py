"""Private stock-menu commit fixture, using authored scene and UI backing."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

import stage_ece_nose_commit as commit
from test_ece_nose_vertices import HERE, ROOT, UNITS, validate_generation
import mod_hooks_guest as hooks

REAL = {
    "exe_185.c": (commit.SLIDER_SHA256, ("87EAA0",)),
    "exe_175.c": ("9bd2e9ca8183127d25212fdd5d43c3037a09a03fa5f2d91f28aebc56c91bdd6f",
                  ("844210", "844270", "843150", "8419B0")),
    "exe_212.c": ("e5e5bcadb8d9ec14cb820365c17f3e48de256fcccbe2f28bd72f852dcd1f4f0b", ("9261B0",)),
    "exe_263.c": ("a3e29ba9157cd22ff14008090e5778b3b655f69e85bbdaa5ef2abfcef3de15d3", ("A63C40",)),
    **{name: UNITS[name] for name in ("exe_09.c", "exe_12.c", "exe_55.c", "exe_101.c")},
}


def fixture(staged, gen):
    dispatch = staged["exe_262.c"]
    # This menu-only fixture binds a host without the new vertex capability.
    # Exercise the full compiled visitor separately with the owned head TRI.
    start = commit.position(dispatch,b"#define ECE_HAS_VERTEX_VISITOR 1")
    end = commit.position(dispatch,commit.HELPER.read_bytes())
    dispatch = dispatch[:start] + dispatch[end:]
    parts = [dispatch[:commit.position(dispatch, b"\nvoid f_A5AD60(CPU *c)")],
             commit.body(dispatch, "A5CD90")]
    # Exercise the exact staged lifecycle sites with authored registers.
    # Destruction and unrelated menu handlers must not run on mock objects.
    lifecycle = (("185", "8817C0", "ecx", "construct"), ("186", "886C70", "ecx", "destroy"),
                 ("186", "886F40", "esi", "select"), ("186", "887000", "esi", "race"),
                 ("186", "887120", "edi", "sex"), ("262", "A5D370", "edi", "remove"),
                 ("262", "A5D370", "eax", "activate"))
    for unit, address, register, name in lifecycle:
        part = commit.body(staged[f"exe_{unit}.c"], address)
        locals_ = part[part.index(b"    uint32_t eax"):part.index(f"L_{address}:\n".encode())]
        hook = commit.reset(register, check_table=(unit == "262"))
        at = commit.position(part, hook)
        store = part[part.rfind(b"\n", 0, at - 1) + 1:at]
        parts.append(f"void exercise_{name}(CPU *c) {{\n".encode() +
                     locals_ + store + hook + b"    SPILL();\n}\n")
    for name, (pin, addresses) in REAL.items():
        data = (gen / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != pin:
            raise ValueError(f"Expected reviewed original Classic lift for {name}")
        parts.extend(commit.body(data, address) for address in addresses)
    return b"\n".join(parts)


class CommitTests(unittest.TestCase):
    def test_reject_unknown_lift(self):
        with self.assertRaises(ValueError):
            commit.refresh(b"")
        with self.assertRaises(ValueError):
            commit.at_line(b"site\nsite\n", b"site")

    def test_retained_menu(self):
        owner = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not owner or not cc:
            self.skipTest("Set SKYRIM_TEST_OWNED_CLASSIC_LIFT and use a host compiler")
        root = Path(owner).resolve()
        state = json.loads((root / "generation.json").read_text(encoding="utf-8"))
        validate_generation(state)
        self.assertEqual(state["mode"], "original-guest-bodies")
        self.assertTrue(state["inputs_unchanged"] and state["generation_finished"])
        self.assertFalse(state["fixed_native_replacements"])
        exe = Path(state["candidate"]).read_bytes()
        self.assertEqual(hashlib.sha256(exe).hexdigest(), state["candidate_sha256"])
        for address, expected in ((0x10E7464, b"SetOptionSliders\0"), (0x1102168, b"call\0"),
                                  (0x10E395C, (0x844270).to_bytes(4, "little")),
                                  (0x10E7418, (0x885980).to_bytes(4, "little"))):
            offset = address - 0x401800
            self.assertEqual(exe[offset:offset + len(expected)], expected)

        basic = hooks.stage_ece_nose_observe(root, hooks.stage_ece_tri_observe(root))
        staged = commit.stage(root, basic)
        # No host geometry/sculpt work under the scene-update lock. The
        # stock caller releases 1B398D4 after both of its ordinary updates.
        world = commit.body(staged["exe_138.c"], "75CFB0")
        self.assertLess(world.index(b"const uint32_t ece_player = ecx;"), world.index(b"f_734F50(c);"))
        self.assertLess(world.index(b"f_7226A0(c);"), world.index(b"0x75CFFCu;"))
        self.assertLess(world.index(b"0x75CFFCu;"), world.index(b"skyrim_ece_player_scene(c,ece_player);"))
        ctor = commit.body(staged["exe_68.c"], "5A7650")
        dtor = commit.body(staged["exe_68.c"], "5A7820")
        self.assertLess(ctor.index(b"0x5A77DDu;"), ctor.index(b"skyrim_ece_fod_changed(c,ece_shape,esi,true);"))
        self.assertLess(ctor.index(b"skyrim_ece_fod_changed(c,ece_shape,esi,true);"), ctor.index(b"L_5A77F7:"))
        self.assertLess(dtor.index(b"skyrim_ece_fod_changed(c,0,ecx,false);"), dtor.index(b"TS32("))
        with self.assertRaises(ValueError):
            commit.stage(root, {**basic, "exe_185.c": basic["exe_185.c"] + b"\n"})
        earlier = {**hooks.stage_chargen_slider(root), **hooks.stage_chargen_precache(root),
                   **hooks.stage_ece_tri_observe(root)}
        full = hooks.stage_ece_nose_observe(root, earlier)
        inventory = hooks.load(hooks.EXPERIMENTS / "classic-inventory-fit", "stage_inventory_fit")
        menu = "exe_262.c"
        obs = hooks.stage_loading_menu_observe(root)[menu]
        fit = hooks.stage_inventory_fit(root)[menu]
        for data in (obs, fit, inventory.combine_with_observation(obs, fit)):
            full[menu] = data
            combined = commit.stage(root, full)
            for unit, address in (("exe_185.c", "87EDF0"), ("exe_185.c", "882290"),
                                  ("exe_186.c", "885980"), ("exe_262.c", "A60C80")):
                self.assertTrue(commit.body(full[unit], address) == commit.body(combined[unit], address))
        for name, sites in {"exe_185.c": ("8817C0",), "exe_186.c": ("886C70", "886F40", "887000", "887120"),
                            "exe_262.c": ("A5D370",)}.items():
            for site in sites:
                self.assertEqual(commit.body(staged[name], site).count(b"skyrim_ece_commit_reset(c,"),
                                 2 if site == "A5D370" else 1)
        self.assertEqual(combined[menu].count(b"skyrim_loading_menu_observe(0x"), 2)
        self.assertNotIn(b"f_87F6E0", commit.publish((root / "gen/exe_185.c").read_bytes()))

        private = ROOT / "private"
        if private.resolve() != private:
            raise ValueError("Generated sources must stay in private/")
        private.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="ece-commit-", dir=private) as tmp:
            directory = Path(tmp)
            entry = directory / "commit.c"
            env = {**os.environ, "TMPDIR": tmp}
            flags = ["-std=gnu11", "-O2", "-ffp-contract=off", "-Wall", "-Wextra", "-Werror",
                     "-isystem", directory, "-isystem", root / "gen", "-isystem", root / "source/runtime",
                     "-I", ROOT / "ios/private-abi", "-I", hooks.SEAMS]
            for name in combined:
                (directory / "staged.inc").write_bytes(combined[name])
                entry.write_text("#include <staged.inc>\n", encoding="ascii")
                subprocess.run([cc, *flags, "-fsyntax-only", entry], cwd=tmp, env=env, check=True, timeout=90)
            (directory / "commit.inc").write_bytes(fixture(staged, root / "gen"))
            entry.write_text("#include <commit.inc>\n", encoding="ascii")
            if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
                flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
                if sys.platform.startswith("linux"):
                    flags += ["-fno-pie", "-no-pie"]
            exe = directory / ("commit.exe" if os.name == "nt" else "commit")
            subprocess.run([cc, *flags, entry, HERE / "test_ece_nose_commit.c", "-lm", "-o", exe],
                           cwd=tmp, env=env, check=True, timeout=90)
            subprocess.run([exe], cwd=tmp, check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
