"""Real MOD archive reader, data-root detection and launch view; authored files only."""
from contextlib import ExitStack
import errno
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile

from test_directory_index import kernel_file_fixture

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
ECE_BUNDLED = ("Nordpreset1.slot", "ygNordpreset1.slot", "ygNordpreset2.slot", "BretonPreset1.slot",
               "DarkElfPreset1.slot", "HighElfPreset1.slot", "ImperialPreset1.slot", "OrcPreset1.slot",
               "RedguardPreset1.slot", "WoodElfPreset1.slot")
ECE_PRESETS = Path("meshes/CharacterMakingExtender/Presets")


class ModArchiveTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("C compiler required; run on WSL/Mac")
        cls.tmp = tempfile.TemporaryDirectory(prefix="mod-archive-")
        cls.dir = Path(cls.tmp.name)
        cls.bin = cls.dir / "driver"
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror"]
        if sys.platform.startswith("linux"):
            flags += ["-DTEST_DEPLOY_DIR_ERRORS", "-Wl,--wrap=readdir,--wrap=closedir,--wrap=fstatat,--wrap=read"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        probe = subprocess.run([cc, "-x", "c", "-", "-lz", "-o", os.devnull], input="#include <zlib.h>\nint main(void){return 0;}",
                               capture_output=True, text=True)
        # A test machine with the zlib runtime but no headers (WSL) uses the tests' tiny stand-in header.
        zlib = ["-lz"] if probe.returncode == 0 else ["-I", str(ROOT / "tests/native/zlib_shim"), "-l:libz.so.1"]
        # inflateInit2 and friends are not in the stand-in: those machines skip this class
        if probe.returncode != 0:
            raise unittest.SkipTest("zlib headers required (the stand-in header only covers uncompress)")
        subprocess.run([cc, *flags, "-I", str(PORT), str(PORT / "mod_archive.c"), str(PORT / "mod_deploy.c"),
                        str(PORT / "mod_plugins.c"), str(ROOT / "tests/native/test_mod_archive.c"),
                        *zlib, "-o", str(cls.bin)], check=True, timeout=120)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_driver(self, *args, env=None):
        out = subprocess.run([str(self.bin), *map(str, args)], check=True, text=True, capture_output=True,
                             timeout=60, env=env)
        return out.stdout

    def make_zip(self, name, files, **kw):
        path = self.dir / name
        with zipfile.ZipFile(path, "w", compression=kw.get("compression", zipfile.ZIP_DEFLATED)) as z:
            for arc, data in files.items():
                if isinstance(data, zipfile.ZipInfo):
                    z.writestr(data, b"x")
                else:
                    z.writestr(arc, data)
        return path

    def test_extract_with_wrapper_folder_and_crc(self):
        big = os.urandom(300_000) + b"a" * 400_000
        z = self.make_zip("wrapped.zip", {
            "Cool Mod v1/Data/textures/Armor/A.dds": big,
            "Cool Mod v1/Data/CoolMod.esp": b"TES4",
            "Cool Mod v1/Data/CoolMod.bsa": b"",
            "Cool Mod v1/readme.txt": b"hi",
        })
        self.assertIn("root 1 [Cool Mod v1/Data/] installer 0", self.run_driver("root", z))
        dest = self.dir / "out1"; dest.mkdir()
        out = self.run_driver("extract", z, dest)
        self.assertIn("extract textures/Armor/A.dds ok", out)
        self.assertEqual((dest / "textures/Armor/A.dds").read_bytes(), big)
        self.assertFalse((dest / "readme.txt").exists())
        # Existing files are never replaced.
        self.assertIn("extract CoolMod.esp write", self.run_driver("extract", z, dest))

    def test_nested_racemenu_presets_from_zip_folder_and_deployed_winner(self):
        with tempfile.TemporaryDirectory(dir=self.dir) as temp:
            root = Path(temp)
            game, one, two = (root / name for name in ("game", "one", "two"))
            (game / "Data").mkdir(parents=True)
            one.mkdir()
            prefix = "skse/plugins/CharGen/Presets"
            z = self.make_zip("nested-racemenu.zip", {
                f"Bundle/Data/{prefix}/Nord/Shared.jslot": b"nord",
                f"Bundle/Data/{prefix}/Elf/Shared.jslot": b"elf",
                f"Bundle/Data/{prefix}/ignored.txt": b"other",
                "Bundle/Data/elsewhere.jslot": b"wrong root",
            })
            before = z.read_bytes()
            self.run_driver("extract", z, one)
            self.assertEqual(set(self.run_driver("presets", one).splitlines()), {"Nord/Shared.jslot", "Elf/Shared.jslot"})
            upper = two / prefix / "eLf" / "Shared.JSLOT"
            upper.parent.mkdir(parents=True)
            upper.write_text("later")
            view = root / "view"
            for key, pkgs, expected in [("both", (one, two), "later"), ("disabled", (one,), "elf")]:
                self.assertIn("deploy 0", self.run_driver("deploy", game, view, root / "conflicts", key, *pkgs))
                self.assertEqual(self.run_driver("read-preset", view / "Data", "ELF/shared.jslot"), expected)
                self.assertEqual(self.run_driver("read-preset", view / "Data", "nord/shared.jslot"), "nord")
            self.assertEqual(z.read_bytes(), before)
            self.assertEqual(list((game / "Data").iterdir()), [])

    def test_racemenu_rejects_alias_links_and_invalid_relative_names(self):
        with tempfile.TemporaryDirectory(dir=self.dir) as temp:
            root = Path(temp)
            presets = root / "Skse/Plugins/Chargen/Presets"
            presets.mkdir(parents=True)
            (presets / "Face.jslot").write_bytes(b"ok")
            (presets / "jump").symlink_to(root, target_is_directory=True)
            (presets / "alias.jslot").symlink_to(presets / "Face.jslot")
            self.assertEqual(self.run_driver("presets", root).splitlines(), ["Face.jslot"])
            for name in ["jump/child.jslot", "alias.jslot", "../Face.jslot", "./Face.jslot",
                         "/Face.jslot", "nested\\\\Face.jslot", "Face.jslot/../Face.jslot", ".jslot"]:
                self.assertTrue(self.run_driver("read-preset", root, name).startswith("error "), name)
            if not (presets / "FACE.JSLOT").exists():
                (presets / "FACE.JSLOT").write_bytes(b"different")
                self.assertEqual(self.run_driver("read-preset", root, "Face.jslot"), f"error {errno.EEXIST}\n")

    def test_le_weather_override_and_sky_texture_reach_only_the_profile_view(self):
        # Authored Classic TES4 + WTHR records. The load-order suite separately
        # exercises all combinations of the two expansion masters.
        def sub(kind, data):
            return struct.pack("<4sH", kind, len(data)) + data

        def record(kind, form_id, payload):
            return struct.pack("<4sIIIIHH", kind, len(payload), 0, form_id, 0, 43, 0) + payload

        masters = (b"Skyrim.esm", b"Dawnguard.esm", b"Dragonborn.esm")
        header = sub(b"HEDR", struct.pack("<fII", 1.7, 2, 0x801))
        for master in masters:
            header += sub(b"MAST", master + b"\0") + sub(b"DATA", bytes(8))
        weather = record(b"WTHR", 0x03000800, sub(b"EDID", b"AuthoredBlueSky\0"))
        group = struct.pack("<4sI4sIHHI", b"GRUP", 24 + len(weather), b"WTHR", 0, 0, 0, 0) + weather
        assets = {"AuthoredWeather.esp": record(b"TES4", 0, header) + group,
                  "textures/sky/sky.dds": b"authored cloud texture override"}
        with tempfile.TemporaryDirectory(dir=self.dir) as tmp:
            root = Path(tmp)
            game = root / "original"
            sky = game / "Data/textures/sky/sky.dds"
            sky.parent.mkdir(parents=True)
            sky.write_bytes(b"original sky")
            pkg = self.make_zip("le-weather.zip", {"Release/Data/" + k: v for k, v in assets.items()})
            archive = pkg.read_bytes()
            self.assertIn("root 1 [Release/Data/]", self.run_driver("root", pkg))
            data = root / "package"
            data.mkdir()
            self.run_driver("extract", pkg, data)
            view = root / "view"
            self.assertIn("deploy 0", self.run_driver("deploy", game, view, root / "conflicts.tsv", "weather", data))
            for relative, expected in assets.items():
                self.assertEqual((view / "Data" / relative).read_bytes(), expected)
            self.assertEqual(sky.read_bytes(), b"original sky")
            self.assertFalse((game / "Data/AuthoredWeather.esp").exists())
            self.assertEqual(pkg.read_bytes(), archive)

    def test_bare_enb_is_staged_outside_the_game_data_with_no_binaries(self):
        archive = self.make_zip("bare-preset.zip", {
            "Preset/EnbSeries.INI": b"[EFFECT]\nEnableEffect=true\n",
            "Preset/enblocal.ini": b"[MEMORY]",
            "preset/enbseries/enbeffect.fx": b"authored effect",
            "Preset/enbseries/includes/common.fxh": b"authored include",
            "Preset/enbseries/textures/lens.png": b"authored texture",
            "Preset/d3d9.dll": b"native DLL fixture must not be copied",
            "preset/enbseries/addon.DLL": b"native DLL fixture must not be copied",
            "Preset/enbseries/notes.exe": b"native executable fixture must not be copied",
            "Preset/README.txt": b"readme",
            "Other/not-selected.ini": b"[OTHER]",
        })
        before = archive.read_bytes()
        self.assertIn("root 0 [] installer 0", self.run_driver("root", archive))
        package = self.dir / "host-only-enb"
        root = package / "EnbPreset"
        data = package / "Data"
        root.mkdir(parents=True)
        data.mkdir()
        self.assertIn("enb-root 1 [Preset/]", self.run_driver("enb-extract", archive, root))
        staged = {f.relative_to(root).as_posix() for f in root.rglob("*") if f.is_file()}
        self.assertEqual(staged, {
            "EnbSeries.INI", "enblocal.ini", "enbseries/enbeffect.fx",
            "enbseries/includes/common.fxh", "enbseries/textures/lens.png",
        })
        self.assertEqual(archive.read_bytes(), before)
        self.assertEqual(list(data.iterdir()), [])

        # Even if the package's Data folder is given to the deployment builder,
        # only the separate host folder owns ENB files.
        game = self.dir / "Skyrim-enb-fixture"
        (game / "Data").mkdir(parents=True)
        (game / "Data/Skyrim.esm").write_bytes(b"authored original master")
        (game / "TESV.exe").write_bytes(b"authored original executable")
        view = self.dir / "enb-fixture-view"
        conflicts = self.dir / "enb-fixture-conflicts"
        originals = {p.relative_to(game): p.read_bytes() for p in game.rglob("*") if p.is_file()}
        self.assertIn("deploy 0", self.run_driver("deploy", game, view, conflicts, "enb-fixture", data))
        self.assertEqual({p.relative_to(game): p.read_bytes() for p in game.rglob("*") if p.is_file()}, originals)
        self.assertEqual({p.name for p in (view / "Data").iterdir()}, {"Skyrim.esm"})

    def test_bare_enb_does_not_choose_between_alternatives_or_override_game_data(self):
        alternatives = self.make_zip("enb-alternatives.zip", {
            "First/enbseries.ini": b"[EFFECT]",
            "Second/ENBSERIES.INI": b"[EFFECT]",
        })
        mixed = self.make_zip("enb-and-game-data.zip", {
            "Wrapper/enbseries.ini": b"[EFFECT]",
            "Wrapper/enbseries/textures/only-preset.png": b"preset",
            "Wrapper/Data/textures/game.dds": b"game asset",
        })
        root = self.dir / "unselected-enb"
        root.mkdir()
        self.assertIn("enb-root 0 []", self.run_driver("enb-extract", alternatives, root))
        self.assertIn("root 1 [Wrapper/Data/]", self.run_driver("root", mixed))
        self.assertIn("enb-root 0 [Wrapper/Data/]", self.run_driver("enb-extract", mixed, root))
        self.assertEqual(list(root.iterdir()), [])

    def test_stored_zip64_and_installer_detection(self):
        path = self.dir / "z64.zip"
        with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_STORED, allowZip64=True) as z:
            with z.open("meshes/x.nif", "w", force_zip64=True) as f:
                f.write(b"nif" * 1000)
            z.writestr("fomod/ModuleConfig.xml", "<config/>")
        self.assertIn("root 1 [] installer 1", self.run_driver("root", path))
        dest = self.dir / "out2"; dest.mkdir()
        self.assertIn("extract meshes/x.nif ok", self.run_driver("extract", path, dest))

    def test_installer_path_is_a_complete_fomod_config_name(self):
        archive = self.make_zip("installer-backups.zip", {
            "Backup/FOMOD/ModuleConfig.xml.bak": b"backup",
            "Data/interface/a.txt": b"authored",
        })
        self.assertIn("root 1 [Data/] installer 0", self.run_driver("root", archive))
        archive = self.make_zip("installer-only.zip", {
            "Wrapper/FOMOD/MODULECONFIG.XML": b"<config/>",
            "Wrapper/Blue/payload.txt": b"option",
        })
        self.assertIn("root 0 [] installer 1", self.run_driver("root", archive))

    def test_source_project_does_not_override_sibling_data(self):
        bundle = self.make_zip("with-source.zip", {
            "Package/DaTa/Scripts/Example.pex": b"authored compiled script",
            "Package/Src/skse/example.cpp": b"source",
            "Package/Src/skse/example.h": b"header",
            "Package/Src/skse/Example.vcxproj": b"project",
            "Package/Example.exe": b"other platform executable",
        })
        self.assertIn("root 1 [Package/DaTa/] installer 0", self.run_driver("root", bundle))
        dest = self.dir / "with-source"
        dest.mkdir()
        self.assertIn("extract Scripts/Example.pex ok", self.run_driver("extract", bundle, dest))
        self.assertEqual((dest / "Scripts/Example.pex").read_bytes(), b"authored compiled script")
        self.assertEqual(set(dest.iterdir()), {dest / "Scripts"})

    def test_data_aliases_score_as_one_root(self):
        bundle = self.make_zip("mixed-case-data.zip", {
            "Output/Data/Meshes/first.nif": b"first mesh",
            "output/DATA/meshes/behaviors/second.hkx": b"second behavior",
            "Output/Examples/meshes/other.nif": b"unselected example",
            "Output/Examples/meshes/another.nif": b"unselected example",
        })
        root = self.run_driver("root", bundle)
        self.assertIn("root 1 [output/data/] installer 0", root.lower())
        dest = self.dir / "mixed-case"
        dest.mkdir()
        self.run_driver("extract", bundle, dest)
        files = {p.relative_to(dest).as_posix().lower(): p.read_bytes()
                 for p in dest.rglob("*") if p.is_file()}
        self.assertEqual(files, {
            "meshes/first.nif": b"first mesh",
            "meshes/behaviors/second.hkx": b"second behavior",
        })

    def test_generated_assets_with_sibling_tool_files(self):
        # Authored bytes following the LE BodySlide and FNIS output layout.
        body = "meshes/actors/character/character assets/femalebody_0.nif"
        behavior = "meshes/actors/character/characters female/defaultfemale.hkx"
        extra = "meshes/actors/character/behaviors/authored_generate_only.hkx"
        bundle = self.make_zip("generated-assets.zip", {
            f"Tool Bundle/Data/{body}": b"generated body",
            f"Tool Bundle/data/{behavior}": b"generated behavior",
            f"Tool Bundle/Data/{extra}": b"generated extra",
            "Tool Bundle/CalienteTools/BodySlide/BodySlide.exe": b"tool",
            "Tool Bundle/CalienteTools/BodySlide/SliderSets/example.osp": b"preset",
            "Tool Bundle/CalienteTools/BodySlide/ShapeData/example.osd": b"shape",
        })
        self.assertIn("root 1 [tool bundle/data/] installer 0",
                      self.run_driver("root", bundle).lower())
        data = self.dir / "generated-data"
        data.mkdir()
        self.run_driver("extract", bundle, data)

        def write_package(name, files):
            directory = self.dir / name
            for path, content in files.items():
                target = directory / path
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(content)
            return directory

        def files_in(view):
            root = view / "Data"
            return {p.relative_to(root).as_posix().lower(): p.read_bytes()
                    for p in root.rglob("*") if p.is_file()}

        game = self.dir / "generated-game"
        (game / "Data/Meshes").mkdir(parents=True)
        first_base = {body: b"first base body", behavior: b"first base behavior"}
        second_base = {body: b"second base body", behavior: b"second base behavior"}
        base = write_package("generated-base", first_base)
        other_base = write_package("generated-other-base", second_base)
        view = self.dir / "generated-view"
        conflicts = self.dir / "generated-conflicts.tsv"
        other_view = self.dir / "generated-other-view"
        other_conflicts = self.dir / "generated-other-conflicts.tsv"
        result = self.run_driver("deploy", game, view, conflicts, "generated", base, data)
        self.assertIn("deploy 0  matches 1", result)
        self.assertEqual(files_in(view), {
            body: b"generated body", behavior: b"generated behavior", extra: b"generated extra",
        })
        self.assertIn(f"{body}\t0\t1", conflicts.read_text().lower().splitlines())
        self.assertIn(f"{behavior}\t0\t1", conflicts.read_text().lower().splitlines())
        result = self.run_driver("deploy", game, other_view, other_conflicts, "other-base", other_base)
        self.assertIn("deploy 0  matches 1", result)
        self.assertEqual(files_in(other_view), second_base)
        result = self.run_driver("deploy", game, view, conflicts, "base-only", base)
        self.assertIn("deploy 0  matches 1", result)
        self.assertEqual(files_in(view), first_base)
        self.assertEqual(files_in(other_view), second_base)
        self.assertEqual(files_in(game), {})

    def test_skeleton_winners_follow_each_profile_and_never_reach_the_game(self):
        # Authored bytes exercise competing LE male and female skeleton paths.
        path = "meshes/actors/character/character assets/skeleton.nif"
        female = "meshes/actors/character/character assets female/skeleton_female.nif"
        game = self.dir / "skeleton-game"
        original = {path: b"base skeleton", female: b"base female"}
        packages = {}
        for name, files in {
            "xpms": {path: b"xpms skeleton", female: b"xpms female"},
            "rrf": {path: b"rrf skeleton", female.upper(): b"rrf female"},
            "other": {path: b"other profile skeleton"},
            "original": original,
        }.items():
            root = game / "Data" if name == "original" else self.dir / ("skeleton-" + name)
            for relative, content in files.items():
                (root / relative).parent.mkdir(parents=True, exist_ok=True)
                (root / relative).write_bytes(content)
            packages[name] = root

        def view_files(view):
            root = view / "Data"
            return {p.relative_to(root).as_posix().lower(): p.read_bytes() for p in root.rglob("*") if p.is_file()}

        first, first_conflicts = self.dir / "skeleton-view-a", self.dir / "skeleton-a.tsv"
        second, second_conflicts = self.dir / "skeleton-view-b", self.dir / "skeleton-b.tsv"
        self.assertIn("deploy 0", self.run_driver("deploy", game, first, first_conflicts, "a",
                                                  packages["xpms"], packages["rrf"]))
        self.assertIn("deploy 0", self.run_driver("deploy", game, second, second_conflicts, "b", packages["other"]))
        self.assertEqual(view_files(first), {path: b"rrf skeleton", female: b"rrf female"})
        self.assertIn(f"{path}\t0\t1", first_conflicts.read_text().lower().splitlines())
        self.assertIn(f"{female}\t0\t1", first_conflicts.read_text().lower().splitlines())
        self.assertEqual(view_files(second), {path: b"other profile skeleton", female: b"base female"})
        # Rebuilding the first profile in the opposite order flips both winners.
        self.assertIn("deploy 0", self.run_driver("deploy", game, first, first_conflicts, "a2",
                                                  packages["rrf"], packages["xpms"]))
        self.assertEqual(view_files(first), {path: b"xpms skeleton", female: b"xpms female"})
        self.assertEqual(view_files(second), {path: b"other profile skeleton", female: b"base female"})
        self.assertEqual(view_files(game), original)

    def test_cbbe_and_unp_body_winners_follow_each_profile(self):
        # Small authored LE NIF headers. The markers distinguish providers.
        header = (b"Gamebryo File Format, Version 20.2.0.7\n"
                  + struct.pack("<IBIII", 0x14020007, 1, 12, 1, 83))
        meshes = [f"meshes/actors/character/character assets/femalebody_{weight}.nif"
                  for weight in (0, 1)]
        game = self.dir / "body-game"
        providers = {}
        for name, root in (("original", game / "Data"), ("cbbe", self.dir / "body-cbbe"),
                           ("unp", self.dir / "body-unp")):
            providers[name] = root
            for weight, mesh in enumerate(meshes):
                target = root / mesh
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(header + f"{name}:{weight}".encode("ascii"))

        for winner, loser in (("cbbe", "unp"), ("unp", "cbbe")):
            view = self.dir / f"body-view-{winner}"
            conflicts = self.dir / f"body-{winner}.tsv"
            result = self.run_driver("deploy", game, view, conflicts, winner,
                                     providers[loser], providers[winner])
            self.assertIn("deploy 0", result)
            for mesh in meshes:
                self.assertIn(f"{mesh}\t0\t1", conflicts.read_text().splitlines())

        # Check both views after publishing the second one and verify the base files.
        for weight, mesh in enumerate(meshes):
            for winner in ("cbbe", "unp"):
                path = self.dir / f"body-view-{winner}" / "Data" / mesh
                self.assertEqual(path.read_bytes(), header + f"{winner}:{weight}".encode("ascii"))
            self.assertEqual((game / "Data" / mesh).read_bytes(),
                             header + f"original:{weight}".encode("ascii"))
        self.assertEqual(sorted(p.relative_to(game / "Data").as_posix()
                                for p in (game / "Data").rglob("*") if p.is_file()), meshes)

    def test_hair_packages_keep_headpart_plugins_archive_and_loose_files(self):
        def record(kind, flags, form, data):
            return struct.pack("<4sIIIIHH", kind, len(data), flags, form, 0, 43, 0) + data

        def sub(kind, data):
            return struct.pack("<4sH", kind, len(data)) + data

        fields = (sub(b"HEDR", struct.pack("<fII", 1.7, 1, 0x801))
                  + sub(b"MAST", b"Skyrim.esm\0") + sub(b"DATA", bytes(8)))
        headpart = record(b"HDPT", 0, 0x01000800, sub(b"EDID", b"AuthoredHair\0"))
        headparts = struct.pack("<4sI4sIHHI", b"GRUP", 24 + len(headpart), b"HDPT", 0, 0, 0, 0) + headpart
        classic_bsa_header = struct.pack("<4sIIIIIIII", b"BSA\0", 104, 36, 3, 0, 0, 0, 0, 0)
        packages = {
            "KS": {"KS Hairdo's.esp": record(b"TES4", 0, 0, fields) + headparts,
                   "meshes/authored-ks/hair.nif": b"authored loose hair mesh",
                   "textures/authored-ks/hair.dds": b"authored loose hair texture"},
            "Apachii": {"ApachiiSkyHair.esm": record(b"TES4", 1, 0, fields) + headparts,
                        "ApachiiSkyHair.bsa": classic_bsa_header},
        }
        game = self.dir / "hair-game"
        (game / "Data").mkdir(parents=True)
        roots = []
        for name, files in packages.items():
            path = self.make_zip(f"{name}-hair.zip", {f"{name}/Data/{k}": v for k, v in files.items()})
            self.assertIn("root 1", self.run_driver("root", path))
            root = self.dir / f"{name}-hair"
            root.mkdir()
            self.run_driver("extract", path, root)
            roots.append(root)
        view = self.dir / "hair-view"
        self.assertIn("deploy 0", self.run_driver("deploy", game, view, self.dir / "hair.tsv", "hair", *roots))
        for files in packages.values():
            for relative, data in files.items():
                self.assertEqual((view / "Data" / relative).read_bytes(), data)
        self.assertEqual(list((game / "Data").iterdir()), [])

    def test_game_assets_at_root_stay_with_their_tools(self):
        bundle = self.make_zip("game-assets-and-tools.zip", {
            "Bundle/meshes/body.nif": b"body",
            "Bundle/CalienteTools/BodySlide/Preset.osp": b"preset",
            "Bundle/Data/meshes/example.nif": b"example",
        })
        self.assertIn("root 1 [Bundle/] installer 0", self.run_driver("root", bundle))

    def test_unsafe_names_are_refused(self):
        for i, name in enumerate(["../evil.esp", "/abs.esp", "C:/x.esp", "a/../../b.esp", "con?.esp"]):
            z = self.make_zip(f"bad{i}.zip", {name: b"x"})
            self.assertIn("status unsafe-path", self.run_driver("list", z), name)
        z = self.make_zip("dup.zip", {"Textures/a.dds": b"1", "textures/A.DDS": b"2"})
        self.assertIn("status duplicate", self.run_driver("list", z))
        info = zipfile.ZipInfo("link.esp"); info.create_system = 3; info.external_attr = (0o120777 << 16)
        z = self.make_zip("link.zip", {"link.esp": info})
        self.assertIn("status link", self.run_driver("list", z))
        z = self.dir / "bz.zip"
        with zipfile.ZipFile(z, "w", compression=zipfile.ZIP_BZIP2) as f:
            f.writestr("a.esp", b"x" * 100)
        self.assertIn("status unsupported-method", self.run_driver("list", z))
        (self.dir / "notzip.zip").write_bytes(b"hello world, not a zip file at all")
        self.assertIn("status not-zip", self.run_driver("list", self.dir / "notzip.zip"))

    def test_backslashes_and_non_utf8_names(self):
        path = self.dir / "names.zip"
        with zipfile.ZipFile(path, "w") as z:
            z.writestr("Data\\Textures\\b.dds", b"1")
            info = zipfile.ZipInfo("x.txt"); z.writestr(info, b"2")
        raw = path.read_bytes().replace(b"x.txt", b"\x93\xfa.tx")  # Shift-JIS bytes, no UTF-8 flag
        path.write_bytes(raw)
        out = self.run_driver("list", path)
        self.assertIn("status ok", out)
        self.assertIn("skipped 1", out)
        self.assertIn("file Data/Textures/b.dds", out)

    def test_no_game_data(self):
        z = self.make_zip("docs.zip", {"readme.txt": b"x", "images/a.png": b"y"})
        self.assertIn("root 0", self.run_driver("root", z))

    def test_racemenu_preset_stays_in_the_selected_profile_overlay(self):
        source = self.dir / "chosen.jslot"
        payload = b'{"authoredFixture":true}'
        source.write_bytes(payload)
        package = self.dir / "preset-package"
        package.mkdir()
        for bad in ("other.slot", ".jslot", "../outside.jslot", "absolute\\outside.jslot", "C:alias.jslot"):
            self.assertNotIn("preset 0\n", self.run_driver("preset", source, bad, package))
        self.assertEqual(list(package.iterdir()), [])
        self.assertFalse((self.dir / "outside.jslot").exists())

        name = "Authored Appearance.JSLOT"
        relative = Path("SKSE/Plugins/CharGen/Presets") / name
        self.assertEqual(self.run_driver("preset", source, name, package), "preset 0\n")
        self.assertEqual((package / relative).read_bytes(), payload)
        replacement = self.dir / "changed.jslot"
        replacement.write_bytes(b"different")
        self.assertNotIn("preset 0\n", self.run_driver("preset", replacement, name, package))
        self.assertEqual((package / relative).read_bytes(), payload)

        game = self.dir / "preset-game"
        (game / "Data").mkdir(parents=True)
        enabled, empty = self.dir / "preset-enabled", self.dir / "preset-disabled"
        for key in ("first-launch", "rebuilt-view"):
            self.assertIn("deploy 0  matches 1", self.run_driver("deploy", game, enabled,
                          self.dir / "preset-conflicts.tsv", key, package))
            self.assertEqual((enabled / "Data" / relative).read_bytes(), payload)
        self.assertIn("deploy 0  matches 1", self.run_driver("deploy", game, empty,
                      self.dir / "other-preset-conflicts.tsv", "another-profile"))
        self.assertFalse((empty / "Data" / relative).exists())
        self.assertEqual(list((game / "Data").iterdir()), [])
        self.assertEqual(source.read_bytes(), payload)

    def ece_read(self, root, slot, env=None, *, bundled=False):
        command = "ece-bundled-read" if bundled else "ece-read"
        result = subprocess.run([str(self.bin), command, str(root), str(slot)], timeout=15,
                                env=env, check=True, capture_output=True)
        status, data = result.stdout.split(b"\n", 1)
        return int(status), data

    def ece_list(self, root, env=None, *, bundled=False):
        command = "ece-bundled-list" if bundled else "ece-list"
        return tuple(map(int, self.run_driver(command, root, env=env).split()))

    def test_ece_bundled_inventory_is_ordered_read_only_and_relative_to_deployed_data(self):
        data = self.dir / "ece-bundled"
        data.mkdir()
        self.assertEqual(self.ece_list(data, bundled=True), (errno.ENOENT, 0))
        self.assertEqual(self.ece_read(data, 0, bundled=True), (errno.ENOENT, b""))
        self.assertEqual(list(data.iterdir()), [])
        folder = data / "MESHES/charactermakingextender/pReSeTs"
        folder.mkdir(parents=True)
        for name in ("preset.txt", "_1_commonTriRaces.slot", "Nordpreset1.slot.bak", "NordPreset2.slot",
                     "ygNordpreset3.slot", "WoodElfPreset1.jslot"):
            (folder / name).write_bytes(b"unrelated")
        self.assertEqual(self.ece_list(data, bundled=True), (0, 0))
        for bad in (10, 2**32 - 1):
            self.assertEqual(self.run_driver("ece-bundled-name", bad), "")
            self.assertEqual(self.ece_read(data, bad, bundled=True), (errno.EINVAL, b""))
        for i, name in enumerate(ECE_BUNDLED):
            self.assertEqual(self.run_driver("ece-bundled-name", i).strip(), name)
            self.assertEqual(self.ece_read(data, i, bundled=True), (errno.ENOENT, b""))
            target = folder / name.swapcase()
            payload = bytes([i, 0, 255, 10])
            target.write_bytes(payload)
            before = target.stat()
            self.assertEqual(self.ece_list(data, bundled=True), (0, (1 << (i + 1)) - 1))
            self.assertEqual(self.ece_read(data, i, bundled=True), (0, payload))
            self.assertEqual(target.stat().st_mtime_ns, before.st_mtime_ns)
        self.assertEqual(self.ece_list(data), (errno.ENOENT, 0))
        self.assertEqual([p.name for p in data.iterdir()], ["MESHES"])

    def test_ece_bundled_refuses_unsafe_entries_and_ambiguous_winners(self):
        data = self.dir / "ece-bundled-safety"
        folder = data / ECE_PRESETS
        folder.mkdir(parents=True)
        outside = self.dir / "outside.slot"
        outside.write_bytes(b"outside")
        paths = [folder / name for name in ECE_BUNDLED]
        paths[0].symlink_to(outside)
        os.link(outside, paths[1])
        paths[2].mkdir()
        paths[3].touch()
        paths[4].write_bytes(b"x" * (1024 * 1024 + 1))
        self.assertEqual(self.ece_list(data, bundled=True), (0, 31))
        for i in range(5):
            self.assertEqual(self.ece_read(data, i, bundled=True), (errno.EFBIG if i == 4 else errno.EINVAL, b""))
        self.assertEqual(outside.read_bytes(), b"outside")
        linked = self.dir / "ece-bundled-link"
        linked.mkdir()
        (linked / "meshes").symlink_to(data / "meshes", target_is_directory=True)
        error, mask = self.ece_list(linked, bundled=True)
        self.assertNotEqual(error, 0)
        self.assertEqual(mask, 0)
        self.assertEqual(self.ece_read(linked, 0, bundled=True), (error, b""))
        if not (data / "MESHES").exists():
            paths[5].write_bytes(b"one")
            (folder / ECE_BUNDLED[5].upper()).write_bytes(b"two")
            self.assertEqual(self.ece_list(data, bundled=True), (0, 63))
            self.assertEqual(self.ece_read(data, 5, bundled=True), (errno.EINVAL, b""))
            (data / "MESHES").mkdir()
            self.assertEqual(self.ece_list(data, bundled=True), (errno.EINVAL, 0))
            self.assertEqual(self.ece_read(data, 9, bundled=True), (errno.EINVAL, b""))

    def test_ece_bundled_reads_the_winning_package_in_each_view(self):
        root = self.dir / "ece-preset-views"
        game, first, second = (root / name for name in ("game", "first", "second"))
        (game / "Data").mkdir(parents=True)
        for package in (first, second):
            folder = package / ECE_PRESETS
            folder.mkdir(parents=True)
            (folder / ECE_BUNDLED[2]).write_bytes(package.name.encode())
        for loser, winner in ((first, second), (second, first)):
            view = root / (winner.name + "-view")
            log = self.run_driver("deploy", game, view, view.with_suffix(".tsv"), winner.name, loser, winner)
            self.assertIn("deploy 0  matches 1", log)
            self.assertEqual(self.ece_list(view / "Data", bundled=True), (0, 4))
            self.assertEqual(self.ece_read(view / "Data", 2, bundled=True), (0, winner.name.encode()))
        self.assertEqual(list((game / "Data").iterdir()), [])

    def test_ece_bundled_owned_data(self):
        owned = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not owned:
            self.skipTest("Set SKYRIM_TEST_ECE_DEFAULT_DATA to the private ECE 1.59 00 Main contents.")
        data = Path(owned)
        self.assertEqual(self.ece_list(data, bundled=True), (0, 1023))
        lengths = (827, 2328, 5815, 832, 781, 767, 842, 805, 826, 774)
        for i, name in enumerate(ECE_BUNDLED):
            with self.subTest(name=name):
                status, payload = self.ece_read(data, i, bundled=True)
                self.assertEqual((status, len(payload)), (0, lengths[i]))
                original = (data / ECE_PRESETS / name).read_bytes()
                self.assertEqual(hashlib.sha256(payload).digest(), hashlib.sha256(original).digest())

    def test_ece_slot_import_is_private_and_uses_only_the_numbered_slot(self):
        """Verify storage for a compatible ECE runtime without invoking the DLL or game."""
        source = self.dir / "authored_original.slot"
        source.write_bytes(b"authored ECE slot")
        inbox = self.dir / "ece-inbox"
        inbox.mkdir()
        staged = inbox / "first.slot"
        shutil.copyfile(source, staged)
        active, other = self.dir / "ece-active", self.dir / "ece-other"
        active.mkdir()
        other.mkdir()
        for bad in ("legacy.slot", "_0_commonTriRaces.slot", "_01_commonTriRaces.slot",
                    "_41_commonTriRaces.slot", "_410_commonTriRaces.slot",
                    "_+1_commonTriRaces.slot", "_1_customRace.slot", "_1_commonTriRaces.jslot",
                    "../_1_commonTriRaces.slot", "dir\\_1_commonTriRaces.slot",
                    "_1_commonTriRaces.slot.tmp", "_1_commonTriRaces.slot "):
            with self.subTest(name=bad):
                self.assertEqual(self.run_driver("ece-slot", staged, bad, active), f"ece-slot {errno.EINVAL} 0\n")
        self.assertEqual(list(active.iterdir()), [])
        selected_link = inbox / "from-link.slot"
        selected_link.symlink_to(source)
        self.assertEqual(self.run_driver("ece-slot", selected_link, "_2_commonTriRaces.slot", active),
                         f"ece-slot {errno.EINVAL} 2\n")
        self.assertEqual(list(active.iterdir()), [])

        saves = Path("Documents/My Games/Skyrim")
        cme = active / saves / "cme_Save"
        cme.mkdir(parents=True)
        self.assertEqual(self.run_driver("ece-slot", staged, "_1_COMMONTRIRACES.SLOT", active), "ece-slot 0 1\n")
        self.assertEqual(self.ece_read(active, 1), (errno.EINVAL, b""))  # Inbox link still exists.
        staged.unlink()
        target = cme / "_1_commonTriRaces.slot"
        self.assertEqual(self.ece_read(active, 1), (0, source.read_bytes()))
        self.assertEqual(target.read_bytes(), source.read_bytes())
        self.assertEqual(list(other.iterdir()), [])
        target.write_bytes(b"independent profile data")
        self.assertEqual(source.read_bytes(), b"authored ECE slot")
        self.assertFalse((active / "Data").exists())

        staged = inbox / "second.slot"
        staged.write_bytes(b"different profile slot")
        self.assertEqual(self.run_driver("ece-slot", staged, "_1_commonTriRaces.slot", active),
                         f"ece-slot {errno.EEXIST} 1\n")
        self.assertEqual(target.read_bytes(), b"independent profile data")
        self.assertEqual(self.run_driver("ece-slot", staged, "_1_commonTriRaces.slot", other), "ece-slot 0 1\n")
        staged.unlink()
        self.assertEqual((other / saves / "CME_save" / target.name).read_bytes(), b"different profile slot")
        self.assertEqual(self.ece_read(active, 1), (0, b"independent profile data"))
        self.assertEqual(self.ece_read(other, 1), (0, b"different profile slot"))

        outside = self.dir / "ece-outside"
        outside.mkdir()
        link_profile = self.dir / "ece-linked"
        (link_profile / saves).mkdir(parents=True)
        (link_profile / saves / "CME_save").symlink_to(outside, target_is_directory=True)
        staged = inbox / "slot40.slot"
        staged.write_bytes(b"maximum slot")
        end = "_40_commonTriRaces.slot"
        self.assertNotEqual(self.run_driver("ece-slot", staged, end, link_profile), "ece-slot 0 40\n")
        self.assertEqual(list(outside.iterdir()), [])
        self.assertEqual(self.run_driver("ece-slot", staged, end, active), "ece-slot 0 40\n")
        self.assertEqual((cme / end).read_bytes(), b"maximum slot")
        self.assertFalse((other / saves / "CME_save" / end).exists())

        occupied = other / saves / "CME_save" / "_40_COMMONTRIRACES.SLOT"
        occupied.write_bytes(b"older case spelling")
        staged.unlink()
        staged.write_bytes(b"new maximum slot")
        self.assertEqual(self.run_driver("ece-slot", staged, end, other), f"ece-slot {errno.EEXIST} 40\n")
        self.assertEqual(occupied.read_bytes(), b"older case spelling")
        self.assertEqual(sum(p.name.lower() == end.lower() for p in occupied.parent.iterdir()), 1)

    def test_ece_copy_publishes_in_first_free_numbered_slot(self):
        profile = self.dir / "ece-edited"
        profile.mkdir()
        stage = self.dir / "edited-inbox.slot"
        stage.write_bytes(b"first draft")
        self.assertEqual(self.run_driver("ece-copy", stage, profile), "ece-copy 0 1\n")
        stage.unlink()
        self.assertEqual(self.ece_read(profile, 1), (0, b"first draft"))
        cme = profile / "Documents/My Games/Skyrim/CME_save"
        existing = cme / "_2_COMMONTRIRACES.SLOT"
        existing.write_bytes(b"mixed-case occupied")
        (cme / "_4_commonTriRaces.slot").write_bytes(b"canonical occupied")
        stage.write_bytes(b"another draft")
        self.assertEqual(self.run_driver("ece-copy", stage, profile), "ece-copy 0 3\n")
        stage.unlink()
        self.assertEqual(self.ece_read(profile, 3), (0, b"another draft"))
        self.assertEqual(existing.read_bytes(), b"mixed-case occupied")
        self.assertEqual(self.ece_read(profile, 4), (0, b"canonical occupied"))

    def test_ece_copy_full_profile_and_invalid_stage_keep_all_files(self):
        profile = self.dir / "ece-full"
        cme = profile / "Documents/My Games/Skyrim/CME_save"
        cme.mkdir(parents=True)
        stage = self.dir / "ece-draft-input"
        self.assertEqual(self.run_driver("ece-copy", stage, profile), f"ece-copy {errno.ENOENT} 0\n")
        stage.touch()
        self.assertEqual(self.run_driver("ece-copy", stage, profile), f"ece-copy {errno.EINVAL} 0\n")
        self.assertEqual(list(cme.iterdir()), [])
        self.assertEqual(stage.read_bytes(), b"")
        expected = {f"_{i}_commonTriRaces.slot": bytes([i]) for i in range(1, 41)}
        for name, data in expected.items():
            (cme / name).write_bytes(data)
        stage.write_bytes(b"this draft still belongs to its caller")
        self.assertEqual(self.run_driver("ece-copy", stage, profile), f"ece-copy {errno.ENOSPC} 0\n")
        self.assertEqual({p.name: p.read_bytes() for p in cme.iterdir()}, expected)
        self.assertEqual(stage.read_bytes(), b"this draft still belongs to its caller")

    def test_concurrent_ece_copy_publications_preserve_each_draft(self):
        profile = self.dir / "ece-concurrent"
        cme = profile / "Documents/My Games/Skyrim/CME_save"
        cme.mkdir(parents=True)
        (cme / "_1_commonTriRaces.slot").write_bytes(b"existing")
        pairs = []
        rpipe, wpipe = os.pipe()
        with os.fdopen(rpipe, "rb") as gate, os.fdopen(wpipe, "wb") as release, ExitStack() as children:
            try:
                for i in range(12):
                    staged = self.dir / f"concurrent-{i}.slot"
                    staged.write_bytes(bytes([i, 17, 32]))
                    process = children.enter_context(subprocess.Popen(
                        [self.bin, "ece-copy", staged, profile, "--wait"],
                        stdin=gate, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True))
                    pairs.append((process, staged))
                for process, _ in pairs:
                    self.assertEqual(process.stdout.readline(), "ready\n")
            finally:
                release.write(b"x" * len(pairs))
                release.flush()
            published = {}
            for process, staged in pairs:
                out, err = process.communicate(timeout=15)
                self.assertEqual(process.returncode, 0, err)
                _, status, slot = out.split()
                self.assertEqual(int(status), 0, out)
                slot = int(slot)
                self.assertNotIn(slot, published)
                published[slot] = staged.read_bytes()
                staged.unlink()
            self.assertEqual(set(published), set(range(2, len(pairs) + 2)))
            # Reads require a stable profile directory, including its siblings.
            for slot, original in published.items():
                self.assertEqual(self.ece_read(profile, slot), (0, original))
        self.assertEqual(self.ece_read(profile, 1), (0, b"existing"))

    def test_ece_list_and_read_case_matched_paths_without_creating_files(self):
        profile = self.dir / "ece-lookup"
        folder = profile
        folder.mkdir()
        for part in ("docuMENTS", "my GAMEs", "SKYRIM", "cMe_Save"):
            self.assertEqual(self.ece_list(profile), (errno.ENOENT, 0))
            self.assertEqual(self.ece_read(profile, 9), (errno.ENOENT, b""))
            self.assertEqual(list(folder.iterdir()), [])
            folder = folder / part
            folder.mkdir()
        self.assertEqual(self.ece_list(profile), (0, 0))
        for name in ("old.slot", "_0_commonTriRaces.slot", "_09_commonTriRaces.slot", "_41_commonTriRaces.slot",
                     "_9_customRace.slot", "_9_commonTriRaces.slot.bak", "_9_commonTriRaces.jslot"):
            (folder / name).write_bytes(b"unrelated")
        self.assertEqual(self.ece_list(profile), (0, 0))
        self.assertEqual(self.ece_read(profile, 9), (errno.ENOENT, b""))
        for slot in (0, 41, 2**32 - 1):
            self.assertEqual(self.ece_read(profile, slot), (errno.EINVAL, b""))
        for slot in (1, 10, 40):
            path = folder / f"_{slot}_COMMONTRIRACES.SLOT"
            payload = bytes([slot, 255, 0, 10])
            path.write_bytes(payload)
            before = path.stat()
            self.assertEqual(self.ece_read(profile, slot), (0, payload))
            self.assertEqual(path.read_bytes(), payload)
            self.assertEqual(path.stat().st_mtime_ns, before.st_mtime_ns)
        self.assertEqual(self.ece_list(profile), (0, 1 | 1 << 9 | 1 << 39))

    def test_ece_read_rejects_unsafe_entries_and_out_of_bounds_lengths(self):
        profile = self.dir / "ece-safety"
        folder = profile / "Documents/My Games/Skyrim/CME_save"
        folder.mkdir(parents=True)
        outside = self.dir / "original.slot"
        outside.write_bytes(b"original")
        def target(slot):
            return folder / f"_{slot}_commonTriRaces.slot"
        target(1).symlink_to(outside)
        os.link(outside, target(2))
        target(3).mkdir()
        os.mkfifo(target(4))
        target(5).touch()
        limit = bytes(range(256)) * 4096
        target(6).write_bytes(limit)
        target(7).write_bytes(limit + b"!")
        self.assertEqual(self.ece_list(profile), (0, 127))  # Presence alone does not authorize a read.
        for slot in range(1, 6):
            self.assertEqual(self.ece_read(profile, slot), (errno.EINVAL, b""))
        self.assertEqual(self.ece_read(profile, 6), (0, limit))
        self.assertEqual(self.ece_read(profile, 7), (errno.EFBIG, b""))
        self.assertEqual(outside.read_bytes(), b"original")
        linked = self.dir / "ece-parent-link"
        linked.mkdir()
        (linked / "Documents").symlink_to(profile / "Documents", target_is_directory=True)
        self.assertNotEqual(self.ece_read(linked, 6)[0], 0)
        status, mask = self.ece_list(linked)
        self.assertNotEqual(status, 0)
        self.assertEqual(mask, 0)

    def test_ece_duplicate_names_and_parents_are_ambiguous(self):
        profile = self.dir / "ece-alias"
        folder = profile / "Documents/My Games/Skyrim/CME_save"
        folder.mkdir(parents=True)
        if (profile / "documents").exists():
            self.skipTest("Different case spellings require a case-sensitive filesystem")
        (folder / "_13_commonTriRaces.slot").write_bytes(b"first")
        (folder / "_13_COMMONTRIRACES.SLOT").write_bytes(b"second")
        self.assertEqual(self.ece_list(profile), (0, 1 << 12))
        self.assertEqual(self.ece_read(profile, 13), (errno.EINVAL, b""))
        (profile / "documents").mkdir()
        self.assertEqual(self.ece_list(profile), (errno.EINVAL, 0))
        self.assertEqual(self.ece_read(profile, 1), (errno.EINVAL, b""))

    def test_ece_scans_are_bounded_and_never_return_partial_results(self):
        profile = self.dir / "ece-limit"
        folder = profile / "Documents/My Games/Skyrim/CME_save"
        folder.mkdir(parents=True)
        (folder / "_1_commonTriRaces.slot").write_bytes(b"one")
        for index in range(4095):
            (folder / str(index)).touch()
        self.assertEqual(self.ece_list(profile), (0, 1))
        self.assertEqual(self.ece_read(profile, 1), (0, b"one"))
        (folder / "overflow").touch()
        self.assertEqual(self.ece_list(profile), (errno.EOVERFLOW, 0))
        self.assertEqual(self.ece_read(profile, 1), (errno.EOVERFLOW, b""))
        # A merged meshes directory can exceed the individual preset folder limit.
        data = self.dir / "ece-many-meshes"
        data.mkdir()
        folder.rename(data / "meshes")
        presets = data / ECE_PRESETS
        presets.mkdir(parents=True)
        (presets / ECE_BUNDLED[9]).write_bytes(b"winner")
        self.assertEqual(self.ece_list(data, bundled=True), (0, 1 << 9))
        self.assertEqual(self.ece_read(data, 9, bundled=True), (0, b"winner"))

    @unittest.skipUnless(sys.platform.startswith("linux"), "fault injection uses GNU ld --wrap")
    def test_ece_read_discards_incomplete_or_changed_snapshots(self):
        profile = self.dir / "ece-interrupted"
        folder = profile / "Documents/My Games/Skyrim/CME_save"
        folder.mkdir(parents=True)
        path = folder / "_1_commonTriRaces.slot"
        path.write_bytes(b"original")
        (folder / "extra").touch()
        cases = [(str(folder), "read", errno.EIO, True), (str(folder), "close", errno.EIO, True),
                 ("Documents", "replace", errno.ESTALE, True), ("CME_save", "change", errno.ESTALE, True),
                 (path.name, "replace", errno.ESTALE, False), (path.name, "change", errno.ESTALE, False),
                 (path.name, "volume", errno.EXDEV, False), (str(path), "short-slot", errno.EIO, False)]
        for name, operation, error, check_list in cases:
            with self.subTest(name=name, operation=operation):
                env = dict(os.environ, TEST_DEPLOY_DIR_PATH=name, TEST_DEPLOY_DIR_OPERATION=operation)
                self.assertEqual(self.ece_read(profile, 1, env), (error, b""))
                if check_list:
                    self.assertEqual(self.ece_list(profile, env), (error, 0))
        self.assertEqual(path.read_bytes(), b"original")

    def check_skydream_chargen_winner(self, ece):
        with tempfile.TemporaryDirectory(prefix="mod-chargen-view-") as tmp:
            root = Path(tmp)
            binary = kernel_file_fixture(root)
            mesh = Path("meshes/Actors/Character/Character Assets/FemaleHeadCharGen.tri")
            game, default, competitor = [root / leaf for leaf in ("game", "default", "competitor")]
            stock = b"authored initial game file"
            other = b"authored other profile winner"
            for base, contents in ((game / "Data", stock), (default, ece), (competitor, other)):
                target = base / mesh
                target.parent.mkdir(parents=True)
                target.write_bytes(contents)
            face_nif = b"authored separate face mesh"
            (game / "Data" / mesh.with_name("FemaleHead.nif")).write_bytes(face_nif)

            # FaceGen constructs the meshes-relative resource. Kernel32 sees
            # a Data-rooted loose request. This fixture starts at that boundary.
            entry = r"Data\meshes\Actors\Character\Character Assets\FemaleHeadCharGen.tri"
            absolute = "C:\\Skyrim\\" + entry.upper()
            for name, order, expected in (
                ("ece-view", (competitor, default), ece),
                ("other-view", (default, competitor), other),
            ):
                view = root / name
                log = self.run_driver("deploy", game, view, root / (name + ".tsv"), name, *order)
                self.assertIn("deploy 0  matches 1", log)
                for request in (entry, absolute):
                    result = subprocess.run([binary, view, request], check=True, capture_output=True, timeout=15)
                    self.assertEqual(hashlib.sha256(result.stdout).digest(), hashlib.sha256(expected).digest())

                # Unknown TRI variants and the wrong extension at the same
                # stem miss. A different file that exists gets its own bytes.
                for request in (entry.removeprefix("Data\\"),
                                entry.replace(".tri", ".nif"),
                                entry.replace("CharGen", "Races")):
                    result = subprocess.run([binary, view, request], capture_output=True, timeout=15)
                    self.assertEqual((result.returncode, result.stdout), (3, b""))
                result = subprocess.run([binary, view, entry.replace("CharGen.tri", ".nif")],
                                        check=True, capture_output=True, timeout=15)
                self.assertEqual(result.stdout, face_nif)
            result = subprocess.run([binary, game, entry], check=True, capture_output=True, timeout=15)
            self.assertEqual(result.stdout, stock)
            self.assertEqual((game / "Data" / mesh).read_bytes(), stock)

    def test_skydream_chargen_reads_the_active_profile_winner(self):
        self.check_skydream_chargen_winner(b"FRTRI003 authored exact-path profile test")

    def test_skydream_chargen_reads_the_owned_ece_tri(self):
        owned = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not owned:
            self.skipTest("Set SKYRIM_TEST_ECE_DEFAULT_DATA to the private Data contents from ECE 1.59 00 Main.")
        path = Path(owned) / "meshes/actors/character/character assets/femaleheadchargen.tri"
        with path.open("rb") as stream:
            tri = stream.read(803425)
        self.assertEqual(hashlib.sha256(tri).hexdigest(),
                         "39f940fcf6f2b3cb3f9ffefca09e5bc82ea676ec12251e4e61cf1abd5df09475")
        self.check_skydream_chargen_winner(tri)
        self.assertEqual(hashlib.sha256(path.read_bytes()).digest(), hashlib.sha256(tri).digest())


    def test_source_change_within_one_second_invalidates_the_view(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game, view, report = root / "game", root / "view", root / "conflicts.tsv"
            (game / "Data").mkdir(parents=True)
            source = game / "Data/item.txt"
            second = 1_700_000_000 * 10**9

            def write_and_key(data, nanos):
                source.write_bytes(data)
                os.utime(source, ns=(second, second + nanos))
                status, error, key = self.run_driver("signature", game).split()
                self.assertEqual((status, error), ("signature", "0"))
                return key

            old = write_and_key(b"old", 100_000_000)
            self.assertIn("deploy 0", self.run_driver("deploy", game, view, report, old))
            self.assertEqual(self.run_driver("matches", view, report, old).strip(), "matches 1")
            new = write_and_key(b"new", 800_000_000)
            self.assertNotEqual(new, old)
            self.assertEqual(self.run_driver("matches", view, report, new).strip(), "matches 0")
            self.assertIn("deploy 0", self.run_driver("deploy", game, view, report, new))
            self.assertEqual((view / "Data/item.txt").read_bytes(), b"new")
            self.assertEqual(self.run_driver("matches", view, report, new).strip(), "matches 1")

    @unittest.skipUnless(sys.platform.startswith("linux"), "directory fault injection uses GNU ld --wrap")
    def test_incomplete_tree_keeps_previous_view_and_conflicts(self):
        for operation in ("read", "close"):
            with self.subTest(operation=operation), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                game, package, view, report = (root / name for name in ("game", "package", "view", "conflicts.tsv"))
                (game / "Data").mkdir(parents=True)
                (game / "Data/original.txt").write_bytes(b"old")
                (game / "Skyrim.ini").write_text("fixture")
                meshes = package / "meshes"
                meshes.mkdir(parents=True)
                for name in ("one.nif", "two.nif"):
                    (meshes / name).write_text(name)
                self.assertIn("deploy 0", self.run_driver("deploy", game, view, report, "old"))
                previous_report = report.read_bytes()
                env = dict(os.environ, TEST_DEPLOY_DIR_PATH=str(meshes), TEST_DEPLOY_DIR_OPERATION=operation)
                self.assertEqual(self.run_driver("signature", package, env=env).strip(), f"signature {errno.EIO} 0")
                for target in (meshes, root / "view.building"):
                    with self.subTest(target=target.name):
                        env["TEST_DEPLOY_DIR_PATH"] = str(target)
                        out = self.run_driver("deploy", game, view, report, "new", package, env=env)
                        self.assertIn(f"deploy {errno.EIO} ", out)
                        self.assertIn("matches 0", out)
                        self.assertEqual(self.run_driver("matches", view, report, "old").strip(), "matches 1")
                        self.assertEqual(report.read_bytes(), previous_report)
                        self.assertEqual((view / "Data/original.txt").read_bytes(), b"old")
                        self.assertFalse((view / "Data/meshes").exists())
                        self.assertFalse(list(root.glob("view.conflicts.*")))
                        self.assertFalse((root / "view.building").exists())
                self.assertIn("deploy 0", self.run_driver("deploy", game, view, report, "new", package))
                self.assertEqual(self.run_driver("matches", view, report, "new").strip(), "matches 1")
                for name in ("one.nif", "two.nif"):
                    self.assertEqual((view / "Data/meshes" / name).read_text(), name)

    @unittest.skipUnless(sys.platform.startswith("linux"), "directory fault injection uses GNU ld --wrap")
    def test_original_asset_index_is_built_during_the_clone(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game, mod, view, report = (root / path for path in ("game", "mod", "view", "conflicts.tsv"))
            original = game / "dAtA/Meshes/Body.NIF"
            replacement = mod / "meshes/body.nif"
            for path, contents in ((original, b"original"), (replacement, b"replacement")):
                path.parent.mkdir(parents=True)
                path.write_bytes(contents)
            # A second directory walk of the just-cloned meshes would fail here.
            env = dict(os.environ, TEST_DEPLOY_DIR_PATH=str(root / "view.building/dAtA/Meshes"),
                       TEST_DEPLOY_DIR_OPERATION="close")
            out = self.run_driver("deploy", game, view, report, "profile", mod, env=env)
            self.assertIn("deploy 0  matches 1", out)
            self.assertEqual((view / "dAtA/Meshes/Body.NIF").read_bytes(), b"replacement")
            self.assertIn("Meshes/Body.NIF\t-1\t0", report.read_text().splitlines())
            self.assertEqual(original.read_bytes(), b"original")

    def test_non_directory_data_root_preserves_previous_profile(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game, view, report = (root / path for path in ("game", "view", "conflicts.tsv"))
            game.mkdir()
            # A game with no Data gets an empty Data folder for the profile's packages.
            self.assertIn("deploy 0  matches 1", self.run_driver("deploy", game, view, report, "old"))
            self.assertTrue((view / "Data").is_dir())
            previous_report = report.read_bytes()
            (game / "DATA").write_bytes(b"not a directory")
            out = self.run_driver("deploy", game, view, report, "new")
            self.assertIn(f"deploy {errno.ENOTDIR} ", out)
            self.assertEqual(self.run_driver("matches", view, report, "old").strip(), "matches 1")
            self.assertEqual(report.read_bytes(), previous_report)

    def test_deploy_overlay_priority_protection_and_reuse(self):
        game = self.dir / "game"; (game / "Data/Textures").mkdir(parents=True)
        (game / "Data/Skyrim.esm").write_bytes(b"orig-esm")
        (game / "Data/Textures/Sky.dds").write_bytes(b"orig-sky")
        (game / "TESV_unpacked.exe").write_bytes(b"exe")
        a = self.dir / "pkgA"; (a / "textures").mkdir(parents=True)
        (a / "textures/sky.DDS").write_bytes(b"A-sky")
        (a / "textures/new.dds").write_bytes(b"A-new")
        (a / "skyrim.esm").write_bytes(b"evil")
        b = self.dir / "pkgB"; (b / "TEXTURES").mkdir(parents=True)
        (b / "TEXTURES/new.dds").write_bytes(b"B-new")
        (b / "B.esp").write_bytes(b"TES4")
        view = self.dir / "view"; conflicts = self.dir / "conflicts.tsv"
        out = self.run_driver("deploy", game, view, conflicts, "key-1", a, b)
        self.assertIn("deploy 0  matches 1", out)
        self.assertIn("signature-stable 1", out)
        self.assertEqual((view / "Data/Textures/Sky.dds").read_bytes(), b"A-sky")
        self.assertEqual((view / "Data/Textures/new.dds").read_bytes(), b"B-new")
        self.assertEqual((view / "Data/Skyrim.esm").read_bytes(), b"orig-esm")
        self.assertEqual((view / "Data/B.esp").read_bytes(), b"TES4")
        self.assertFalse((view / "Data/textures").exists() and (view / "Data/Textures").exists()
                         and not os.path.samefile(view / "Data/textures", view / "Data/Textures"))
        self.assertEqual((game / "Data/Textures/Sky.dds").read_bytes(), b"orig-sky")
        rows = conflicts.read_text().splitlines()
        self.assertIn("Textures/Sky.dds\t-1\t0", rows)
        self.assertIn("Textures/new.dds\t0\t1", rows)
        self.assertIn("Skyrim.esm\t0\t-1", rows)  # The protected original wins.
        (view / "TESV_unpacked.exe").write_bytes(b"isolated test write")
        (view / "Data/B.esp").write_bytes(b"isolated package write")
        self.assertEqual((game / "TESV_unpacked.exe").read_bytes(), b"exe")
        self.assertEqual((b / "B.esp").read_bytes(), b"TES4")
        before_conflicts = conflicts.read_bytes()
        self.assertNotIn("deploy 0 ", self.run_driver("deploy", game, view, conflicts, "incomplete", self.dir / "missing-package"))
        self.assertEqual(conflicts.read_bytes(), before_conflicts)
        self.assertEqual((view / "Data/B.esp").read_bytes(), b"isolated package write")
        # Rebuild with fewer packages replaces the view atomically.
        out = self.run_driver("deploy", game, view, conflicts, "key-2")
        self.assertIn("deploy 0  matches 1", out)
        self.assertEqual((view / "Data/Textures/Sky.dds").read_bytes(), b"orig-sky")
        self.assertFalse((view / "Data/B.esp").exists())
        self.assertFalse(Path(str(view) + ".old").exists())

    def test_deploy_leaves_out_the_paths_listed_next_to_a_package(self):
        game = self.dir / "game-x"; (game / "Data").mkdir(parents=True)
        (game / "Data/Skyrim.esm").write_bytes(b"esm")
        gen = self.dir / "gen" / "Data"; (gen / "meshes/x").mkdir(parents=True)
        (gen / "meshes/x/a.nif").write_bytes(b"generated-a")
        (gen / "meshes/x/b.nif").write_bytes(b"generated-b")
        (gen / "meshes/x/c.nif").write_bytes(b"generated-c")
        (self.dir / "gen/exclude.txt").write_text("meshes/x/A.NIF\nmeshes/x/c.nif\n\n")
        mod = self.dir / "mod-x" / "Data"; (mod / "meshes/x").mkdir(parents=True)
        (mod / "meshes/x/c.nif").write_bytes(b"mod-c")
        view = self.dir / "view-x"; conflicts = self.dir / "conflicts-x.tsv"
        out = self.run_driver("deploy", game, view, conflicts, "key-x", gen, mod)
        self.assertIn("deploy 0  matches 1", out)
        self.assertFalse((view / "Data/meshes/x/a.nif").exists())              # listed (case-insensitively): not placed
        self.assertEqual((view / "Data/meshes/x/b.nif").read_bytes(), b"generated-b")
        self.assertEqual((view / "Data/meshes/x/c.nif").read_bytes(), b"mod-c")    # the MOD's own file is placed by the MOD
        self.assertNotIn("meshes/x/c.nif\t0\t1", conflicts.read_text().splitlines())   # and no conflict is recorded for the listed one
        # without the list the generated file is placed (and then replaced by the later MOD)
        (self.dir / "gen/exclude.txt").unlink()
        out = self.run_driver("deploy", game, view, conflicts, "key-y", gen, mod)
        self.assertTrue((view / "Data/meshes/x/a.nif").exists())


    def test_prior_view_survives_a_late_conflict_report_failure(self):
        root = self.dir / "rollback"
        original_files = {
            "Data/Skyrim.esm": b"original base master",
            "Data/Dragonborn.esm": b"original DLC master",
            "Data/Dragonborn.bsa": b"original DLC archive",
            "Data/Textures/Sky.dds": b"original texture",
        }

        def package(name, files):
            folder = root / name
            for relative, data in files.items():
                path = folder / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
            return folder

        def snapshot(directory):
            return {p.relative_to(directory).as_posix(): p.read_bytes()
                    for p in directory.rglob("*") if p.is_file()}

        game = package("game", original_files)
        previous = package("previous", {"Textures/sky.DDS": b"old profile texture", "interface/Old.txt": b"old file"})
        candidate = package("candidate", {
            "textures/SKY.dds": b"next profile texture",
            "meshes/New.nif": b"next file",
            "dragonBORN.ESM": b"imported master",
            "DRAGONBORN.BSA": b"imported archive",
        })
        view = root / "view"
        report = root / "committed.tsv"
        self.assertIn("deploy 0  matches 1", self.run_driver("deploy", game, view, report, "previous", previous))
        previous_view, previous_report = snapshot(view), report.read_bytes()

        # An interrupted swap left the last complete view in .old and an incomplete stage.
        old = view.with_name("view.old")
        building = view.with_name("view.building")
        view.rename(old)
        package("view.building", {"partial.txt": b"incomplete view"})

        # The candidate is valid. A directory at the report path makes its final rename fail.
        blocked_report = package("blocked.tsv", {"keep.txt": b"unrelated directory content"})
        failure = self.run_driver("deploy", game, view, blocked_report, "candidate", candidate)
        self.assertIn(int(failure.split()[1]), {errno.EISDIR, errno.ENOTDIR})
        self.assertIn("matches 0", failure)
        self.assertEqual(snapshot(view), previous_view)
        self.assertEqual(report.read_bytes(), previous_report)
        self.assertEqual(snapshot(blocked_report), {"keep.txt": b"unrelated directory content"})
        self.assertEqual(snapshot(game), original_files)
        self.assertFalse(building.exists())
        self.assertFalse(old.exists())
        self.assertEqual(list(root.glob("view.conflicts.*")), [])

        # The same candidate publishes with the original files intact on retry.
        self.assertIn("deploy 0  matches 1", self.run_driver("deploy", game, view, report, "candidate", candidate))
        self.assertEqual((view / "Data/Textures/Sky.dds").read_bytes(), b"next profile texture")
        self.assertEqual((view / "Data/meshes/New.nif").read_bytes(), b"next file")
        self.assertFalse((view / "Data/interface/Old.txt").exists())
        self.assertEqual((view / "Data/Dragonborn.esm").read_bytes(), original_files["Data/Dragonborn.esm"])
        self.assertEqual((view / "Data/Dragonborn.bsa").read_bytes(), original_files["Data/Dragonborn.bsa"])
        rows = report.read_text().splitlines()
        self.assertIn("Dragonborn.esm\t0\t-1", rows)
        self.assertIn("Dragonborn.bsa\t0\t-1", rows)
        self.assertEqual(snapshot(game), original_files)


    def test_deploy_rejects_a_view_published_before_its_report(self):
        root = self.dir / "interrupted-publish"
        game, before, after = (root / name for name in ("game", "before", "after"))
        data = game / "Data"
        data.mkdir(parents=True)
        before.mkdir()
        after.mkdir()
        (data / "Skyrim.esm").write_bytes(b"original master")
        (before / "Skyrim.esm").write_bytes(b"old package replacement")
        (before / "Prior.esp").write_bytes(b"prior profile MOD")
        (after / "Next.esp").write_bytes(b"next profile MOD")
        view, report = root / "view", root / "report.tsv"
        candidate, candidate_report = root / "candidate", root / "candidate.tsv"
        self.assertIn("deploy 0  matches 1", self.run_driver("deploy", game, view, report, "before", before))
        self.assertIn("deploy 0  matches 1", self.run_driver("deploy", game, candidate,
                                                           candidate_report, "after", after))
        previous_report = report.read_bytes()
        old = view.with_name("view.old")
        building = view.with_name("view.building")

        # Simulate a process interruption after publishing the view but before its report.
        view.rename(old)
        candidate.rename(view)
        self.assertEqual(self.run_driver("matches", view, report, "after"), "matches 0\n")
        self.assertEqual(self.run_driver("matches", view, root / "missing.tsv", "after"), "matches 0\n")

        # An unrelated failed retry must leave the previous complete generation in place.
        failed = self.run_driver("deploy", game, view, report, "other", root / "missing-package")
        self.assertIn(f"deploy {errno.ENOENT} ", failed)
        self.assertFalse(old.exists())
        self.assertFalse(building.exists())
        self.assertEqual(self.run_driver("matches", view, report, "before"), "matches 1\n")
        self.assertEqual(report.read_bytes(), previous_report)
        self.assertEqual((view / "Data/Prior.esp").read_bytes(), b"prior profile MOD")
        self.assertFalse((view / "Data/Next.esp").exists())

        self.assertIn("deploy 0  matches 1", self.run_driver("deploy", game, view, report, "after", after))
        self.assertEqual((view / "Data/Next.esp").read_bytes(), b"next profile MOD")
        self.assertEqual(report.read_bytes(), candidate_report.read_bytes())
        self.assertFalse((view / "Data/Prior.esp").exists())

        # An interruption after publishing the report should keep the coherent newer view.
        self.assertIn("deploy 0  matches 1", self.run_driver("deploy", game, old,
                                                           root / "old.tsv", "before", before))
        failed = self.run_driver("deploy", game, view, report, "newer", root / "missing-package")
        self.assertIn(f"deploy {errno.ENOENT} ", failed)
        self.assertFalse(old.exists())
        self.assertEqual(self.run_driver("matches", view, report, "after"), "matches 1\n")
        self.assertEqual((view / "Data/Next.esp").read_bytes(), b"next profile MOD")
        self.assertEqual(report.read_bytes(), candidate_report.read_bytes())
        self.assertEqual((data / "Skyrim.esm").read_bytes(), b"original master")


if __name__ == "__main__":
    unittest.main()
