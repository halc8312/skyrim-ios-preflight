"""Advisory scan of synthetic LE PEX files. No DLL or game inputs."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from bsa_fixture import write_bsa

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
VM = ROOT / "experiments/skse-plugin-vm"
sys.path.insert(0, str(VM))
from test_classic_pex import STRINGS, function, script


def call(target, name, **options):
    strings = list(STRINGS)
    strings[1] = target
    strings[3] = name
    return script(strings=strings, **options)


@unittest.skipUnless(os.name == "posix", "POSIX descriptor checks")
class ModPapyrusCalls(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("C compiler required")
        temp = tempfile.TemporaryDirectory(prefix="papyrus-calls-")
        cls.addClassCleanup(temp.cleanup)
        root = Path(temp.name)
        cls.binary = root / "calls"
        main = root / "main.c"
        main.write_text(r'''
#include "mod_papyrus_calls.h"
#include <assert.h>
#include <stdio.h>
#include <strings.h>
static bool model(const char *cls, const char *name, unsigned count) {
    return !strcasecmp(cls,"StorageUtil") && !strcasecmp(name,"TestMatch") && count == 2;
}
int main(int argc, char **argv) {
    if (argc == 1) {
        SkyrimPapyrusCall call = {.script = "StorageUtil", .modeled = true};
        SkyrimPapyrusLaunch launch = {.captured = true, .common = PAPYRUS_SWITCH_OFF,
            .storage = PAPYRUS_STORAGE_LANGUAGE, .util = PAPYRUS_UTIL_SCRIPT};
        assert(skyrim_papyrus_call_status(&call, true, true, false, &launch) == PAPYRUS_OTHER_PROFILE);
        assert(skyrim_papyrus_call_status(&call, true, false, true, &launch) == PAPYRUS_SWITCH_OFF);
        launch.common = PAPYRUS_NO_JSON_SCRIPT;
        assert(skyrim_papyrus_call_status(&call, true, false, true, &launch) == PAPYRUS_NO_JSON_SCRIPT);
        launch.common = PAPYRUS_UNEXPLAINED;
        assert(skyrim_papyrus_call_status(&call, true, false, true, &launch) == PAPYRUS_UNEXPLAINED);
        launch.settings_ready = true;
        assert(skyrim_papyrus_call_status(&call, true, false, true, &launch) == PAPYRUS_STORAGE_LANGUAGE);
        launch.storage = PAPYRUS_STORAGE_SAVE;
        assert(skyrim_papyrus_call_status(&call, true, false, true, &launch) == PAPYRUS_STORAGE_SAVE);
        launch.storage = PAPYRUS_STORAGE_SCRIPT;
        assert(skyrim_papyrus_call_status(&call, true, false, true, &launch) == PAPYRUS_STORAGE_SCRIPT);
        assert(skyrim_papyrus_call_status(&call, true, true, true, &launch) == PAPYRUS_REQUESTED);
        call.script = "PapyrusUtil";
        assert(skyrim_papyrus_call_status(&call, true, false, true, &launch) == PAPYRUS_UTIL_SCRIPT);
        call.script = "JsonUtil";
        assert(skyrim_papyrus_call_status(&call, true, false, true, &launch) == PAPYRUS_UNEXPLAINED);
        launch.captured = false;
        assert(skyrim_papyrus_call_status(&call, true, false, false, &launch) == PAPYRUS_UNEXPLAINED);
        call.modeled = false;
        assert(skyrim_papyrus_call_status(&call, true, false, false, &launch) == PAPYRUS_ARGUMENT_COUNT);
        call.native = true;
        assert(skyrim_papyrus_call_status(&call, false, false, false, &launch) == PAPYRUS_UNSUPPORTED_NATIVE);
        call.native = false;
        assert(skyrim_papyrus_call_status(&call, false, false, false, &launch) == PAPYRUS_UNRESOLVED);
        return 0;
    }
    if (argc != 2) return 1;
    SkyrimPapyrusCalls report;
    skyrim_papyrus_calls(argv[1], model, &report);
    printf("%u %u %d\n", report.checked, report.skipped, report.incomplete);
    if (report.archived) printf("archived %u\n", report.archived);
    for (unsigned i = 0; i < report.count; ++i) {
        const SkyrimPapyrusCall *row = &report.calls[i];
        printf("%s.%s %u %d %d\n", row->script, row->name, row->arity, row->modeled, row->native);
    }
    return 0;
}
''', encoding="ascii")
        flags = ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O2", "-I", PORT, "-I", VM]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags.extend(["-fsanitize=address,undefined", "-fno-sanitize-recover=all"])
            if sys.platform.startswith("linux"):
                flags.extend(["-fno-pie", "-no-pie"])
        subprocess.run([cc, *flags, main, PORT / "mod_papyrus_calls.c", VM / "classic_pex.c",
                        VM / "probe_asset_file.c", PORT / "bsa_classic.c", "-lz", "-o", cls.binary], check=True, timeout=60)

    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="loose-scripts-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.scripts = self.root / "sCrIpTs"
        self.scripts.mkdir()

    def scan(self, root=None):
        result = subprocess.run([self.binary, root or self.root], capture_output=True, text=True, check=True, timeout=10)
        counts, *rows = result.stdout.lower().splitlines()
        return counts, sorted(rows)

    def test_report_uses_only_the_runtime_profile_and_verified_startup_reasons(self):
        subprocess.run([self.binary], check=True, timeout=8)

    def test_directory_access_rejects_a_link_at_either_level(self):
        parent = self.root / "package"
        data = parent / "Data"
        scripts = data / "Scripts"
        scripts.mkdir(parents=True)
        (scripts / "test.pex").write_bytes(call("StorageUtil", "TestMatch"))
        self.assertEqual(self.scan(data), ("1 0 0", ["storageutil.testmatch 2 1 0"]))
        alias = self.root / "alias"
        alias.symlink_to(parent, target_is_directory=True)
        self.assertEqual(self.scan(alias / "Data"), ("0 0 1", []))
        alias.unlink()
        alias.symlink_to(data, target_is_directory=True)
        self.assertEqual(self.scan(alias), ("0 0 1", []))

    def test_new_classes_distinguish_native_from_unresolved_calls_across_sources(self):
        (self.scripts / "ActorUtil.pex").write_bytes(call("ActorUtil", "AddPackageOverride"))
        write_bsa(self.root / "Utils.bsa", {
            "Scripts/MiscUtil.pex": call("MiscUtil", "PrintConsole"),
            "Scripts/Consumer.pex": call("ObjectUtil", "GetPosition"),
        })
        self.assertEqual(self.scan(), ("3 0 0", ["actorutil.addpackageoverride 2 0 1", "archived 2",
                                                  "miscutil.printconsole 2 0 1", "objectutil.getposition 2 0 0"]))

    def test_missing_provider_or_wrapper_never_implies_native_failure(self):
        (self.scripts / "a.PEX").write_bytes(call("StorageUtil", "TestMatch"))
        (self.scripts / "dup.pex").write_bytes(call("STORAGEUTIL", "TESTMATCH"))
        (self.scripts / "b.pex").write_bytes(call("JsonUtil", "Missing"))
        (self.scripts / "c.pex").write_bytes(call("PapyrusUtil", "Wrapper"))
        (self.scripts / "d.pex").write_bytes(call("Other", "Ignore"))
        rows = ["jsonutil.missing 2 0 0", "papyrusutil.wrapper 2 0 0", "storageutil.testmatch 2 1 0"]
        self.assertEqual(self.scan(), ("5 0 0", rows))
        (self.scripts / "JsonUtil.pex").write_bytes(call("JsonUtil", "Missing"))
        (self.scripts / "PapyrusUtil.pex").write_bytes(
            call("PapyrusUtil", "Wrapper", function_body=function(3, 8, ((5, 4), (7, 6)), flags=1)))
        rows[0] = "jsonutil.missing 2 0 1"
        self.assertEqual(self.scan(), ("7 0 0", rows))

    def test_corrupt_linked_nested_or_wrong_arity(self):
        (self.root / "Outside.pex").write_bytes(call("JsonUtil", "Outside"))
        (self.scripts / "link.pex").symlink_to(self.root / "Outside.pex")
        (self.scripts / "bad.pex").write_bytes(call("JsonUtil", "Bad")[:-1])
        (self.scripts / "StorageUtil.pex").write_bytes(call("StorageUtil", "Unknown", declaration_args=()))
        sub = self.scripts / "Sub"
        sub.mkdir()
        (sub / "File.pex").write_bytes(call("JsonUtil", "Nested"))
        self.assertEqual(self.scan(), ("1 2 1", ["storageutil.unknown 2 0 0"]))
        self.scripts.rename(self.root / "Other")
        self.assertEqual(self.scan(), ("0 0 0", []))
        self.scripts.symlink_to(self.root / "Other")
        self.assertEqual(self.scan(), ("0 0 1", []))

    def test_archive_only_and_overridden_scripts(self):
        self.scripts.rmdir()
        write_bsa(self.root / "Mod.BSA", {
            "Scripts/JsonUtil.pex": call("JsonUtil", "Unknown"),
            "Scripts/b.pex": call("StorageUtil", "TestMatch"),
            "Scripts/sub/Nested.pex": call("PapyrusUtil", "Ignore"),
        }, compress=True, embed_names=True)
        rows = ["archived 2", "jsonutil.unknown 2 0 1", "storageutil.testmatch 2 1 0"]
        self.assertEqual(self.scan(), ("2 0 0", rows))
        self.scripts.mkdir()
        (self.scripts / "JsonUtil.pex").write_bytes(
            call("JsonUtil", "Unknown", function_body=function(3, 8, ((5, 4), (7, 6)), flags=1)))
        rows[1] = "jsonutil.unknown 2 0 0"
        self.assertEqual(self.scan(), ("3 0 0", rows))

    def test_unsafe_ambiguous_and_oversized_archives(self):
        archive = self.root / "Mod.bsa"
        valid = call("JsonUtil", "Unknown")
        write_bsa(self.root / "Other.bin", {"Scripts/File.pex": valid})
        archive.symlink_to(self.root / "Other.bin")
        self.assertEqual(self.scan(), ("0 0 1", []))
        archive.unlink()
        os.link(self.root / "Other.bin", archive)
        self.assertEqual(self.scan(), ("0 0 1", []))
        archive.unlink()
        write_bsa(archive, {"Scripts/File.pex": valid, "scripts/file.PEX": valid})
        self.assertEqual(self.scan(), ("0 0 1", []))
        write_bsa(archive, {"Scripts/File.pex": b"x" * ((8 << 20) + 1)}, compress=True)
        self.assertEqual(self.scan(), ("0 1 1", []))
        # Valid empty archive members with directory records whose expanded
        # paths exceed the conservative metadata allowance.
        write_bsa(archive, {f"Textures/{i}.dds": b"" for i in range(30000)})
        self.assertEqual(self.scan(), ("0 0 1", []))

    def test_limit_is_explicit(self):
        for i in range(257):
            (self.scripts / f"Call{i}.pex").write_bytes(call("StorageUtil", f"Function{i}"))
        counts, rows = self.scan()
        self.assertEqual(counts, "256 0 1")
        self.assertEqual(len(rows), 128)
