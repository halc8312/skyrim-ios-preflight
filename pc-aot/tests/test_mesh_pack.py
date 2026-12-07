"""mesh_pack and the classic BSA reader: archive priority, compression, embedded names, resuming, heads with a .tri,
the independent check, and a corrupt archive. Synthetic archives only; no game data."""
import errno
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
        if sys.platform.startswith('linux'):
            flags += ['-DTEST_MESH_ESTIMATE_IO', '-Wl,--wrap=pread']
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

    def test_mesh_confirmation_checks_each_input_and_rejects_partial_estimates(self):
        d = self.folder()
        base, update = d / 'base.bsa', d / 'update.bsa'
        write_bsa(base, {'meshes/a/a.nif': b'111', 'meshes/a/b.nif': b'123456'}, compress=True)
        write_bsa(update, {'meshes/a/b.nif': b'22'}, compress=True)
        for replace in (False, True):
            with subprocess.Popen([str(self.cli), 'estimate-confirm', str(base), str(update)],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as process:
                self.assertEqual(process.stdout.readline().strip(), 'error=0 estimate=5')
                if replace:
                    # Same contents and length; filesystem identity still differs.
                    replacement = d / 'replacement'
                    shutil.copy2(update, replacement)
                    replacement.replace(update)
                result, _ = process.communicate('\n', timeout=15)
                self.assertEqual(result.strip(), f'match={int(not replace)}')
        if sys.platform.startswith('linux'):
            for during, expected in [('error', errno.EIO), ('change', errno.EAGAIN)]:
                result = subprocess.run([str(self.cli), 'estimate-confirm', str(base), str(update)],
                    env={**os.environ, 'MESH_TEST_DURING_ESTIMATE': during}, input='', capture_output=True,
                    text=True, check=True, timeout=15)
                self.assertEqual(result.stdout.strip(), f'error={expected} estimate=0')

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
                     'IOS_MESHOPT sources stage=launch data=2 base=2 update=3 saved_update=0',
                     'IOS_MESHOPT sources stage=reuse data=2 base=2 update=1 saved_update=1',
                     'IOS_MESHOPT selection data=2 base=2 update=2 saved_update=0 check=0 same_profile=0 applied=0',
                     'IOS_MESHOPT final applied=1',
                     'IOS_MESHOPT reject hash=0123456789abcdef reason=verify',
                     'IOS_DIAG_SETTING key=20 value=1', 'IOS_DIAG_SETTING key=22 value=0'):
            with self.subTest(line=line):
                schema.line(line)
        for verdict in range(4):
            schema.line(f'IOS_MESHOPT verify result={verdict}')
        for line in ('IOS_MESHOPT reject path=meshes/x.nif reason=verify', 'IOS_MESHOPT reject hash=0123456789abcdef reason=other',
                     'IOS_MESHOPT input_check unavailable=1 format_changed=0 source_changed=0 file=Skyrim.bsa',
                     'IOS_MESHOPT verify result=4', 'IOS_MESHOPT verify result=1 path=/private/file',
                     'IOS_MESHOPT sources stage=launch data=2 base=2 update=3 saved_update=1024',
                     'IOS_MESHOPT final applied=1 path=/private/documents',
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
        self.assertRegex(manager, r'case HubMesh:\s*return self\.showsOptimization \? 2 : 0;')
        self.assertIn('HubOptimize, HubMesh, HubSafety', manager)
        prompt = manager[manager.index('- (void)confirmMeshBuild:'):manager.index('- (void)chooseMesh:')]
        self.assertLess(prompt.index('[self presentViewController:'), prompt.index('dispatch_async(MeshQueue()'))
        self.assertLess(prompt.index('dispatch_async(MeshQueue()'), prompt.index('skyrim_meshpack_estimate_checked('))
        start = manager[manager.index('static void MeshStart('):manager.index('uint64_t free_mb = AvailableVolumeCapacity()')]
        self.assertIn('MeshEstimateMatches(archives, estimatedGeneration)', start)
        self.assertIn('NSNumber *capacity = AvailableVolumeCapacity()', start)
        self.assertNotIn('skyrim_meshpack_estimate', start)
        ui = (PORT / 'mobile_ui.m').read_text()
        self.assertIn('"lightweight", "grids", "meshopt", "meshoptMerge"}', ui)

    @unittest.skipUnless(sys.platform == "darwin", "Foundation launch fixture requires macOS")
    def test_launch_distinguishes_unavailable_archives_from_stale_meshes(self):
        manager = (PORT / "mod_manager.m").read_text(encoding="utf-8")
        digest_start = manager.index("static NSString *HexDigest(NSData *data) {")
        digest = manager[digest_start:manager.index("\n}", digest_start) + 2]
        input_check = manager[manager.index("enum MeshArchiveStatus {"):manager.index("static unsigned MeshTargets(")]
        launch = manager[manager.index("static BOOL MeshCollectArchivePaths("):
                         manager.index("enum { HubProfile,")]
        deploy = manager[manager.index("static NSString *PreparePackageView("):
                         manager.index("static void RecordOmittedLaunchPackages(")]
        finish_start = manager.index('    NSString *view = PreparePackageView(game, profile[@"id"], ids);')
        finish = manager[finish_start:manager.index("\n}", finish_start) + 2]
        receipt_start = manager.index("void skyrim_mods_report_mesh_launch(void) {")
        receipt = manager[receipt_start:manager.index("\n}", receipt_start) + 2]
        fixture = r'''
#import <Foundation/Foundation.h>
#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "bsa_classic.h"
#include "mod_deploy.h"
#include "mod_plugins.h"

static const unsigned kMeshOptVersion = 2;
static NSString *originalGameDirectory;
static NSString *packageRoot;
static BOOL launchWithoutMods, launchHasPackages;
static NSArray *launchPlugins, *launchPackageIds;
static NSMutableDictionary *launchSetup;
static NSString *launchNotice;
static NSString *Base(void) { return packageRoot; }
static NSString *LaunchPath(void) { return [Base() stringByAppendingPathComponent:@"launch.json"]; }
static NSString *PackageDir(NSString *pid) { return [packageRoot stringByAppendingPathComponent:pid]; }
static BOOL IsMeshPackage(NSDictionary *package) { return [package[@"generated"] isEqual:@"meshopt"]; }
static NSDictionary *LoadPackage(NSString *pid) {
    NSData *bytes = [NSData dataWithContentsOfFile:[PackageDir(pid) stringByAppendingPathComponent:@"package.json"]];
    return bytes ? [NSJSONSerialization JSONObjectWithData:bytes options:0 error:NULL] : nil;
}
static NSString *T(NSString *en, NSString *ja) { (void)ja; return en; }
''' + digest + "\n" + input_check + launch + deploy + receipt + r'''

// The production launch path after archive and profile validation.
static NSString *FinishLaunch(NSString *game, NSDictionary *profile, NSArray<NSString *> *ids) {
''' + finish + r'''

// Serialize the old v2 format in a separate process using the actual archive
// files and the original Foundation attributes and formatting.
static NSString *LegacyVersionTwoKey(NSArray<NSString *> *archives) {
    NSMutableString *signature = [@"meshopt|v2" mutableCopy];
    for (NSString *archive in archives) {
        NSDictionary *attributes = [NSFileManager.defaultManager attributesOfItemAtPath:archive error:NULL];
        assert([attributes[NSFileType] isEqual:NSFileTypeRegular]);
        [signature appendFormat:@"|%@|%llu|%.6f|%@", archive.lastPathComponent.lowercaseString,
            (unsigned long long)attributes.fileSize, attributes.fileModificationDate.timeIntervalSince1970,
            attributes[NSFileSystemFileNumber]];
    }
    NSData *bytes = [signature dataUsingEncoding:NSUTF8StringEncoding];
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(bytes.bytes, (CC_LONG)bytes.length, digest);
    NSMutableString *key = [NSMutableString string];
    for (size_t i = 0; i < sizeof digest; ++i) [key appendFormat:@"%02x", digest[i]];
    return key;
}

static void SavePackage(NSDictionary *pkg) {
    NSString *directory = PackageDir(pkg[@"id"]);
    assert([NSFileManager.defaultManager createDirectoryAtPath:directory
        withIntermediateDirectories:YES attributes:nil error:NULL]);
    NSData *bytes = [NSJSONSerialization dataWithJSONObject:pkg options:0 error:NULL];
    assert([bytes writeToFile:[directory stringByAppendingPathComponent:@"package.json"] atomically:YES]);
}

static void WritePackage(NSString *pid, NSNumber *version, NSString *key) {
    SavePackage(@{@"id":pid, @"generated":@"meshopt", @"meshoptVersion":version, @"meshoptInputs":key,
                  @"meshoptLevel":@2, @"meshoptMerge":@NO, @"files":@2, @"bytes":@25});
}

static void WriteMesh(NSString *pid, NSString *name, NSString *contents) {
    NSString *directory = [PackageDir(pid) stringByAppendingPathComponent:@"Data/meshes"];
    assert([NSFileManager.defaultManager createDirectoryAtPath:directory
        withIntermediateDirectories:YES attributes:nil error:NULL]);
    NSString *path = [directory stringByAppendingPathComponent:name];
    assert([contents writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:NULL]);
}

int main(int argc, char **argv) {
    @autoreleasepool {
        assert(argc >= 4);
        NSString *mode = [NSString stringWithUTF8String:argv[1]];
        originalGameDirectory = [NSString stringWithUTF8String:argv[2]];
        packageRoot = [NSString stringWithUTF8String:argv[3]];
        if ([mode isEqual:@"write"]) {
            assert(argc == 5 || argc == 6);
            NSMutableArray<NSString *> *paths = [NSMutableArray array];
            for (int i = 4; i < argc; ++i) [paths addObject:[NSString stringWithUTF8String:argv[i]]];
            NSString *key = LegacyVersionTwoKey(paths);
            WritePackage(@"match", @2, key);
            WritePackage(@"old", @1, key);
            WritePackage(@"changed", @2, @"previous");
            WriteMesh(@"match", @"optimized.nif", @"optimized");
            WriteMesh(@"match", @"shared.nif", @"generated-shared");
            WriteMesh(@"skyui", @"shared.nif", @"skyui-shared");
            return 0;
        }
        if ([mode hasPrefix:@"verify-"]) {
            assert(argc == 5 || argc == 6);
            NSMutableArray<NSString *> *paths = [NSMutableArray array];
            for (int i = 4; i < argc; ++i) [paths addObject:[NSString stringWithUTF8String:argv[i]]];
            NSString *key = LegacyVersionTwoKey(paths);
            NSDictionary *snapshot = LoadPackage(@"match");
            BOOL success = [mode isEqual:@"verify-success"];
            NSString *end = [mode isEqual:@"verify-raced"] ? @"changed during verification" : key;
            int proof = 1;
            if ([mode isEqual:@"verify-failed"]) proof = 0;
            if ([mode isEqual:@"verify-unavailable"]) proof = -1;
            NSMutableDictionary *current = [LoadPackage(@"match") mutableCopy];
            if ([mode isEqual:@"verify-package-raced"]) current[@"id"] = @"replacement";
            NSDictionary *record = MeshRecordVerifiedInputs(snapshot, current, key, end, proof);
            if (success) {
                assert([record[@"meshoptVerifiedInputs"] isEqual:key]);
                assert([record[@"meshoptInputs"] isEqual:snapshot[@"meshoptInputs"]]);
                SavePackage(record);
            } else {
                assert(record == nil);
            }
            return 0;
        }
        assert(argc == 4);
        NSMutableArray<NSString *> *ids = [@[@"skyui", @"match"] mutableCopy];
        if ([mode isEqual:@"metadata-rejected"])
            ids = [@[@"old", @"changed", @"skyui"] mutableCopy];
        if ([mode isEqual:@"partially-current"]) [ids insertObject:@"old" atIndex:0];
        NSString *notice = MeshPrepareLaunch(ids);
        BOOL failDeploy = [mode isEqual:@"deploy-failed"];
        BOOL accepted = [mode isEqual:@"ready"] || [mode isEqual:@"partially-current"] || failDeploy;
        if (accepted) {
            assert(notice == nil);
            assert(([ids isEqual:@[@"match", @"skyui"]]));
        } else {
            assert([ids isEqual:@[@"skyui"]]);
            if ([mode isEqual:@"unavailable"]) assert([notice hasPrefix:@"Could not verify"]);
            else if ([mode isEqual:@"source-changed"]) assert([notice containsString:@"Verify existing meshes"]);
            else assert([notice containsString:@"out of date"]);
        }
        NSString *view = FinishLaunch(originalGameDirectory, @{@"id":mode}, ids);
        if (failDeploy) {
            assert([view isEqual:originalGameDirectory] && launchPackageIds == nil && launchWithoutMods);
        } else {
            assert(![view isEqual:originalGameDirectory] && [launchPackageIds isEqual:ids]);
        }
        skyrim_mods_report_mesh_launch();
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="mesh-launch-") as temp:
            root = Path(temp)
            source, binary = root / "launch.m", root / "launch"
            source.write_text(fixture, encoding="utf-8")
            env = {k: v for k, v in os.environ.items() if k not in ("SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET")}
            clang = ["xcrun", "--sdk", "macosx", "clang", "-Wall", "-Wextra", "-Werror", "-I", str(PORT)]
            objects = []
            for name in ("mod_plugins", "mod_deploy", "mod_archive", "bsa_classic"):
                obj = root / (name + ".o")
                subprocess.run([*clang, "-std=gnu11", "-c", str(PORT / (name + ".c")), "-o", str(obj)],
                               check=True, timeout=60, env=env)
                objects.append(str(obj))
            subprocess.run([*clang, "-fobjc-arc", str(source), *objects, "-lz", "-framework", "Foundation", "-o", str(binary)],
                           check=True, timeout=60, env=env)
            game, packages = root / "game", root / "packages"
            data = game / "dAtA"
            data.mkdir(parents=True)
            base, update = data / "SKYRIM - Meshes.BSA", data / "UPDATE.bsa"
            write_bsa(base, {"meshes/base.nif": b"base"})
            original_time = 1_700_000_000_123_456_000
            os.utime(base, ns=(original_time, original_time))

            def run(mode, *paths):
                result = subprocess.run([str(binary), mode, str(game), str(packages), *map(str, paths)],
                                        capture_output=True, text=True, timeout=15, env=env)
                self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
                return result.stderr

            run("write", base)
            write_bsa(packages / "skyui/Data/SkyUI.bsa", {"./root.txt": b"root", "meshes/shared.nif": b"archive"})
            ready_without_update = run("ready")
            self.assertIn("active=1 stale=0 filtered=1", ready_without_update)
            self.assertIn("stage=launch data=2 base=2 update=1 saved_update=0", ready_without_update)
            self.assertIn("IOS_MESHOPT final applied=1", ready_without_update)
            self.assertEqual((packages / "match/exclude.txt").read_text(), "meshes/shared.nif\n")
            view_meshes = packages / "Views/ready/dAtA/meshes"
            self.assertEqual((view_meshes / "optimized.nif").read_bytes(), b"optimized")
            self.assertEqual((view_meshes / "shared.nif").read_bytes(), b"skyui-shared")
            self.assertFalse((data / "meshes").exists())
            # An optional archive appearing later changes the actual source set.
            write_bsa(update, {"meshes/update.nif": b"update"})
            self.assertIn("source_changed=1", run("source-changed"))
            update.unlink()
            update.mkdir()
            unavailable = run("unavailable")
            self.assertIn("unavailable=1 format_changed=0 source_changed=0", unavailable)
            self.assertIn("active=0 stale=0 filtered=0", unavailable)
            self.assertIn("stage=launch data=2 base=2 update=3 saved_update=0", unavailable)
            update.rmdir()
            write_bsa(update, {"meshes/update.nif": b"update"})
            run("write", base, update)
            ready_with_update = run("ready")
            self.assertIn("active=1 stale=0 filtered=1", ready_with_update)
            self.assertIn("stage=launch data=2 base=2 update=2 saved_update=0", ready_with_update)
            hidden_update = root / "saved-update.bsa"
            update.rename(hidden_update)
            self.assertIn("source_changed=1", run("source-changed"))
            hidden_update.rename(update)
            self.assertIn("active=1 stale=1 filtered=1", run("partially-current"))
            self.assertIn("unavailable=0 format_changed=1 source_changed=1", run("metadata-rejected"))
            # Preserve the original archive, then model restoring identical bytes
            # from a backup onto a different inode with a different timestamp.
            saved_base = root / "saved-base.bsa"
            base.rename(saved_base)
            shutil.copyfile(saved_base, base)
            self.assertNotEqual(saved_base.stat().st_ino, base.stat().st_ino)
            copy_time = original_time + 2_000_000_000
            os.utime(base, ns=(copy_time, copy_time))
            changed = run("source-changed")
            self.assertIn("unavailable=0 format_changed=0 source_changed=1", changed)
            self.assertIn("active=0 stale=1 filtered=0", changed)
            self.assertIn("IOS_MESHOPT final applied=0", changed)
            package_file = packages / "match/package.json"
            legacy_package = package_file.read_bytes()
            run("verify-failed", base, update)
            run("verify-unavailable", base, update)
            run("verify-raced", base, update)
            run("verify-package-raced", base, update)
            self.assertEqual(package_file.read_bytes(), legacy_package)
            self.assertIn("IOS_MESHOPT final applied=0", run("source-changed"))
            run("verify-success", base, update)
            self.assertIn("IOS_MESHOPT final applied=1", run("ready"))
            verified_package = package_file.read_bytes()
            update.rename(hidden_update)
            update.mkdir()
            self.assertIn("IOS_MESHOPT final applied=0", run("unavailable"))
            update.rmdir()
            hidden_update.rename(update)
            self.assertIn("IOS_MESHOPT final applied=1", run("ready"))
            # Another input change is not covered by the first proof, even when
            # both archive sizes match. Failure must preserve the accepted alias.
            write_bsa(base, {"meshes/base.nif": b"edit"})
            self.assertEqual(base.stat().st_size, saved_base.stat().st_size)
            os.utime(base, ns=(copy_time + 2_000_000_000,) * 2)
            self.assertIn("IOS_MESHOPT final applied=0", run("source-changed"))
            run("verify-failed", base, update)
            self.assertEqual(package_file.read_bytes(), verified_package)
            base.unlink()
            saved_base.rename(base)
            self.assertIn("IOS_MESHOPT final applied=1", run("ready"))
            run("write", base, update)
            (packages / "Views").rename(packages / "OldViews")
            (packages / "Views").touch()
            failed = run("deploy-failed")
            self.assertIn("active=1 stale=0 filtered=1", failed)
            self.assertIn("IOS_MESHOPT final applied=0", failed)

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

    def test_archive_name_storage_handles_empty_indexes_and_a_late_failure(self):
        archive = self.folder() / 'index.bsa'
        write_bsa(archive, {})
        self.assertEqual(self.list_names(archive), (0, ['open=0']))

        names = [f'F{folder:02d}/LongPrefix/File{i:03d}.NIF' for folder in range(12) for i in range(36)]
        write_bsa(archive, {name: b'' for name in names})
        # Distinct members keep their archive order and all remain available after open returns.
        self.assertEqual(self.list_names(archive), (0, ['open=0', *(name.lower() for name in names)]))
        data = bytearray(archive.read_bytes())
        self.assertEqual(data[-1], 0)  # With empty payloads, this is the final leaf's terminator.
        data[-1] = ord('x')
        archive.write_bytes(data)
        self.assertEqual(self.list_names(archive), (1, ['open=-4']))

    def test_shared_folder_prefix_and_file_name_boundaries(self):
        archive = self.folder() / 'names.bsa'
        folder = 'A' * 246 + '/Meshes'  # 253 bytes plus its terminator in a one-byte length field
        names = ('ROOT.TXT', './DOT.TXT', folder + '/Head.NIF', folder + '/Head.TRI', 'B/日本語.NIF')
        write_bsa(archive, {name: b'x' for name in names})
        rc, lines = self.list_names(archive)
        self.assertEqual(rc, 0, lines)
        self.assertEqual(sorted(lines[1:]), sorted(name.removeprefix('./').lower() for name in names))

        for char in ('"', '*', ':', '<', '>', '?', '\\', '|', '\x1f', '\x7f'):
            with self.subTest(reserved=char):
                write_bsa(archive, {'shared/ok.nif': b'x', 'shared/y' + char + 'z.nif': b'y'})
                self.assertNotEqual(self.list_names(archive)[0], 0)
        write_bsa(archive, {'shared/a.nif': b'x', 'shared/b.nif': b'y'})
        data = bytearray(archive.read_bytes())
        data[data.index(b'b.nif\0') + len('b.nif')] = ord('x')
        archive.write_bytes(data)
        self.assertNotEqual(self.list_names(archive)[0], 0)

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
