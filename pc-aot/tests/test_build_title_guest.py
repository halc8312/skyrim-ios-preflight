"""Portable guest tool selection and fail-closed build orchestration.

Fixtures contain no game code. Apple commands are mocked here; a macOS run
with the real SDK remains necessary before claiming native guest validation.
"""
import contextlib
from concurrent.futures import ThreadPoolExecutor
import errno
import importlib.util
import io
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest import mock


ROOT=Path(__file__).resolve().parents[1]
SPEC=importlib.util.spec_from_file_location("title_guest_builder",ROOT/"scripts/build_title_guest.py")
builder=importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(builder)

X87_SPEC = importlib.util.spec_from_file_location("x87_top_trial", ROOT / "scripts/x87_top_trial.py")
x87 = importlib.util.module_from_spec(X87_SPEC)
X87_SPEC.loader.exec_module(x87)


class X87OutputTests(unittest.TestCase):
    def test_retries_after_disk_fills_during_write(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "unit.c"
            stream = tempfile.NamedTemporaryFile(dir=folder, delete=False)
            write = stream.write

            def partial_write(data):
                write(data[:3])
                raise OSError(errno.ENOSPC, "test disk full")

            with mock.patch.object(x87, "NamedTemporaryFile", return_value=stream), \
                 mock.patch.object(stream, "write", side_effect=partial_write):
                with self.assertRaises(OSError) as failure:
                    x87.write_trial_file(path, b"complete")
            self.assertEqual(failure.exception.errno, errno.ENOSPC)
            self.assertEqual(list(path.parent.iterdir()), [])
            x87.write_trial_file(path, b"complete")
            self.assertEqual(path.read_bytes(), b"complete")

    def test_concurrent_writers_preserve_first_complete_file(self):
        for data in (b"first", b"different"):
            with tempfile.TemporaryDirectory() as folder:
                path = Path(folder) / "unit.c"
                ready = threading.Barrier(2)
                link = os.link

                def race(source, destination):
                    ready.wait(timeout=10)
                    link(source, destination)

                def write(payload):
                    try:
                        x87.write_trial_file(path, payload)
                    except ValueError:
                        return False
                    return True

                with mock.patch.object(x87.os, "link", race), ThreadPoolExecutor(2) as pool:
                    results = list(pool.map(write, (b"first", data)))
                self.assertEqual(sum(results), 2 if data == b"first" else 1)
                self.assertEqual(path.read_bytes(), b"first" if results[0] else data)
                self.assertEqual(list(path.parent.iterdir()), [path])


class ToolchainTests(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root=Path(self.temp.name).resolve()
        self.llvm=self.root/"LLVM bin"
        self.llvm.mkdir()
        for name in ("clang.exe","llvm-nm.exe","ld64.lld.exe","clang","nm"):
            (self.llvm/name).write_bytes(b"synthetic tool")
        self.resource=self.root/"resource"
        (self.resource/"include").mkdir(parents=True)
        (self.resource/"include/stddef.h").write_text("/* synthetic */")
        self.headers=self.root/"public headers"
        for name in builder.REQUIRED_DARWIN_HEADERS:
            p=self.headers/name
            p.parent.mkdir(parents=True,exist_ok=True)
            p.write_text("/* synthetic */")

    def windows_output(self,args):
        return str(self.resource) if "-print-resource-dir" in args else "LLD synthetic 1"

    def test_windows_explicit_paths_and_changed_header_invalidate_identity(self):
        with mock.patch.object(builder.sys,"platform","win32"),mock.patch.object(builder,"output",side_effect=self.windows_output):
            first=builder.toolchain(self.llvm,self.headers)
            self.assertFalse(first["official_apple_sdk_used"])
            self.assertEqual(first["nm_flags"],["--format=posix"])
            self.assertIn("-nostdlibinc",first["compile_flags"])
            self.assertEqual(first["compile_flags"][-1],str(self.headers))
            (self.headers/"math.h").write_text("/* different synthetic header */")
            second=builder.toolchain(self.llvm,self.headers)
            self.assertNotEqual(first["identity"],second["identity"])

    def test_windows_missing_public_headers_fails_with_actionable_message(self):
        with mock.patch.object(builder.sys,"platform","win32"),mock.patch.dict(builder.os.environ,{},clear=True):
            with self.assertRaisesRegex(ValueError,"--darwin-headers"):
                builder.toolchain(self.llvm)
            with self.assertRaisesRegex(ValueError,"complete public"):
                builder.toolchain(self.llvm,self.root/"absent")

    def test_macos_resolves_official_iphoneos_sdk_and_nm(self):
        sdk=self.root/"iPhoneOS.sdk"
        sdk.mkdir()
        calls=[]
        def answer(args):
            calls.append(args)
            if args[-1]=="--show-sdk-path": return str(sdk)
            if args[-1]=="--show-sdk-version": return "26.5"
            if args[-1]=="--show-sdk-build-version": return "23Fsynthetic"
            if args[-2:]==["--find","clang"]: return str(self.llvm/"clang")
            if args[-2:]==["--find","nm"]: return str(self.llvm/"nm")
            self.fail(str(args))
        with mock.patch.object(builder.sys,"platform","darwin"),mock.patch.object(builder.shutil,"which",return_value="xcrun"),mock.patch.object(builder,"output",side_effect=answer):
            tool=builder.toolchain()
        self.assertTrue(tool["official_apple_sdk_used"])
        self.assertEqual(tool["nm_flags"],["-P"])
        self.assertIn("-isysroot",tool["compile_flags"])
        self.assertNotIn("-nostdlibinc",tool["compile_flags"])
        self.assertEqual(tool["identity"]["sdk_build"],"23Fsynthetic")
        self.assertTrue(all(c[1:3]==["--sdk","iphoneos"] for c in calls))
        with mock.patch.object(builder.sys,"platform","darwin"):
            with self.assertRaisesRegex(ValueError,"Windows options"):
                builder.toolchain(self.llvm,self.headers)

    def test_link_uses_sdk_libsystem_and_preserves_path_arguments(self):
        build=self.root/"build with space,comma"
        build.mkdir()
        response,exports,binary=(build/n for n in ("objects.rsp","exports.txt","SkyrimGuest"))
        apple={"official_apple_sdk_used":True,"clang":self.llvm/"clang","sdk":self.root/"SDK"}
        cmd=builder.link_command(apple,build,response,exports,binary,["_memcpy"])
        self.assertIn("-lSystem",cmd)
        self.assertNotIn("-L",cmd)
        self.assertIn(str(response),cmd)
        self.assertEqual(cmd[cmd.index(str(response))-1],"-Xlinker")
        self.assertIn("-no_adhoc_codesign",cmd)
        self.assertFalse((build/"libSystem.tbd").exists())
        windows={"official_apple_sdk_used":False,"linker":self.llvm/"ld64.lld.exe"}
        cmd=builder.link_command(windows,build,response,exports,binary,["_memcpy"])
        self.assertEqual(cmd[0],windows["linker"])
        self.assertIn("_memcpy",(build/"libSystem.tbd").read_text())
        self.assertEqual(cmd[cmd.index("-undefined")+1],"error")

    def test_strict_imports_allow_cross_object_definitions_only(self):
        tool={"nm":"nm","nm_flags":["-P"]}
        with mock.patch.object(builder,"output",side_effect=["_helper U\n_memcpy U\n_accidental U\n", "_helper T 0 4\n"]):
            imports,unknown=builder.import_symbols(tool,["a.o","b.o"])
        self.assertEqual(imports,["_accidental","_memcpy"])
        self.assertEqual(unknown,["_accidental"])

    def test_thread_local_bootstrap_is_allowed_only_for_the_hook_library(self):
        tool={"nm":"nm","nm_flags":["-P"]}
        with mock.patch.object(builder,"output",side_effect=["__tlv_bootstrap U\n_memcpy U\n","_helper T 0 4\n"]):
            imports,unknown=builder.import_symbols(tool,["objects/pc_guest_mod_hooks_library.o","objects/exe_0.o"])
        self.assertEqual(imports,["__tlv_bootstrap","_memcpy"])
        self.assertEqual(unknown,[])
        # Any other object that needs it blocks the link, and so does a user alongside the hook library.
        for order in (["objects/exe_0.o"],["objects/pc_guest_mod_hooks_library.o","objects/exe_0.o"]):
            with self.subTest(objects=order):
                outputs=["__tlv_bootstrap U\n"]*len(order)
                with mock.patch.object(builder,"output",side_effect=outputs):
                    imports,unknown=builder.import_symbols(tool,order)
                self.assertEqual(imports,["__tlv_bootstrap"])
                self.assertEqual(unknown,["__tlv_bootstrap"])
        # The nearby spelling is not the allowed symbol.
        with mock.patch.object(builder,"output",side_effect=["_tlv_bootstrap U\n"]):
            imports,unknown=builder.import_symbols(tool,["objects/pc_guest_mod_hooks_library.o"])
        self.assertEqual(unknown,["_tlv_bootstrap"])


class BuildTests(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root=Path(self.temp.name).resolve()
        self.stage=self.root/"private/stage"
        runtime=self.stage/"source/runtime"
        runtime.mkdir(parents=True)
        gen=self.stage/"gen"
        gen.mkdir()
        (gen/"exe_0.c").write_text("/* synthetic, not game code */")
        self.abi=self.root/"abi"
        self.abi.mkdir()
        (self.abi/"PcGuestABI.h").write_text("/* synthetic ABI */")
        (self.abi/"pc_guest_library.c").write_text("/* synthetic */")
        headers={}
        for name in ("x86.h","lift_prelude.h","rt_table.h"):
            p=runtime/name
            p.write_text("/* synthetic */")
            headers[name]=builder.digest(p)
        self.state={"generation_finished":True,"inputs_unchanged":True,
                    "fixed_native_replacements":False,"source_headers_sha256":headers,
                    "candidate_sha256":"a"*64,"discovery_sha256":"b"*64,
                    "source_commit":"synthetic"}
        self.state_path=self.stage/"generation.json"
        self.state_path.write_text(json.dumps(self.state))
        self.tool={"clang":Path("synthetic-clang"),"nm":Path("synthetic-nm"),
                   "nm_flags":["-P"],"sdk":self.root/"SDK",
                   "compile_flags":["--target="+builder.TARGET],
                   "identity":{"kind":"apple-sdk","sdk_build":"A"},
                   "official_apple_sdk_used":True}
        self.calls=[]
        self.stack=contextlib.ExitStack()
        self.addCleanup(self.stack.close)
        self.stack.enter_context(mock.patch.object(builder,"ROOT",self.root))
        self.stack.enter_context(mock.patch.object(builder,"ABI",self.abi))
        self.stack.enter_context(mock.patch.object(builder,"toolchain",return_value=self.tool))
        self.stack.enter_context(mock.patch.object(builder,"output",return_value="Synthetic clang 1"))
        self.import_mock=self.stack.enter_context(mock.patch.object(builder,"import_symbols",return_value=(["_memcpy"],[])))
        self.stack.enter_context(mock.patch.object(builder,"command",side_effect=self.fake_command))
        self.stack.enter_context(contextlib.redirect_stdout(io.StringIO()))

    def fake_command(self,args,log,timeout=900):
        self.calls.append(args)
        Path(args[-1]).write_bytes(b"synthetic object or framework")

    def build(self):
        builder.main([str(self.stage),"--jobs","1"])

    def test_build_and_reuse_objects_then_reject_changed_sdk(self):
        self.build()
        self.assertEqual(sum("-c" in c for c in self.calls),2)
        result=json.loads((self.stage/"arm64-ios/result.json").read_text())
        self.assertTrue(result["official_apple_sdk_used"])
        self.assertEqual(result["candidate_sha256"],self.state["candidate_sha256"])
        self.assertEqual(result["discovery_sha256"],self.state["discovery_sha256"])
        self.assertFalse(result["signed"])
        self.assertFalse(result["physical_iphone_verified"])
        self.calls.clear()
        self.build()
        self.assertEqual(sum("-c" in c for c in self.calls),0)
        self.calls.clear()
        self.tool["identity"]["sdk_build"]="B"
        with self.assertRaisesRegex(ValueError,"Compilation settings changed"):
            self.build()
        self.assertEqual(self.calls,[])

    def test_vector_trial_preserves_baseline_and_reuses_its_own_objects(self):
        (self.stage/"gen/exe_table.c").write_text("/* synthetic table */")
        self.build()
        baseline = self.stage/"arm64-ios/compile-contract.json"
        original = baseline.read_bytes()
        self.assertNotIn("vectorize_trial", json.loads(original))
        self.assertFalse(any("-fvectorize" in cmd for cmd in self.calls))
        args = [str(self.stage), "--vectorize-trial", "--jobs", "1"]
        self.calls.clear()
        builder.main(args)
        commands = {Path(cmd[cmd.index("-c") + 1]).name: cmd for cmd in self.calls if "-c" in cmd}
        self.assertEqual(set(commands), {"exe_0.c", "exe_table.c", "pc_guest_library.c"})
        for name, cmd in commands.items():
            for flag in ("-fvectorize", "-fslp-vectorize"):
                self.assertEqual(flag in cmd, name == "exe_0.c")
        evidence = json.loads((self.stage/"arm64-ios-vectorize-trial/compile-contract.json").read_text())
        self.assertEqual(evidence["vectorize_trial"]["units"], ["exe_0.c"])
        self.calls.clear()
        builder.main(args)
        self.assertFalse(any("-c" in cmd for cmd in self.calls))
        self.assertEqual(baseline.read_bytes(), original)

    def test_classic_variant_uses_separate_objects_bindings_and_framework_identity(self):
        with mock.patch.object(sys, "path", [str(ROOT / "scripts"), *sys.path]):
            import classic_skse_guest as classic
            self.state.update(source_commit=classic.PIN, candidate_sha256=classic.CANDIDATE_SHA,
                              discovery_sha256=classic.DISCOVERY_SHA)
            self.state_path.write_text(json.dumps(self.state))
            gen = self.stage / "gen"
            declarations = gen / "funcs_exe.h"
            declarations.write_bytes(b"/* authored declarations */")
            (gen / "exe_0.c").write_bytes(b"\n".join(
                b"void f_" + name + b"(CPU *c) { return; }" for name in classic.ENTRIES))
            (gen / "exe_table.c").write_bytes(b"\n".join(
                b"{0x" + name + b"u, f_" + name + b"}," for name in classic.ENTRIES))
            (self.abi / "PcGuestSkseABI.h").write_bytes(b"authored experimental ABI")
            (self.abi / "pc_guest_skse_library.c").write_bytes(b"/* test */")
            self.build()
            self.calls.clear()
            builder.main([str(self.stage), "--jobs", "1", "--classic-skse"])
            self.calls.clear()
            builder.main([str(self.stage), "--jobs", "1", "--classic-skse"])
            self.assertFalse(any("-c" in cmd for cmd in self.calls))
            declarations.write_bytes(b"/* changed declarations */")
            self.calls.clear()
            builder.main([str(self.stage), "--jobs", "1", "--classic-skse"])
            self.assertEqual(sum("-c" in cmd for cmd in self.calls), 4)
        extra = self.stage / "arm64-ios-classic-skse"
        normal = self.stage / "arm64-ios"
        self.assertNotIn("classic_skse_experiment", json.loads((normal / "result.json").read_text()))
        self.assertIs(json.loads((extra / "result.json").read_text())["classic_skse_experiment"], True)
        self.assertIs(plistlib.loads((extra / "SkyrimGuest.framework/Info.plist").read_bytes())
                      ["PcGuestClassicSkseExperiment"], True)
        self.assertEqual(set((extra / "exports.txt").read_text().splitlines()),
                         {"_skyrim_guest_classic_api_v1", "_skyrim_guest_bind_classic_v1"})
        for cmd in (c for c in self.calls if "-c" in c):
            is_guest_binding = Path(cmd[cmd.index("-c")+1]).parent == self.abi
            self.assertEqual("-DSKYRIM_IOS_CLASSIC_SKSE=1" in cmd, is_guest_binding)

    def test_mod_hook_variant_stages_units_exports_binding_and_records_groups(self):
        with mock.patch.object(sys, "path", [str(ROOT / "scripts"), *sys.path]):
            import classic_skse_guest as classic
            import mod_hooks_guest as hooks
            self.state.update(hooks.reviewed_generation())
            self.state_path.write_text(json.dumps(self.state))
            gen = self.stage / "gen"
            (gen / "funcs_exe.h").write_bytes(b"/* authored declarations */")
            (gen / "exe_0.c").write_bytes(b"\n".join(
                b"void f_" + name + b"(CPU *c) { return; }" for name in classic.ENTRIES))
            (gen / "exe_table.c").write_bytes(b"\n".join(
                b"{0x" + name + b"u, f_" + name + b"}," for name in classic.ENTRIES))
            (gen / "exe_7.c").write_bytes(b"/* authored unit */")
            (gen / "exe_95.c").write_bytes(b"/* authored camera */")
            for name in ("PcGuestSkseABI.h", "pc_guest_skse_library.c", "pc_guest_mod_hooks_library.c"):
                (self.abi / name).write_bytes(b"/* test */")
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                builder.main([str(self.stage), "--jobs", "1", "--mod-hooks", "fuz_menu"])
            for groups, message in (("fuz_world", "list both"), ("bogus", "Unknown")):
                stderr = io.StringIO()
                with self.subTest(groups=groups), self.assertRaises(SystemExit), contextlib.redirect_stderr(stderr):
                    builder.main([str(self.stage), "--jobs", "1", "--classic-skse", "--mod-hooks", groups])
                self.assertIn(message, stderr.getvalue())
            self.assertEqual(self.calls, [])
            stages = {"fuz_menu": lambda root: {"exe_7.c": b"/* staged menu */"},
                      "fuz_world": lambda root: {"exe_7.c": b"/* staged menu */"},
                      "camera_observe": lambda root: {"exe_95.c": b"/* staged camera */"}}
            args = [str(self.stage), "--jobs", "1", "--classic-skse", "--mod-hooks", "fuz_menu,fuz_world,camera_observe"]
            with mock.patch.dict(hooks.STAGES, stages, clear=True):
                builder.main(args)
                self.calls.clear()
                builder.main(args)
                self.assertFalse(any("-c" in cmd for cmd in self.calls))
                self.calls.clear()
                builder.main(args)
        build = self.stage / "arm64-ios-classic-skse-hooks-19"
        self.assertFalse((self.stage / "arm64-ios-classic-skse").exists())
        self.assertEqual((gen / "exe_7.c").read_bytes(), b"/* authored unit */")
        self.assertEqual((build / "mod-hook-sources/exe_7.c").read_bytes(), b"/* staged menu */")
        self.assertEqual((gen / "exe_95.c").read_bytes(), b"/* authored camera */")
        self.assertEqual((build / "mod-hook-sources/exe_95.c").read_bytes(), b"/* staged camera */")
        result = json.loads((build / "result.json").read_text())
        contract = json.loads((build / "compile-contract.json").read_text())
        self.assertIs(result["classic_skse_experiment"], True)
        self.assertEqual(result["mod_hook_groups"], 19)
        self.assertEqual(contract["mod_hook_groups"], 19)
        self.assertEqual(contract["mod_hook_group_names"], ["fuz_menu", "fuz_world", "camera_observe"])
        self.assertEqual(contract["mod_hooks_header_sha256"], hooks.header_hashes())
        self.assertEqual(set(contract["mod_hook_staged_units"]), {"exe_7.c", "exe_95.c"})
        self.assertEqual(plistlib.loads((build / "SkyrimGuest.framework/Info.plist").read_bytes())["PcGuestModHooks"], 19)
        self.assertEqual(set((build / "exports.txt").read_text().splitlines()),
                         {"_skyrim_guest_classic_api_v1", "_skyrim_guest_bind_classic_v1",
                          "_skyrim_guest_bind_mod_hooks_v1"})

    def test_mod_hook_compile_flags_reach_only_staged_units_and_the_hook_library(self):
        with mock.patch.object(sys, "path", [str(ROOT / "scripts"), *sys.path]):
            import classic_skse_guest as classic
            import mod_hooks_guest as hooks
            self.state.update(hooks.reviewed_generation())
            self.state_path.write_text(json.dumps(self.state))
            gen = self.stage / "gen"
            (gen / "funcs_exe.h").write_bytes(b"/* authored declarations */")
            (gen / "exe_0.c").write_bytes(b"\n".join(
                b"void f_" + name + b"(CPU *c) { return; }" for name in classic.ENTRIES))
            (gen / "exe_table.c").write_bytes(b"\n".join(
                b"{0x" + name + b"u, f_" + name + b"}," for name in classic.ENTRIES))
            (gen / "exe_7.c").write_bytes(b"/* authored unit */")
            for name in ("PcGuestSkseABI.h", "pc_guest_skse_library.c", "pc_guest_mod_hooks_library.c"):
                (self.abi / name).write_bytes(b"/* test */")
            with mock.patch.dict(hooks.STAGES, {"chargen_precache": lambda root: {"exe_7.c": b"/* gate */"}}, clear=True):
                builder.main([str(self.stage), "--jobs", "1", "--classic-skse", "--mod-hooks", "chargen_precache"])
                baseline_calls = list(self.calls)
                (gen / "exe_8.c").write_bytes(b"/* original guest unit */")
                self.calls.clear()
                builder.main([str(self.stage), "--jobs", "1", "--classic-skse", "--mod-hooks",
                              "chargen_precache", "--vectorize-trial"])
                self.assertEqual([Path(cmd[cmd.index("-c")+1]).name for cmd in self.calls if "-fvectorize" in cmd],
                                 ["exe_8.c"])
        compiled = {Path(cmd[cmd.index("-c") + 1]).name: cmd for cmd in baseline_calls if "-c" in cmd}
        self.assertEqual(set(compiled), {"exe_0.c", "exe_7.c", "exe_table.c", "pc_guest_library.c",
                                         "pc_guest_skse_library.c", "pc_guest_mod_hooks_library.c"})
        for name, cmd in compiled.items():
            hooked = name in ("exe_7.c", "pc_guest_mod_hooks_library.c")
            self.assertEqual("-DPC_GUEST_MOD_HOOKS_COMPILED=8u" in cmd, hooked, name)
            self.assertEqual(str(hooks.SEAMS) in cmd, hooked, name)

    def test_x87_top_trial_compiles_only_unprotected_generated_units_with_trial_prelude(self):
        with mock.patch.object(sys, "path", [str(ROOT / "scripts"), *sys.path]):
            import classic_skse_guest as classic
            import mod_hooks_guest as hooks
            self.state.update(hooks.reviewed_generation())
            self.state_path.write_text(json.dumps(self.state))
            gen = self.stage / "gen"
            (gen / "funcs_exe.h").write_bytes(b"/* authored declarations */")
            x87_function = (
                b"void f_110000(CPU *c) {\n"
                b"    /* register locals */\n"
                b"    /* flags */\n"
                b"    /* jump target */\n"
                b"    (void)f; (void)jt_;\n"
                b"    fpush(c, 2.0);\n"
                b"    return;\n"
                b"}\n"
            )
            classic_unit = b"\n".join(
                b"void f_" + name + b"(CPU *c) { return; }" for name in classic.ENTRIES)
            (gen / "exe_0.c").write_bytes(classic_unit + b"\n" + x87_function)
            (gen / "exe_1.c").write_bytes(x87_function)
            (gen / "exe_7.c").write_bytes(b"/* original MOD unit */\n" + x87_function)
            table = b"\n".join(b"{0x" + name + b"u, f_" + name + b"}," for name in classic.ENTRIES)
            (gen / "exe_table.c").write_bytes(table)
            for name in ("PcGuestSkseABI.h", "pc_guest_skse_library.c", "pc_guest_mod_hooks_library.c"):
                (self.abi / name).write_bytes(b"/* test */")
            staged_unit = b"/* staged MOD unit */\n" + x87_function
            base_args = [str(self.stage), "--jobs", "1", "--classic-skse", "--mod-hooks", "chargen_precache"]
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                builder.main([str(self.stage), "--x87-top-trial"])
            with mock.patch.dict(hooks.STAGES, {"chargen_precache": lambda root: {"exe_7.c": staged_unit}}, clear=True):
                builder.main(base_args)
                self.calls.clear()
                builder.main([*base_args, "--x87-top-trial"])
                compiled = {Path(cmd[cmd.index("-c") + 1]).name: cmd for cmd in self.calls if "-c" in cmd}
                self.assertEqual([name for name, cmd in compiled.items() if "-include" in cmd], ["exe_1.c"])
                self.calls.clear()
                builder.main([*base_args, "--x87-top-trial"])
                self.assertFalse(any("-c" in cmd for cmd in self.calls))

        normal = self.stage / "arm64-ios-classic-skse-hooks-8"
        trial = self.stage / "arm64-ios-classic-skse-hooks-8-x87-top-trial"
        normal_contract = json.loads((normal / "compile-contract.json").read_text())
        self.assertNotIn("x87_top_trial", normal_contract)
        trial_contract = json.loads((trial / "compile-contract.json").read_text())["x87_top_trial"]
        self.assertEqual(set(trial_contract["preserved_units"]), {"exe_0.c", "exe_7.c", "exe_table.c"})
        self.assertEqual(set(trial_contract["changed_units"]), {"exe_1.c"})
        self.assertIn(b"FPUSH87(2.0);", (trial / "x87-sources/exe_1.c").read_bytes())
        self.assertEqual((normal / "classic-sources/exe_0.c").read_bytes(),
                         (trial / "classic-sources/exe_0.c").read_bytes())
        self.assertEqual((trial / "mod-hook-sources/exe_7.c").read_bytes(), staged_unit)
        self.assertEqual((gen / "exe_1.c").read_bytes(), x87_function)
        self.assertEqual((gen / "exe_table.c").read_bytes(), table)

    def test_unknown_import_blocks_link_and_success_result(self):
        self.import_mock.return_value=(["_not_allowed"],["_not_allowed"])
        with self.assertRaisesRegex(RuntimeError,"Unexpected private framework imports"):
            self.build()
        self.assertTrue(all("-c" in c for c in self.calls))
        self.assertFalse((self.stage/"arm64-ios/result.json").exists())

    def test_missing_generated_sources_cannot_build_api_only_framework(self):
        (self.stage/"gen/exe_0.c").unlink()
        with self.assertRaisesRegex(ValueError,"Generated exe_\\*\\.c sources are missing"):
            self.build()
        self.assertEqual(self.calls,[])
        self.assertFalse((self.stage/"arm64-ios/result.json").exists())

    def test_generation_without_exact_input_binding_cannot_compile(self):
        del self.state["candidate_sha256"]
        self.state_path.write_text(json.dumps(self.state))
        with self.assertRaisesRegex(ValueError,"exact candidate_sha256"):
            self.build()
        self.assertEqual(self.calls,[])

    def test_incomplete_generation_or_changed_abi_cannot_compile(self):
        self.state["generation_finished"]=False
        self.state_path.write_text(json.dumps(self.state))
        with self.assertRaisesRegex(ValueError,"Completed original-body"):
            self.build()
        self.state["generation_finished"]=True
        self.state_path.write_text(json.dumps(self.state))
        (self.stage/"source/runtime/x86.h").write_text("/* changed */")
        with self.assertRaisesRegex(ValueError,"ABI header changed"):
            self.build()
        self.assertEqual(self.calls,[])

    def test_old_contract_cannot_silently_reuse_unbound_toolchain(self):
        self.build()
        contract_path=self.stage/"arm64-ios/compile-contract.json"
        old=json.loads(contract_path.read_text())
        del old["toolchain"]
        contract_path.write_text(json.dumps(old))
        self.calls.clear()
        with self.assertRaisesRegex(ValueError,"Compilation settings changed"):
            self.build()
        self.assertEqual(self.calls,[])


@unittest.skipUnless(shutil.which("cmake"), "CMake configuration fixture requires cmake")
class HostClassicOptionTests(unittest.TestCase):
    def test_switching_the_real_cmake_option_preserves_normal_inputs_and_product(self):
        # Use the actual configuration blocks with no compilers, linking, SDK, or game.
        cmake = (ROOT/"ios/runtime-port/CMakeLists.txt").read_text(encoding="utf-8")
        option = next(line for line in cmake.splitlines() if line.startswith("option(SKYRIM_IOS_CLASSIC_SKSE "))
        start = cmake.index("option(SKYRIM_IOS_MOD_HOOKS ")
        option += "\n" + cmake[start:cmake.index("set(SKYRIM_IOS_BUNDLE_IDENTIFIER", start)]
        start = cmake.index("if(NOT SKYRIM_IOS_RUNTIME_OVERLAY_DIR OR SKYRIM_IOS_CLASSIC_SKSE)")
        preparation = cmake[start:cmake.index("add_library(skyrim_ios_runtime ", start)]
        start = cmake.index('    set(host_plist "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in")')
        plist_block = cmake[start:cmake.index("    if(_mod_archive_notice)", start)]
        with tempfile.TemporaryDirectory(prefix="classic-capability-") as tmp:
            root = Path(tmp).resolve()
            port, abi = root/"ios/runtime-port", root/"ios/private-abi"
            overlay, vendor = root/"original overlay", root/"vendor"
            for path in (port, abi, overlay, vendor):
                path.mkdir(parents=True)
            (overlay/"main.c").write_text("ordinary\n")
            (overlay/"kernel32.c").write_text("ordinary-save\n")
            (overlay/"skse_compat.c").write_text("/* synthetic */\n")
            (overlay/"rt_table.h").write_bytes(b"extern const FnModule g_modules[];\n")
            (abi/"PcGuestSkseABI.h").write_bytes(b"/* synthetic ABI declaration */\n")
            (abi/"PcGuestModHooksABI.h").write_bytes(b"/* synthetic ABI declaration */\n")
            seams = root/"experiments/fuz-voice"
            seams.mkdir(parents=True)
            (seams/"lift_world_seam.h").write_bytes(b"/* synthetic seam */\n")
            shutil.copyfile(ROOT/"ios/private-abi/prepare_private_abi.py", abi/"prepare_private_abi.py")
            shutil.copyfile(ROOT/"ios/runtime-port/Info.plist.in", port/"Info.plist.in")
            (port/"classic_skse_translation.py").write_text("")
            (port/"prepare_classic_skse.py").write_text(
                "from pathlib import Path\nimport argparse\n"
                "p=argparse.ArgumentParser()\np.add_argument('--runtime', type=Path)\n"
                "p.add_argument('--source', type=Path)\np.add_argument('--save-observe', action='store_true')\n"
                "p.add_argument('--load-observe', action='store_true')\na=p.parse_args()\n"
                "assert a.source.resolve() == Path(__file__).resolve().parents[2] / 'vendor'\n"
                "assert (a.runtime/'main.c').read_text() == 'ordinary\\n'\n"
                "(a.runtime/'main.c').write_text('classic\\n')\n"
                "if a.save_observe: (a.runtime/'kernel32.c').write_text('observed-save\\n')\n"
                "if a.load_observe:\n assert a.save_observe\n (a.runtime/'kernel32.c').write_text('observed-load\\n')\n")
            # Capture only target metadata. Commands that stage directories and configure
            # the plist below are genuine CMake; the fixture has no executable target.
            (port/"CMakeLists.txt").write_text("cmake_minimum_required(VERSION 3.24)\nproject(Capability NONE)\n" +
                f"set(SKYRIM_IOS_ROOT \"{root.as_posix()}\")\n" +
                option + "\nfunction(target_compile_definitions target visibility)\n"
                "  set(app_definitions \"${app_definitions};${ARGN}\" PARENT_SCOPE)\nendfunction()\n"
                "function(target_include_directories)\nendfunction()\n"
                "function(target_sources target visibility)\n  set(app_sources \"${app_sources};${ARGN}\" PARENT_SCOPE)\nendfunction()\n" +
                preparation + plist_block +
                '\nfile(WRITE "${CMAKE_BINARY_DIR}/state" "${SKYRIM_IOS_RUNTIME_OVERLAY_DIR}\\n${host_plist}\\n'
                '${runtime_sources}\\n${app_sources}\\n${app_definitions}\\n")\n')
            command = ["cmake", "-S", str(port), "-B", str(root/"build"),
                       f"-DSKYRIM_IOS_RUNTIME_OVERLAY_DIR={overlay.as_posix()}",
                       f"-DSKYDREAM_SOURCE_DIR={vendor.as_posix()}", f"-DSKYRIM_IOS_BINDING_INCLUDE_DIR={abi.as_posix()}"]
            if shutil.which("ninja"):
                command += ["-G", "Ninja"]
            normal_info = plistlib.loads((port/"Info.plist.in").read_bytes())
            for feature, hooks, load in ((None, None, False), (True, False, False), (False, False, False),
                                         (True, True, False), (True, True, True), (True, False, False)):
                args = [] if feature is None else ["-DSKYRIM_IOS_CLASSIC_SKSE=" + ("1" if feature else "0"),
                                                   "-DSKYRIM_IOS_MOD_HOOKS=" + ("1" if hooks else "0"),
                                                   f"-DSKYRIM_IOS_CLASSIC_PAPYRUSUTIL={int(load)}",
                                                   f"-DSKYRIM_IOS_SKSE_DLL_PROBE={int(load)}"]
                check = subprocess.run(command + args, capture_output=True, text=True, timeout=60)
                self.assertEqual(check.returncode, 0, check.stdout + check.stderr)
                runtime, plist, sources, app_sources, defines = (root/"build/state").read_text().splitlines()
                expected = dict(normal_info)
                if feature:
                    expected["PcGuestClassicSkseExperiment"] = True
                if hooks:
                    expected["PcGuestModHooksABI"] = 1
                self.assertEqual(plistlib.loads(Path(plist).read_bytes()), expected)
                self.assertEqual("skse_compat.c" in sources, bool(feature))
                self.assertEqual("pc_guest_skse_host.c" in app_sources, bool(feature))
                self.assertEqual("SKYRIM_IOS_CLASSIC_SKSE=1" in defines, bool(feature))
                self.assertEqual("pc_guest_mod_hooks_host.c" in app_sources, bool(hooks))
                self.assertEqual((Path(runtime)/"kernel32.c").read_text(),
                                 "observed-load\n" if load else "observed-save\n" if hooks else "ordinary-save\n")
                self.assertEqual("SKYRIM_IOS_MOD_HOOKS=1" in defines, bool(hooks))
                self.assertEqual((Path(runtime)/"main.c").read_text(), "classic\n" if feature else "ordinary\n")
                self.assertEqual((overlay/"main.c").read_text(), "ordinary\n")
                self.assertEqual((overlay/"rt_table.h").read_bytes(), b"extern const FnModule g_modules[];\n")
            # The interface needs the Classic guest.
            check = subprocess.run(command + ["-DSKYRIM_IOS_CLASSIC_SKSE=0", "-DSKYRIM_IOS_MOD_HOOKS=1"],
                                   capture_output=True, text=True, timeout=60)
            self.assertNotEqual(check.returncode, 0)
            self.assertIn("requires Classic SKSE", check.stderr)


@unittest.skipUnless(sys.platform=="darwin" and shutil.which("xcrun"),
                     "Actual Apple SDK guest smoke requires macOS and Xcode")
class AppleSDKSmokeTests(unittest.TestCase):
    def test_synthetic_math_memory_guest_compiles_and_strictly_links_for_ios(self):
        # No game input, signing identity, network or additional package is used.
        try:
            builder.output(["xcrun","--sdk","iphoneos","--show-sdk-path"])
        except (OSError,subprocess.SubprocessError):
            self.skipTest("The selected Xcode does not provide the iPhoneOS SDK")
        tool=builder.toolchain()
        with tempfile.TemporaryDirectory(prefix="skyrim-guest-sdk-") as temporary:
            work=Path(temporary).resolve()
            source=work/"fixture.c"
            source.write_text('#include <math.h>\n#include <string.h>\n'
                '__attribute__((visibility("default"))) double skyrim_guest_api_v1('
                'double x, void *d, const void *s, unsigned long n) { '
                'memcpy(d, s, n); return cos(x); }\n')
            obj=work/"fixture.o"
            compile_log=work/"compile.log"
            try:
                builder.command([tool["clang"],*tool["compile_flags"],"-c",source,"-o",obj],compile_log)
            except subprocess.SubprocessError:
                self.fail("Apple SDK synthetic compile failed:\n"+compile_log.read_text(errors="replace"))
            imports,unknown=builder.import_symbols(tool,[obj])
            self.assertEqual(unknown,[])
            self.assertEqual(imports,["_cos","_memcpy"])
            response=work/"objects.rsp"
            response.write_text(str(obj)+"\n")
            exports=work/"exports.txt"
            exports.write_text("_skyrim_guest_api_v1\n")
            binary=work/"SkyrimGuest"
            link_log=work/"link.log"
            try:
                builder.command(builder.link_command(tool,work,response,exports,binary,imports),link_log)
            except subprocess.SubprocessError:
                self.fail("Apple SDK synthetic strict link failed:\n"+link_log.read_text(errors="replace"))
            builder.output(["xcrun","lipo",binary,"-verify_arch","arm64"])
            platform=builder.output(["xcrun","vtool","-show-build",binary])
            self.assertRegex(platform,r"platform\s+IOS\b")
            self.assertRegex(platform,r"minos\s+18\.0\b")
            symbols=builder.output([tool["nm"],"-g","-P",binary])
            self.assertRegex(symbols,r"(?m)^_skyrim_guest_api_v1\s+T\b")
            self.assertFalse((work/"libSystem.tbd").exists())


if __name__=="__main__":
    unittest.main()
