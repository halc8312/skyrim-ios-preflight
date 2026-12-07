"""Compile the actual staged Classic registration path with an authored registry."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
VM = ROOT / "experiments/skse-plugin-vm"
sys.path.insert(0, str(PORT))
sys.path.insert(0, str(VM))
import prepare_classic_skse as classic
from test_skse_plugin_vm import coff_tools, compile_interpreter
from test_probe_local_file import (check_owned_json_sequence, check_owned_settings_sequence, compile_local_probe,
                                   owned_register_integer_method, prepare_owned_json_inputs)

PROBE_DEFINE = "-DSKYRIM_IOS_CLASSIC_INT0_PROBE=1"
RT = r"""
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef struct { uint32_t r[8]; } CPU;
typedef void (*ShimFn)(CPU *);
uint32_t *fixture_word(uint32_t address);
void *fixture_span(uint32_t address);
/* Match the guest address ceiling of the pinned runtime; actual accesses use fixture_word. */
#define GUEST_VA_END UINT32_C(0xe0000000)
#define M32(address) (*fixture_word(address))
#define GPTR(address) (fixture_span(address))
#define GSTR(address) ((const char *)fixture_span(address))
#define ARG(n) M32(c->r[4] + 4 + 4 * (n))
#define RET(value, nargs) do { c->r[0] = (uint32_t)(value); c->r[4] += 4 + 4 * (nargs); return; } while (0)
#define LOG(...) ((void)0)
#define rt_fatal(...) abort()
CPU *rt_current_cpu(void);
uint32_t gmalloc(uint32_t bytes);
void gfree(uint32_t address);
uint32_t gstrdup(const char *text);
uint32_t rt_thunk(ShimFn function, const char *name);
uint32_t rt_invoke(CPU *c, uint32_t address, int argc, const uint32_t *args);
"""
SKSE_RUNTIME = r"""
#pragma once
#include "skse_compat.h"
int skse_system_run(CPU *, const SkseNative *, uint32_t, const uint32_t *, uint32_t, uint32_t);
"""


class ClassicInt0StagingTests(unittest.TestCase):
    def setUp(self):
        self.vendor = Path(os.environ.get("SKYRIM_SKYDREAM_SOURCE", ROOT / "vendor/skydream"))
        scratch = tempfile.TemporaryDirectory(prefix="classic-int0-")
        self.addCleanup(scratch.cleanup)
        self.stage = Path(scratch.name) / "runtime"
        self.stage.mkdir()
        self.files = (*classic.PINNED, "skse_translation.c", classic.PRESENT_FILE, classic.INPUT_FILE)
        for name in self.files:
            shutil.copyfile(self.vendor / "runtime" / name, self.stage / name)
        (self.stage / "rt.h").write_text(RT, encoding="utf-8")
        (self.stage / "skse_runtime.h").write_text(SKSE_RUNTIME, encoding="utf-8")

    def scenario_flags(self):
        return ["-DGAME_SKYRIM", "-DSKYDREAM_SKSE", "-DSKYDREAM_SKYUI", "-I", str(self.stage), "-I", str(PORT)]

    @staticmethod
    def sanitizer_flags():
        if os.environ.get("SKYRIM_TEST_SANITIZERS") != "1":
            return []
        flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
        if sys.platform.startswith("linux"):
            flags += ["-fno-pie", "-no-pie"]
        return flags

    def run_fixture(self, binary, *args, extra_events=()):
        env = {**os.environ, "LB_SKSE_SELFTEST": "0"}
        result = subprocess.run([binary, *args], capture_output=True, text=True, timeout=10, env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr.splitlines(), ["IOS_CLASSIC_VM registered=1 primitive_passed=0",
                                                      "IOS_CLASSIC_RELEASE value=48", *extra_events])

    @unittest.skipUnless(os.name == "posix", "needs a POSIX C compiler for the staged engine fixture")
    def test_generic_dlls_share_gameplay_dispatch(self):
        from test_classic_pex import function, raw_string, words

        def declaration(script, result, *args):
            strings = ("", script, "Apply", result, *args, *(f"arg{i}" for i in range(len(args))))
            params = [(4 + len(args) + i, 4 + i) for i in range(len(args))]
            body = words(0, 0) + bytes(4) + words(0, 0, 0, 1, 0, 1) + function(2, 3, params)
            return (bytes.fromhex("fa57c0de03020001") + bytes(8) + raw_string(script + ".psc") +
                    words(0, 0, len(strings)) + b"".join(map(raw_string, strings)) +
                    bytes(1) + words(0, 1, 1) + (len(body) + 4).to_bytes(4, "big") + body)

        host_cc = shutil.which(os.environ.get("CC", "cc"))
        if not host_cc:
            self.skipTest("C compiler required")
        coff_cc, linker, code_path = coff_tools()
        root = self.stage.parent
        native = ROOT / "tests/native"
        # lld's librarian makes the import table without an SDK or a separate dlltool.
        definition, library = root / "kernel32.def", root / "kernel32.lib"
        definition.write_text("LIBRARY KERNEL32.dll\nEXPORTS\n  Sleep\n  GetModuleHandleA\n  GetProcAddress\n", encoding="ascii")
        subprocess.run([linker, "/lib", "/machine:x86", f"/def:{code_path(definition)}",
                        f"/out:{code_path(library)}"], check=True, timeout=60)
        for name, defines in [("first", ["-DFIXTURE_COUNTER"]), ("second", []),
                              ("load", ["-DFIXTURE_COUNTER", "-DFIXTURE_SLEEP_LOAD"]),
                              ("third", ["-DFIXTURE_ECHO"]), ("fourth", ["-DFIXTURE_INVERT"]),
                              ("accumulate", ["-DFIXTURE_VOID"])]:
            obj, dll = root / f"{name}.obj", root / f"{name}.dll"
            subprocess.run([coff_cc, "--target=i686-pc-windows-msvc", "-ffreestanding",
                            "-fno-stack-protector", "-Wall", "-Wextra", "-Werror", "-O2", *defines,
                            "-c", code_path(native / "classic_scalar_dll.c"), "-o", code_path(obj)],
                           check=True, timeout=60)
            # Resolve the decorated stdcall reference to the undecorated Win32 import.
            imports = []
            if name in ("first", "load"):
                for symbol, arity in (("Sleep", 4), ("GetModuleHandleA", 4), ("GetProcAddress", 8)):
                    imports.append(f"/alternatename:__imp__{symbol}@{arity}=__imp__{symbol}")
                imports.append(code_path(library))
            subprocess.run([linker, "/dll", "/nodefaultlib", "/machine:x86", "/noentry",
                            f"/out:{code_path(dll)}", code_path(obj), *imports], check=True, timeout=60)
        counter = (root / "first.dll").read_bytes()
        self.assertGreaterEqual(counter.count(b"Sleep\0"), 1)
        (root / "unknown.dll").write_bytes(counter.replace(b"Sleep\0", b"NoApi\0"))
        (root / "Counter.pex").write_bytes(declaration("Counter", "Int", "Int"))
        (root / "Mirror.pex").write_bytes(declaration("Mirror", "Float", "Float", "Bool"))
        (root / "Echo.pex").write_bytes(declaration("Echo", "String", "String"))
        (root / "Invert.pex").write_bytes(declaration("Invert", "Bool", "Bool"))
        (root / "Accumulate.pex").write_bytes(declaration("Accumulate", "None", "Int"))
        (root / "wrong-result.pex").write_bytes(declaration("Accumulate", "Int", "Int"))
        (root / "wrong-type.pex").write_bytes(declaration("Counter", "Int", "Float"))
        archive = os.environ.get("SKYRIM_TEST_OWNED_PAPYRUS_ZIP")
        if archive:
            with zipfile.ZipFile(archive) as mod:
                (root / "StorageUtil.dll").write_bytes(mod.read("SKSE/Plugins/StorageUtil.dll"))
        classic.prepare(self.vendor, self.stage)
        (self.stage / "x86.h").write_text('#include "rt.h"\nextern uint8_t *MEM;\n', encoding="utf-8")
        binary = root / "dll-gameplay"
        compile_interpreter(host_cc, binary, native / "test_classic_dll.c",
                            [*self.scenario_flags(), *self.sanitizer_flags(), PROBE_DEFINE,
                             "-pthread", "-DSKYRIM_CLASSIC_RESIDENT_BACKEND=1", "-I", str(VM),
                             VM / "classic_pex.c", VM / "classic_scalar.c", VM / "test_classic_resident.c",
                             PORT / "classic_vm_epoch.c", PORT / "classic_dll.c"])
        for args in ([], ["dll-only"], ["void-bad-payload"], ["void-failed-run"]):
            subprocess.run([binary, *args], check=True, cwd=root, timeout=20,
                           env={**os.environ, "LB_SKSE_SELFTEST": "0", "LB_SKSE_SKYUI_PROBE": "0"})

    def test_stage_preserves_vendor_and_upgrades_the_release_logging_overlay(self):
        name = "skse_compat.c"
        originals = [(self.vendor / "runtime" / file).read_bytes() for file in self.files]
        target = self.stage / name
        vendor_text = target.read_text(encoding="utf-8")
        ini = classic.adapt_ini(name, vendor_text)
        queries = classic.adapt_mod_queries(name, ini)
        release = classic.adapt_skyui_release_log(classic.adapt_skyui_selftest(queries))
        int0 = classic.adapt_int0_probe(release)
        values = classic.adapt_values_probe(int0)
        previous = classic.adapt_vm_epoch(values)
        self.assertEqual(classic.prepare(self.vendor, self.stage), len(self.files))
        source = target.read_text(encoding="utf-8")
        self.assertIn("if (pc_guest_classic_dll_only) count = 0;", source)
        self.assertLess(source.index("gfree(name);gfree(cls);"), source.index("int0_publish(c, registry, has);"))
        self.assertIn('fprintf(stderr, "IOS_CLASSIC_RELEASE value=%u', source)
        self.assertIn('fprintf(stderr, "IOS_CLASSIC_VM registered=%u', source)
        self.assertEqual(classic.prepare(self.vendor, self.stage), 0)
        # Stage the actual pre-DLL and pre-probe overlays, including the variants
        # that already carried VM epoch notification. Later ECE changes are absent.
        stages = {"release": release, "int0": int0, "values": values,
                  "release_epoch": classic.adapt_vm_epoch(release), "int0_epoch": classic.adapt_vm_epoch(int0),
                  "values_epoch": previous, "dll": classic.adapt_dll_only(previous)}
        for stage, old_stage in stages.items():
            with self.subTest(previous_stage=stage):
                target.write_text(old_stage, encoding="utf-8")
                self.assertEqual(classic.prepare(self.vendor, self.stage), 1)
                self.assertEqual(target.read_text(encoding="utf-8"), source)
        self.assertEqual([(self.vendor / "runtime" / name).read_bytes() for name in self.files], originals)

    @unittest.skipUnless(os.name == "posix", "needs a POSIX C compiler and local Classic headers")
    def test_staged_engine_registration_ownership_and_rollback(self):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            self.skipTest("C compiler required")
        classic.prepare(self.vendor, self.stage)
        fixture = ROOT / "tests/native/test_classic_papyrus_int0.c"
        flags = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", *self.scenario_flags()]
        ordinary = subprocess.run([*flags, "-E", "-P", fixture], check=True, capture_output=True,
                                  text=True, timeout=30).stdout
        self.assertNotIn("skse_classic_int0_request", ordinary)
        self.assertNotIn("int0_publish", ordinary)
        self.assertNotIn("Classic.Int0Probe.Run", ordinary)
        self.assertNotIn("Classic.ValueProbe.Run", ordinary)
        flags += self.sanitizer_flags()
        for defines, modes in (([], ("default",)),
                               ([PROBE_DEFINE], ("default", "success", "names", "table", "object", "values",
                                                 "values-rollback", "values-string", "values-form",
                                                 "values-form-unavailable", "values-none",
                                                 "values-reference-unavailable", "values-providers",
                                                 "values-providers-rollback"))):
            binary = self.stage.parent / ("int0-enabled" if defines else "int0-default")
            subprocess.run([*flags, *defines, fixture, "-o", binary], check=True, timeout=60)
            for mode in modes:
                with self.subTest(mode=mode, probe=bool(defines)):
                    self.run_fixture(binary, mode)

    @unittest.skipUnless(os.name == "posix", "needs a POSIX C compiler for the staged engine fixture")
    def test_staged_engine_runs_interpreted_papyrus_native_and_rejects_wrong_type(self):
        host_cc = shutil.which(os.environ.get("CC", "cc"))
        if not host_cc:
            self.skipTest("C compiler required")
        coff_cc, linker, code_path = coff_tools()
        classic.prepare(self.vendor, self.stage)
        fixture = ROOT / "tests/native/test_classic_papyrus_int0.c"
        root = self.stage.parent
        binary = root / "int0-interpreted"
        compile_interpreter(host_cc, binary, fixture,
                            [*self.scenario_flags(), *self.sanitizer_flags(), PROBE_DEFINE,
                             "-DCLASSIC_INT0_TEST_INTERPRETER", "-I", str(VM)])
        source = VM / "test_papyrus_native_dll.c"
        for optimization in ("-O0", "-O2"):
            for bad_type in (False, True):
                with self.subTest(optimization=optimization, bad_type=bad_type):
                    stem = optimization[1:] + ("-bad" if bad_type else "")
                    obj, dll = root / f"{stem}.obj", root / f"{stem}.dll"
                    defines = ["-DPAPYRUS_NATIVE_FIXTURE_BAD_RESULT=1"] if bad_type else []
                    subprocess.run([coff_cc, "--target=i686-pc-windows-msvc", "-std=c11", "-ffreestanding",
                                    "-fno-stack-protector", "-Wall", "-Wextra", "-Werror", optimization, *defines,
                                    "-c", code_path(source), "-o", code_path(obj)], check=True, timeout=60)
                    subprocess.run([linker, "/dll", "/nodefaultlib", "/machine:x86", "/noentry", "/base:0x10000000",
                                    f"/out:{code_path(dll)}", code_path(obj)], check=True, timeout=60)
                    self.run_fixture(binary, "interpreter-bad" if bad_type else "interpreter", dll)


    @unittest.skipUnless(os.name == "posix", "needs a POSIX C compiler for the staged engine fixture")
    def test_staged_papyrusutil_scalars_require_exact_script_and_run_owned_wrappers(self):
        archive = os.environ.get("SKYRIM_TEST_OWNED_PAPYRUS_ZIP")
        executable = os.environ.get("SKYRIM_TEST_OWNED_LE_EXE")
        host_cc = shutil.which(os.environ.get("CC", "cc"))
        if not archive or not executable or not host_cc:
            self.skipTest("Local LE executable, PapyrusUtil 3.3 ZIP and C compiler required")
        classic.prepare(self.vendor, self.stage)
        (self.stage / "x86.h").write_text('#include "rt.h"\nextern uint8_t *MEM;\n', encoding="utf-8")
        root = self.stage.parent
        dll, words, scripts = prepare_owned_json_inputs(archive, executable, root)
        game, store = root / "game", root / "store"
        game.mkdir()
        store.mkdir(mode=0o700)
        fixture = ROOT / "tests/native/test_classic_papyrus_int0.c"
        binary = root / "owned-util"
        compile_local_probe(host_cc, binary, settings_backend=True,
                            extra_flags=(*self.scenario_flags(), PROBE_DEFINE, "-DSKYRIM_TEST_CLASSIC_VALUES_ENGINE",
                                         "-DSKYRIM_TEST_PAPYRUSUTIL_SCALARS", "-DFIXTURE_ORIGIN=0x10000",
                                         "-I", str(fixture.parent)),
                            extra_sources=(fixture, PORT / "classic_vm_epoch.c", PORT / "classic_papyrusutil.c",
                                           PORT / "mod_plugins.c"))
        for phase in ("seed", "edit", "reload"):
            self.run_fixture(binary, dll, scripts / "JsonUtil.pex", words, game, store, "json-lists", phase, "unused")
            private_file, = store.rglob("storageutildata/sample/inserts.json")
            if phase == "seed":
                private_file.write_bytes(b'{"intList":{"shared":[11,22]},"floatList":{"shared":[1.5,2.5]},'
                                         b'"stringList":{"shared":["A","B"]}}')
            else:
                saved = json.loads(private_file.read_bytes())
                self.assertEqual(saved["intList"]["shared"], [11, 77, 22])
                self.assertEqual(saved["floatList"]["shared"], [1.5, -2.5, 2.5])
                self.assertEqual(saved["stringList"]["shared"], ["A", "Enchanted Silver Ring", "B"])
        for phase in ("float-write", "float-reload", "float-verify"):
            self.run_fixture(binary, dll, scripts / "JsonUtil.pex", words, game, store, "json-lists", phase, "unused")
            saved, = store.rglob("storageutildata/sample/floatmembers.json")
            expected = [0, 0, -3.5] if phase == "float-write" else [0, 0]
            numbers = json.loads(saved.read_bytes())["floatList"]["numbers"]
            self.assertEqual(numbers, expected)
            self.assertTrue(all(type(value) is int for value in numbers[:2]))
        self.run_fixture(binary, dll, scripts / "JsonUtil.pex", words, game, store, "json-lists", "float-mixed-write", "unused")
        mixed = saved.with_name("mixednumbers.json")
        original = mixed.read_bytes()
        values = json.loads(original)["floatList"]["numbers"]
        self.assertEqual(values, [-17, 42, -3.5, 0, 4095])
        self.assertEqual([type(value) for value in values], [int, int, float, int, int])
        self.run_fixture(binary, dll, scripts / "JsonUtil.pex", words, game, store, "json-lists", "float-mixed-reload", "unused")
        self.assertEqual(mixed.read_bytes(), original)
        decimal = saved.with_name("decimalzero.json")
        decimal.touch(mode=0o600)
        decimal.write_bytes(b'{"floatList":{"numbers":[0.0,-0.0]}}')
        self.run_fixture(binary, dll, scripts / "JsonUtil.pex", words, game, store, "json-lists", "float-decimal", "unused")
        for mode in ("disabled", "enable", scripts / "StorageUtil.pex"):
            self.run_fixture(binary, dll, scripts / "JsonUtil.pex", words, game, store, "util",
                             scripts / "PapyrusUtil.pex", mode)
        for mode in ("global-only", "global-util", "global-combo"):
            with self.subTest(mode=mode):
                phases = (1, 3, 2) if mode == "global-combo" else ()
                self.run_fixture(binary, dll, scripts / "JsonUtil.pex", words, game, store, mode,
                                 scripts / "PapyrusUtil.pex", scripts / "StorageUtil.pex",
                                 extra_events=[f"IOS_CLASSIC_LANTERN schema=1 phase={p} accepted=1" for p in phases])

    @unittest.skipUnless(os.name == "posix", "needs a POSIX C compiler for the staged engine fixture")
    def test_staged_engine_returns_the_verified_owned_papyrus_version(self):
        archive = os.environ.get("SKYRIM_TEST_OWNED_PAPYRUS_ZIP")
        if not archive:
            self.skipTest("Optional locally owned PapyrusUtil 3.3 ZIP required")
        host_cc = shutil.which(os.environ.get("CC", "cc"))
        if not host_cc:
            self.skipTest("C compiler required")
        with zipfile.ZipFile(archive) as mod:
            members = [entry for entry in mod.infolist() if entry.filename == "SKSE/Plugins/StorageUtil.dll"]
            self.assertEqual(len(members), 1)
            self.assertGreater(members[0].file_size, 0)
            self.assertLessEqual(members[0].file_size, 64 * 1024 * 1024)
            _, leaf, wrapper = owned_register_integer_method(mod.read(members[0]), 0x10046460)
        descriptor = self.stage.parent / "owned-int.bin"
        descriptor.write_bytes(b"".join(offset.to_bytes(4, "little") + code for offset, code in (leaf, wrapper)))
        classic.prepare(self.vendor, self.stage)
        fixture = ROOT / "tests/native/test_classic_papyrus_int0.c"
        binary = self.stage.parent / "int0-observed"
        compile_interpreter(host_cc, binary, fixture,
                            [*self.scenario_flags(), *self.sanitizer_flags(), PROBE_DEFINE,
                             "-DCLASSIC_INT0_TEST_INTERPRETER", "-I", str(VM)])
        self.run_fixture(binary, "owned-wrapper", descriptor)


    @unittest.skipUnless(os.name == "posix", "needs a POSIX C compiler for the staged engine fixture")
    def test_staged_game_values_reach_owned_dll_and_private_profile(self):
        archive = os.environ.get("SKYRIM_TEST_OWNED_PAPYRUS_ZIP")
        executable = os.environ.get("SKYRIM_TEST_OWNED_LE_EXE")
        if not archive or not executable:
            self.skipTest("Optional locally owned LE executable and PapyrusUtil 3.3 ZIP required")
        host_cc = shutil.which(os.environ.get("CC", "cc"))
        if not host_cc:
            self.skipTest("C compiler required")
        classic.prepare(self.vendor, self.stage)
        fixture = ROOT / "tests/native/test_classic_papyrus_int0.c"
        root = self.stage.parent
        binary = root / "owned-classic-values"
        dll, words, scripts = prepare_owned_json_inputs(archive, executable, root)
        compile_local_probe(host_cc, binary, json_trial=True,
                            extra_flags=(*self.scenario_flags(), PROBE_DEFINE, "-DSKYRIM_TEST_CLASSIC_VALUES_ENGINE",
                                         "-I", str(fixture.parent)), extra_sources=(fixture,))
        check_owned_json_sequence(self, binary, dll, words, root, scripts)

    @unittest.skipUnless(os.name == "posix", "needs a POSIX C compiler for the staged engine fixture")
    def test_staged_save_refusal_discards_the_settings_backend_transaction(self):
        archive = os.environ.get("SKYRIM_TEST_OWNED_PAPYRUS_ZIP")
        executable = os.environ.get("SKYRIM_TEST_OWNED_LE_EXE")
        if not archive or not executable:
            self.skipTest("Optional locally owned LE executable and PapyrusUtil 3.3 ZIP required")
        host_cc = shutil.which(os.environ.get("CC", "cc"))
        if not host_cc:
            self.skipTest("C compiler required")
        classic.prepare(self.vendor, self.stage)
        fixture = ROOT / "tests/native/test_classic_papyrus_int0.c"
        root = self.stage.parent
        binary = root / "owned-settings-values"
        dll, words, scripts = prepare_owned_json_inputs(archive, executable, root)
        compile_local_probe(host_cc, binary, settings_backend=True,
                            extra_flags=(*self.scenario_flags(), PROBE_DEFINE, "-DSKYRIM_TEST_CLASSIC_VALUES_ENGINE",
                                         "-I", str(fixture.parent)), extra_sources=(fixture,))
        check_owned_settings_sequence(self, binary, dll, words, root, scripts, executable)


if __name__ == "__main__":
    unittest.main()
