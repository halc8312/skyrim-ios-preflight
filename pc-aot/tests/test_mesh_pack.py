"""mesh_pack and the classic BSA reader: archive priority, compression, embedded names, resuming, heads with a .tri,
the independent check, and a corrupt archive. Synthetic archives only; no game data."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / 'ios/runtime-port'
sys.path.insert(0, str(ROOT / 'tests'))
from bsa_fixture import write_bsa                       # noqa: E402
import test_mesh_opt as fx                              # noqa: E402

PART, SHAPES, SKINNED, PVERT, SVERT, WHITE, WELD, MERGE = 1, 2, 4, 8, 16, 32, 64, 128


def compiler(case):
    cc = shutil.which(os.environ.get('CC', 'cc'))
    if not cc:
        case.skipTest('Native C compiler needed; run on WSL/Mac')
    return cc


def zlib_flags(cc):
    probe = subprocess.run([cc, '-x', 'c', '-', '-lz', '-o', os.devnull], input='#include <zlib.h>\nint main(void){return 0;}',
                           capture_output=True, text=True)
    if probe.returncode == 0:
        return ['-lz']
    return ['-I', str(ROOT / 'tests/native/zlib_shim'), '-l:libz.so.1']     # runtime library without headers (test machines only)


def opaque_nif(seed, n=18):
    tris = fx.shuffled(fx.grid(n, n), seed)
    blocks, _ = fx.WalkerTests.opaque_blocks(None, tris)
    return fx.build_nif(blocks), tris


class MeshPackTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = compiler(cls)
        cls.tmp = tempfile.TemporaryDirectory(prefix='meshpack-')
        cls.cli = Path(cls.tmp.name) / 'cli'
        flags = ['-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-pthread']
        if os.getenv('SKYRIM_TEST_SANITIZERS') == '1':
            flags += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
        subprocess.run([cc, *flags, '-I', str(PORT), str(ROOT / 'tests/native/mesh_pack_cli.c'), str(PORT / 'mesh_pack.c'),
                        str(PORT / 'bsa_classic.c'), str(PORT / 'mesh_opt_core.c'), str(PORT / 'mesh_opt_verify.c'),
                        *zlib_flags(cc), '-lm', '-o', str(cls.cli)], check=True, timeout=240)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_cli(self, *args):
        out = subprocess.run([str(self.cli), *map(str, args)], capture_output=True, text=True, timeout=120)
        self.assertEqual(out.returncode, 0, out.stderr + out.stdout)
        return dict(kv.split('=') for kv in out.stdout.split())

    def folder(self):
        d = tempfile.TemporaryDirectory(prefix='meshpack-case-', dir=self.tmp.name)
        self.addCleanup(d.cleanup)
        return Path(d.name)

    def test_priority_compression_embedded_names_and_only_improvements_are_written(self):
        base, tris_a = opaque_nif(1)
        patch, tris_b = opaque_nif(2, 14)
        other, _ = opaque_nif(3, 12)
        d = self.folder()
        write_bsa(d / 'Skyrim - Meshes.bsa', {'meshes/a/one.nif': base, 'meshes/a/two.nif': other, 'meshes/readme.txt': b'x'},
                  compress=True, embed_names=True, compress_only=('meshes/a/two.nif',))
        write_bsa(d / 'Update.bsa', {'meshes/a/one.nif': patch})                    # the later archive wins
        r = self.run_cli(d / 'out', d / 'state.tsv', PART | SKINNED | SHAPES | SVERT, SHAPES, 2, 0, d / 'Skyrim - Meshes.bsa', d / 'Update.bsa')
        self.assertEqual((r['rc'], r['files'], r['written'], r['rejected'], r['unreadable']), ('0', '2', '2', '0', '0'), r)
        out_one = (d / 'out/meshes/a/one.nif').read_bytes()
        self.assertEqual(len(out_one), len(patch))
        self.assertNotEqual(out_one, patch)                  # reordered
        self.assertNotEqual(len(out_one), len(base))         # it came from Update.bsa, not from the base archive
        self.assertTrue((d / 'out/meshes/a/two.nif').exists())
        self.assertFalse((d / 'out/meshes/readme.txt').exists())
        # a file that is already as good as it gets is not written
        r2 = self.run_cli(d / 'out2', '-', 0, 0, 1, 0, d / 'Skyrim - Meshes.bsa')
        self.assertEqual((r2['written'], r2['unchanged']), ('0', '2'), r2)

    def test_resume_skips_finished_files_and_a_stop_leaves_a_valid_state(self):
        files = {'meshes/f/m%d.nif' % i: opaque_nif(10 + i, 12)[0] for i in range(6)}
        d = self.folder()
        write_bsa(d / 'a.bsa', files)
        first = self.run_cli(d / 'out', d / 'state.tsv', PART | SKINNED | SHAPES, SHAPES, 1, 3, d / 'a.bsa')
        self.assertEqual((first['cancelled'], first['done']), ('1', '3'), first)
        self.assertEqual(len(list((d / 'out').rglob('*.nif'))), 3)
        second = self.run_cli(d / 'out', d / 'state.tsv', PART | SKINNED | SHAPES, SHAPES, 2, 0, d / 'a.bsa')
        self.assertEqual((second['resumed'], second['written'], second['cancelled']), ('3', '3', '0'), second)
        self.assertEqual(len(list((d / 'out').rglob('*.nif'))), 6)
        self.assertEqual(list((d / 'out').rglob('*.part')), [])          # no half-written files
        third = self.run_cli(d / 'out', d / 'state.tsv', PART | SKINNED | SHAPES, SHAPES, 1, 0, d / 'a.bsa')
        self.assertEqual((third['resumed'], third['written']), ('6', '0'), third)

    def test_a_half_written_state_line_is_not_trusted(self):
        d = self.folder()
        write_bsa(d / 'a.bsa', {'meshes/f/m.nif': opaque_nif(4, 12)[0]})
        (d / 'state.tsv').write_text('meshes/f/m.nif\twri')               # killed mid-line: no newline
        r = self.run_cli(d / 'out', d / 'state.tsv', SHAPES, SHAPES, 1, 0, d / 'a.bsa')
        self.assertEqual((r['resumed'], r['written']), ('0', '1'), r)

    def test_resume_rewrites_missing_outputs_and_retries_file_errors(self):
        d = self.folder()
        a, b = opaque_nif(88, 12)[0], opaque_nif(99, 14)[0]
        write_bsa(d / 'files.bsa', {'meshes/x/a.nif': a, 'meshes/x/b.nif': b})
        (d / 'state.tsv').write_text('meshes/x/a.nif\twritten\nmeshes/x/b.nif\tunreadable\n')
        r = self.run_cli(d / 'out', d / 'state.tsv', SHAPES, SHAPES, 1, 0, d / 'files.bsa')
        self.assertEqual((r['resumed'], r['written']), ('0', '2'), r)
        self.assertTrue((d / 'out/meshes/x/a.nif').is_file())
        self.assertTrue((d / 'out/meshes/x/b.nif').is_file())

    def test_output_write_failure_stops_the_job_and_retries_that_file(self):
        d = self.folder()
        archive = d / 'files.bsa'
        write_bsa(archive, {'meshes/x/a.nif': opaque_nif(88, 12)[0]})
        blocked = d / 'out/meshes/x'
        blocked.parent.mkdir(parents=True)
        blocked.touch()
        state = d / 'state.tsv'
        args = (d / 'out', state, SHAPES, SHAPES, 1, 0, archive)
        failed = subprocess.run([str(self.cli), *map(str, args)], capture_output=True, text=True, timeout=120)
        self.assertEqual(failed.returncode, 1, failed.stdout + failed.stderr)
        self.assertIn('rc=-5', failed.stdout)
        self.assertEqual(state.read_bytes(), b'')
        blocked.unlink()
        r = self.run_cli(*args)
        self.assertEqual((r['resumed'], r['written']), ('0', '1'), r)

    def test_heads_with_a_tri_file_and_character_meshes_keep_their_vertex_numbers(self):
        tris = fx.shuffled(fx.grid(16, 16), 5)
        blocks, _ = fx.WalkerTests.opaque_blocks(None, tris)
        nif = fx.build_nif(blocks)
        d = self.folder()
        write_bsa(d / 'a.bsa', {'meshes/props/head.nif': nif, 'meshes/props/head.tri': b'tri', 'meshes/props/free.nif': nif,
                                'meshes/actors/character/body.nif': nif})
        self.run_cli(d / 'out', '-', SHAPES | SVERT, SHAPES, 1, 0, d / 'a.bsa')
        head = (d / 'out/meshes/props/head.nif').read_bytes()
        free = (d / 'out/meshes/props/free.nif').read_bytes()
        body = (d / 'out/meshes/actors/character/body.nif').read_bytes()
        self.assertEqual(head, body)
        self.assertNotEqual(head, free)                                      # free.nif was renumbered as well

    def test_estimate_counts_unpacked_sizes_of_meshes_only(self):
        a, _ = opaque_nif(1)
        b, _ = opaque_nif(2)
        d = self.folder()
        write_bsa(d / 'a.bsa', {'meshes/x/a.nif': a, 'meshes/x/b.nif': b, 'meshes/x/c.tri': b'x' * 100, 'sound/z.wav': b'y' * 50},
                  compress=True)
        self.assertEqual(self.run_cli('estimate', d / 'a.bsa')['estimate'], str(len(a) + len(b)))

    def test_the_launch_view_leaves_out_the_paths_listed_next_to_the_generated_package(self):
        cc = compiler(self)
        driver = Path(self.tmp.name) / 'deploy'
        subprocess.run([cc, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-I', str(PORT),
                        str(ROOT / 'tests/native/deploy_exclude_driver.c'), str(PORT / 'mod_deploy.c'),
                        str(PORT / 'mod_plugins.c'), str(PORT / 'mod_archive.c'), *zlib_flags(cc),
                        '-o', str(driver)], check=True, timeout=120)
        d = self.folder()
        game = d / 'game'
        (game / 'Data').mkdir(parents=True)
        (game / 'Data/Skyrim.esm').write_bytes(b'esm')
        gen = d / 'gen' / 'Data'
        (gen / 'meshes/x').mkdir(parents=True)
        (game / 'Data/meshes/x').mkdir(parents=True)
        (game / 'Data/meshes/x/d.nif').write_bytes(b'original-loose')
        for name in 'abcd':
            (gen / ('meshes/x/%s.nif' % name)).write_bytes(('generated-' + name).encode())
        (d / 'gen/exclude.txt').write_text('meshes/x/A.NIF\nmeshes/x/c.nif\n\n')
        mod = d / 'mod' / 'Data'
        (mod / 'meshes/x').mkdir(parents=True)
        (mod / 'meshes/x/c.nif').write_bytes(b'mod-c')
        view, conflicts = d / 'view', d / 'conflicts.tsv'

        def deploy(key, expected='deploy 0 '):
            out = subprocess.run([str(driver), str(game), str(view), str(conflicts), key, str(gen), str(mod)],
                                 capture_output=True, text=True, timeout=60)
            self.assertIn(expected, out.stdout, out.stdout + out.stderr)
        deploy('k1')
        self.assertFalse((view / 'Data/meshes/x/a.nif').exists())               # listed (case-insensitively): not placed
        self.assertEqual((view / 'Data/meshes/x/b.nif').read_bytes(), b'generated-b')
        self.assertEqual((view / 'Data/meshes/x/c.nif').read_bytes(), b'mod-c')
        self.assertEqual((view / 'Data/meshes/x/d.nif').read_bytes(), b'original-loose')
        self.assertNotIn('meshes/x/c.nif\t0\t1', conflicts.read_text().splitlines())
        previous_conflicts = conflicts.read_bytes()
        # A partial or invalid ledger must never publish a partially filtered view.
        (d / 'gen/exclude.txt').write_text('meshes/x/a.nif\nmeshes/x/b.nif')
        deploy('bad', 'cannot read mesh exclusion ledger')
        self.assertEqual((view / 'Data/meshes/x/b.nif').read_bytes(), b'generated-b')
        self.assertEqual(conflicts.read_bytes(), previous_conflicts)
        (d / 'gen/exclude.txt').write_text('meshes/../outside.nif\n')
        deploy('bad', 'cannot read mesh exclusion ledger')
        self.assertEqual(conflicts.read_bytes(), previous_conflicts)
        (d / 'gen/exclude.txt').unlink()
        deploy('k2')
        self.assertEqual((view / 'Data/meshes/x/a.nif').read_bytes(), b'generated-a')   # without the list it is placed again

    def test_sources_diagnostics_and_settings_are_wired(self):
        import importlib.util
        for name in ('mesh_opt_core.c', 'mesh_opt_verify.c', 'bsa_classic.c', 'mesh_pack.c'):
            self.assertIn(name, (PORT / 'CMakeLists.txt').read_text())
            self.assertIn(name, (ROOT / 'tests/mod-simulator/prepare.py').read_text())
        spec = importlib.util.spec_from_file_location('mesh_receiver', ROOT / 'scripts/receive_private_diagnostics.py')
        receiver = importlib.util.module_from_spec(spec)
        sys.modules[spec.name] = receiver
        spec.loader.exec_module(receiver)
        schema = receiver.Schema()
        for line in ('IOS_MESHOPT summary level=2 merge=0 files=17254 changed=15582 kept=1500 rejected=0 unreadable=3 skipped_bsa=2 seconds=412 free_mb=18000',
                     'IOS_MESHOPT deploy package=1 active=1 stale=0 filtered=12',
                     'IOS_MESHOPT input_check unavailable=1 format_changed=0 source_changed=0',
                     'IOS_MESHOPT input_check unavailable=0 format_changed=1 source_changed=1',
                     'IOS_MESHOPT reject hash=0123456789abcdef reason=verify',
                     'IOS_DIAG_SETTING key=20 value=1', 'IOS_DIAG_SETTING key=22 value=0'):
            with self.subTest(line=line):
                schema.line(line)
        for line in ('IOS_MESHOPT reject path=meshes/x.nif reason=verify', 'IOS_MESHOPT reject hash=0123456789abcdef reason=other',
                     'IOS_MESHOPT input_check unavailable=1 format_changed=0 source_changed=0 file=Skyrim.bsa',
                     'IOS_MESHOPT summary level=3 merge=0 files=1 changed=1 kept=0 rejected=0 unreadable=0 skipped_bsa=0 seconds=1 free_mb=1',
                     'IOS_DIAG_SETTING key=23 value=1'):
            with self.subTest(line=line):
                with self.assertRaises(receiver.Rejected):
                    schema.line(line)
        manager = (PORT / 'mod_manager.m').read_text().replace('\r\n', '\n')
        # the generated package is placed first (lowest priority: lower rows win) and only after the staleness check
        self.assertIn('MeshPrepareLaunch(ids)', manager)
        self.assertIn('[ids addObjectsFromArray:usable];\n    [ids addObjectsFromArray:others];', manager)
        self.assertIn('exclude.txt', manager)
        self.assertIn('case HubMesh: return 2;', manager)
        self.assertIn('HubOptimize, HubMesh, HubSafety', manager)
        ui = (PORT / 'mobile_ui.m').read_text()
        self.assertIn('"lightweight", "grids", "meshopt", "meshoptMerge"}', ui)

    @unittest.skipUnless(sys.platform == "darwin", "Foundation launch fixture requires macOS")
    def test_launch_distinguishes_unavailable_archives_from_stale_meshes(self):
        manager = (PORT / "mod_manager.m").read_text()
        input_check = manager[manager.index("enum MeshInputStatus {"):manager.index("static unsigned MeshTargets(")]
        launch = manager[manager.index("static NSString *MeshPrepareLaunch(NSMutableArray<NSString *> *ids) {"):
                         manager.index("enum { HubProfile,")]
        fixture = r'''
#import <Foundation/Foundation.h>
#include <assert.h>
#include <stdio.h>

static const unsigned kMeshOptVersion = 2;
static NSDictionary<NSString *, NSDictionary *> *packages;
static NSString *inputKey;
static BOOL IsMeshPackage(NSDictionary *package) { return [package[@"generated"] isEqual:@"meshopt"]; }
static NSDictionary *LoadPackage(NSString *pid) { return packages[pid]; }
static NSArray<NSString *> *MeshArchives(void) { return inputKey ? @[@"base"] : @[]; }
static NSString *MeshInputsKey(NSArray<NSString *> *archives) { (void)archives; return inputKey; }
static NSString *T(NSString *en, NSString *ja) { (void)ja; return en; }
static NSData *MeshExclusionLedger(NSArray<NSString *> *ids, NSUInteger *filtered) {
    (void)ids;
    *filtered = 0;
    return [@"ledger" dataUsingEncoding:NSUTF8StringEncoding];
}
static NSString *PackageDir(NSString *pid) { (void)pid; return NSProcessInfo.processInfo.environment[@"MESH_FIXTURE_DIR"]; }
''' + input_check + launch + r'''
int main(void) {
    @autoreleasepool {
        packages = @{
            @"match": @{@"generated": @"meshopt", @"meshoptVersion": @2, @"meshoptInputs": @"base"},
            @"old": @{@"generated": @"meshopt", @"meshoptVersion": @1, @"meshoptInputs": @"base"},
            @"changed": @{@"generated": @"meshopt", @"meshoptVersion": @2, @"meshoptInputs": @"previous"},
        };
        NSMutableArray *ids = [@[@"match", @"skyui"] mutableCopy];
        assert([MeshPrepareLaunch(ids) hasPrefix:@"Could not verify"]);
        assert([ids isEqual:@[@"skyui"]]);
        inputKey = @"base";
        ids = [@[@"old", @"changed", @"skyui"] mutableCopy];
        assert([MeshPrepareLaunch(ids) containsString:@"out of date"]);
        assert([ids isEqual:@[@"skyui"]]);
        ids = [@[@"old", @"skyui", @"match"] mutableCopy];
        assert(MeshPrepareLaunch(ids) == nil);
        assert(([ids isEqual:@[@"match", @"skyui"]]));
    }
}
'''
        with tempfile.TemporaryDirectory(prefix="mesh-launch-") as temp:
            source, binary = Path(temp) / "launch.m", Path(temp) / "launch"
            source.write_text(fixture)
            subprocess.run(["xcrun", "clang", "-fobjc-arc", "-framework", "Foundation",
                            "-Wall", "-Wextra", "-Werror", str(source), "-o", str(binary)],
                           check=True, timeout=60)
            result = subprocess.run([str(binary)], env={**os.environ, "MESH_FIXTURE_DIR": temp},
                                    check=True, capture_output=True, text=True, timeout=15)
            for flags in ("unavailable=1 format_changed=0 source_changed=0",
                          "unavailable=0 format_changed=1 source_changed=1"):
                self.assertIn(f"IOS_MESHOPT input_check {flags}", result.stderr)
            self.assertIn("active=0 stale=0 filtered=0", result.stderr)
            self.assertIn("active=1 stale=1 filtered=0", result.stderr)

    def test_unreadable_and_foreign_files_are_counted_and_never_written(self):
        d = self.folder()
        write_bsa(d / 'a.bsa', {'meshes/x/junk.nif': b'not a nif at all' * 10, 'meshes/x/short.nif': b'x'})
        r = self.run_cli(d / 'out', '-', PART | SHAPES, SHAPES, 1, 0, d / 'a.bsa')
        self.assertEqual((r['written'], r['unreadable']), ('0', '2'), r)
        self.assertFalse((d / 'out/meshes').exists())

    def test_invalid_member_paths_are_rejected_before_creating_outputs(self):
        for unsafe in ('../outside.nif', 'meshes/x\\outside.nif', 'meshes/x\x00other/file.nif'):
            with self.subTest(path=unsafe):
                d = self.folder()
                write_bsa(d / 'invalid.bsa', {unsafe: opaque_nif(4, 12)[0]})
                out = subprocess.run([str(self.cli), str(d / 'out'), '-', '2', '2', '1', '0', str(d / 'invalid.bsa')],
                                     capture_output=True, text=True, timeout=30)
                self.assertEqual(out.returncode, 1, out.stderr)
                self.assertIn('rc=-2', out.stdout)
                self.assertFalse((d / 'out').exists())
                self.assertFalse((d / 'outside.nif').exists())

    def list_names(self, archive):
        out = subprocess.run([str(self.cli), 'list', str(archive)], capture_output=True, text=True, timeout=30)
        return out.returncode, out.stdout.split()

    def test_a_dot_folder_is_the_archive_root_and_dot_dot_stays_rejected(self):
        # Real archives (SkyUI.bsa) store root-level files in a folder named "."; the reader once rejected it,
        # which made the launch check give up on every MOD list that contained SkyUI (build 49).
        d = self.folder()
        write_bsa(d / 'root.bsa', {'./readme.txt': b'a', 'interface/skyui/x.swf': b'b', 'meshes/a.nif': b'c'})
        rc, lines = self.list_names(d / 'root.bsa')
        self.assertEqual(rc, 0, lines)
        self.assertEqual(sorted(lines[1:]), ['interface/skyui/x.swf', 'meshes/a.nif', 'readme.txt'])
        for bad in ('../x.nif', 'meshes/../x.nif', 'meshes./x.nif', 'a /x.nif'):
            with self.subTest(folder=bad):
                write_bsa(d / 'bad.bsa', {bad: b'z'})
                rc, lines = self.list_names(d / 'bad.bsa')
                self.assertNotEqual(rc, 0, lines)

    def test_a_damaged_archive_is_a_setup_error(self):
        d = self.folder()
        (d / 'bad.bsa').write_bytes(b'BSA\0' + b'\x68\0\0\0' + b'\xff' * 60)
        out = subprocess.run([str(self.cli), str(d / 'out'), '-', '1', '1', '1', '0', str(d / 'bad.bsa')], capture_output=True, text=True)
        self.assertEqual(out.returncode, 1)
        self.assertIn('rc=-2', out.stdout)


if __name__ == '__main__':
    unittest.main()
