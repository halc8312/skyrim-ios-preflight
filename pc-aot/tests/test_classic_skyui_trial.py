"""The real MOD list writer and Classic trial selection, with authored data."""
from pathlib import Path
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from test_mod_requirements import bsa, skse_pex

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
VM = ROOT / "experiments/skse-plugin-vm"


def between(source, first, following):
    start = source.index(first)
    return source[start:source.index(following, start)]


def function(source, signature):
    return between(source, signature, "\n}\n") + "\n}\n"


class ClassicSkyUITrialTests(unittest.TestCase):
    def test_highheels_startup_prerequisites(self):
        compiler = shutil.which(os.environ.get("CC", "cc"))
        if not compiler:
            self.skipTest("C compiler required")
        manager = (PORT / "mod_manager.m").read_text(encoding="utf-8")
        states = between(manager, "typedef enum {\n    HeelLaunchUnknown", "static HeelLaunchStatus heelLaunchStatus;")
        gate = function(manager, "static HeelLaunchStatus HighHeelPrerequisite(")
        assets = function(manager, "static HeelLaunchStatus HighHeelAssetStatus(")
        program = "#include <assert.h>\n#include <stdbool.h>\n" + states + gate + assets + r'''
int main(void) {
    assert(HighHeelPrerequisite(false, false, false, true, true) == HeelLaunchOff);
    assert(HighHeelPrerequisite(true, true, false, true, true) == HeelLaunchSafeMode);
    assert(HighHeelPrerequisite(true, true, true, true, true) == HeelLaunchPluginList);
    assert(HighHeelPrerequisite(true, false, false, false, true) == HeelLaunchSkyUI);
    assert(HighHeelPrerequisite(true, false, false, true, false) == HeelLaunchHooks);
    assert(HighHeelPrerequisite(true, false, false, true, true) == HeelLaunchPluginMissing);
    assert(HighHeelAssetStatus(false, false) == HeelLaunchAssets);
    assert(HighHeelAssetStatus(true, false) == HeelLaunchSettings);
    assert(HighHeelAssetStatus(true, true) == HeelLaunchSetupFailed);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "test.c"
            binary = source.with_suffix(".exe" if os.name == "nt" else "")
            source.write_text(program, encoding="utf-8")
            subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", source, "-o", binary], check=True)
            subprocess.run([binary], check=True)

    def test_skyui_trial_is_decided_after_guest_binding_and_before_guest_execution(self):
        source = (PORT / "ios_entry.m").read_text(encoding="utf-8")
        order = [source.index(call) for call in (
            "if (pc_guest_open(", "skyrim_mods_prepare_game(", "skyrim_mobile_prepare_mods(",
            "publish_papyrusutil();", "skyrim_mods_start_dll_trial(papyrusutil_scope.settings != NULL)",
            "int result = skyrim_ios_runtime_main(",
        )]
        self.assertEqual(order, sorted(order))

    @unittest.skipUnless(sys.platform == "darwin", "real Foundation startup requires the Mac host")
    def test_only_successfully_published_skyui_activates_the_selected_profiles_trial(self):
        manager = (PORT / "mod_manager.m").read_text(encoding="utf-8")
        mobile = (PORT / "mobile_ui.m").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory(prefix="classic-skyui-") as tmp:
            root = Path(tmp)
            game_data = root / "Game/Data"
            game_data.mkdir(parents=True)
            header = struct.pack("<4sHfII", b"HEDR", 12, 1.7, 0, 0x800)
            (game_data / "sKyUI.EsP").write_bytes(
                struct.pack("<4sIIIIHH", b"TES4", len(header), 0, 0, 0, 43, 0) + header)
            (game_data / "SkyUI.bsa").write_bytes(bsa())
            scripts = game_data / "Scripts"
            scripts.mkdir()
            (scripts / "SKSE.pex").write_bytes(skse_pex())
            for name in ("UI", "UICallback", "Input", "StringUtil"):
                (scripts / f"{name}.pex").write_bytes(b"support marker")
            bad_scripts = root / "Packages/bad-skse/Data/Scripts"
            bad_scripts.mkdir(parents=True)
            (bad_scripts / "SKSE.pex").write_bytes(skse_pex(release=False))
            source = root / "trial.m"
            source.write_text(r'''
#import <Foundation/Foundation.h>
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "mod_plugins.h"
#include "mod_requirements.h"
#include "PcGuestSkseTrial.h"
static BOOL launchWithoutMods, launchPluginListFailed, launchHasPackages, healthyMarked;
static NSMutableDictionary *state, *launchSetup;
static NSString *activeProfile, *originalGameDirectory, *packagesPath;
static NSString *launchNotice, *profilePath, *modGamePath;
static NSString *testBase;
static NSArray<NSDictionary *> *launchPlugins, *modPlugins;
static NSArray<NSString *> *launchPackageIds;
static NSDictionary *frozenFeaturesProfile;
static int bridgeCalls, bridgeSelection, rejectSelection;
int pc_guest_select_classic_skse(int enabled) {
    ++bridgeCalls;
    bridgeSelection = enabled;
    return rejectSelection ? -1 : 0;
}
static NSString *T(NSString *english, NSString *japanese) { (void)japanese; return english; }
static NSString *StatePath(void) { return [profilePath stringByAppendingPathComponent:@"state.json"]; }
static NSString *LaunchPath(void) { return [profilePath stringByAppendingPathComponent:@"launch.json"]; }
static NSString *PackageDir(NSString *pid) { return [packagesPath stringByAppendingPathComponent:pid]; }
static NSDictionary *LoadPackage(NSString *pid) { (void)pid; return nil; }
static NSString *Base(void) { return testBase; }
static void EnsureState(void) { assert(state); }
/* Other MOD features have their own tests. Observe the startup handoff here. */
static void FreezeFeatures(NSDictionary *profile, NSString *game) {
    assert([game isEqualToString:modGamePath]);
    frozenFeaturesProfile = profile;
}
#define L T
''' + between(manager, "static id MutableJSON(", "static BOOL IsBenchmarkProfile(")
    + function(manager, "static BOOL ValidId(")
    + function(manager, "static NSString *ProfileDir(")
    + function(manager, "static NSMutableDictionary *CreateProfileFrom(")
    + function(manager, "BOOL skyrim_mods_select_benchmark_for_next_launch(")
    + function(manager, "static BOOL AnyOn(")
    + function(manager, "static NSArray<NSString *> *DataRootsFor(")
    + function(manager, "static SkyrimSkyUIRequirements SkyUIRequirementsFor(")
    + function(manager, "static NSString *SkyUIRequirementText(")
    + function(manager, "static BOOL SkyUITrialSelected(")
    + function(manager, "BOOL skyrim_mods_prepare_skyui_trial(")
    + "\n#define SKYRIM_IOS_MOD_HOOKS 1\n#define SKYRIM_IOS_CLASSIC_PAPYRUSUTIL 1\n"
    + r'''
enum { SKYRIM_FEATURE_PAPYRUSUTIL = 1, PC_GUEST_MOD_HOOK_VM_LIFECYCLE = 4 };
#include "mod_papyrus_calls.h"
static BOOL dllTrialPending, registrationDeferred, settingsRequested;
static SkyrimPapyrusLaunch papyrusLaunch;
static BOOL frozenEnabled, genericReady;
static unsigned selectedHooks;
static const char *skyrim_feature_key(unsigned f) { assert(f == SKYRIM_FEATURE_PAPYRUSUTIL); return "papyrusutil"; }
static int skyrim_mods_feature_enabled(unsigned f) { assert(f == SKYRIM_FEATURE_PAPYRUSUTIL); return frozenEnabled; }
static unsigned pc_guest_mod_hooks_selected(void) { return selectedHooks; }
static BOOL PlanDllTrial(NSDictionary *profile, NSString *view) { (void)profile; (void)view; return genericReady; }
static BOOL SKStartDllTrial(BOOL hooks) { return hooks && genericReady; }
int pc_guest_select_classic_dll_only(void) { return pc_guest_select_classic_skse(2); }
'''
    + function(manager, "static BOOL FeatureSelected(")
    + function(manager, "static BOOL SettingsLaunchAllowed(")
    + function(manager, "BOOL skyrim_mods_start_dll_trial(")
    + function(manager, "BOOL skyrim_mods_prepare_skyui_trial(").replace("skyrim_mods_prepare_skyui_trial", "prepareForPlay")
    + function(manager, "static void RestoreLastGoodSetup(")
    + "#undef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL\n#undef SKYRIM_IOS_MOD_HOOKS\n"
    + between(manager, "BOOL skyrim_mods_manages_plugins(", "static NSArray<NSDictionary *> *PluginChoiceSnapshot(")
    + function(manager, "void skyrim_mods_frame(")
    + between(mobile, "typedef enum {\n    SKModNoticeNone,", "\n\n/* Keep the launch finding") + "\n"
    + between(mobile, "static int readPluginHeader(", "static NSString *modStateText(") + r'''
@interface TrialSwitch : NSObject
@property(nonatomic) BOOL on;
@end
@implementation TrialSwitch @end
#define UISwitch TrialSwitch
@interface TrialHub : NSObject
@property(nonatomic, readonly) TrialHub *tableView;
@property(nonatomic, copy) NSString *shownProfileID;
@property(nonatomic) unsigned reloadCount;
- (void)reload;
- (void)reloadData;
- (void)highHeelTrialToggled:(UISwitch *)toggle;
- (void)skyuiTrialToggled:(UISwitch *)toggle;
- (void)dllTrialToggled:(UISwitch *)toggle;
@end
static NSString *shownNotice;
static void skyrim_mobile_show_notice(NSString *message) { shownNotice = message; }
''' + function(manager, "static BOOL SaveProfileToggle(") + r'''
@implementation TrialHub
- (TrialHub *)tableView { return self; }
- (void)reload { ++_reloadCount; }
- (void)reloadData {}
''' + function(manager, "- (void)highHeelTrialToggled:")
    + function(manager, "- (void)dllTrialToggled:")
    + function(manager, "- (void)skyuiTrialToggled:") + r'''
@end

static void start(NSString *game, int expected) {
    launchPluginListFailed = NO;
    healthyMarked = NO;
    assert(WriteJSON(@{@"healthy":@NO}, LaunchPath()));
    launchSetup = [@{@"packages":@[], @"plugins":launchPlugins} mutableCopy];
    launchNotice = nil;
    frozenFeaturesProfile = nil;
    int before = bridgeCalls;
    assert(skyrim_mobile_prepare_mods(game.fileSystemRepresentation));
    assert(bridgeCalls == before + 1 && bridgeSelection == expected);
    assert(SkyUITrialSelected(launchSetup) == expected);
    assert(frozenFeaturesProfile == RunningProfile());
}

int main(int argc, char **argv) { @autoreleasepool {
    assert(argc == 2);
    NSString *root = [NSString stringWithUTF8String:argv[1]];
    testBase = root;
    NSString *game = [root stringByAppendingPathComponent:@"Game"];
    originalGameDirectory = game;
    packagesPath = [root stringByAppendingPathComponent:@"Packages"];
    launchPackageIds = @[];
    profilePath = [root stringByAppendingPathComponent:@"Profile"];
    NSString *folder = [profilePath stringByAppendingPathComponent:@"Documents/Skyrim"];
    NSString *list = [folder stringByAppendingPathComponent:@"plugins.txt"];
    NSFileManager *fm = NSFileManager.defaultManager;
    assert([fm createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:NULL]);
    NSData *original = [@"Skyrim.esm\r\n" dataUsingEncoding:NSUTF8StringEncoding];
    assert([original writeToFile:list options:0 error:NULL]);
    launchPlugins = @[@{@"name":@"SkyUI.esp", @"on":@YES}];

    NSMutableDictionary *running = [@{@"id":@"default"} mutableCopy];
    NSMutableDictionary *other = [@{@"id":@"second"} mutableCopy];
    for (NSNumber *enabled in @[@NO, @YES]) {
        state = [@{@"profiles":[NSMutableArray arrayWithObject:running], @"next":@"default"} mutableCopy];
        activeProfile = @"default";
        running[@"highHeelPlayerTrial"] = enabled;
        assert(skyrim_mods_select_benchmark_for_next_launch());
        NSMutableDictionary *benchmark = SelectedProfile();
        assert([benchmark[@"highHeelPlayerTrial"] isEqual:enabled]);
        running[@"highHeelPlayerTrial"] = nil;
        assert(skyrim_mods_select_benchmark_for_next_launch() && SelectedProfile() == benchmark);
        assert([benchmark[@"highHeelPlayerTrial"] isEqual:enabled]);
    }
    state = [@{@"profiles":@[running, other], @"next":@"second"} mutableCopy];
    activeProfile = @"default";
    TrialHub *hub = [TrialHub new];
    TrialSwitch *toggle = [TrialSwitch new];
    assert(!SkyUITrialSelected(running) && !SkyUITrialSelected(other));
    assert(!running[@"highHeelPlayerTrial"] && !other[@"highHeelPlayerTrial"]);
    toggle.on = YES;
    hub.shownProfileID = @"default"; // The selected profile changed after the switch was displayed.
    [hub highHeelTrialToggled:toggle];
    assert(hub.reloadCount == 1 && !running[@"highHeelPlayerTrial"] && !other[@"highHeelPlayerTrial"]);
    hub.shownProfileID = @"second";
    assert(!running[@"scalarDllTrial"] && !other[@"scalarDllTrial"]);
    [hub dllTrialToggled:toggle];
    assert([other[@"scalarDllTrial"] isEqual:@YES] && !running[@"scalarDllTrial"]);
    [hub highHeelTrialToggled:toggle];
    assert([other[@"highHeelPlayerTrial"] isEqual:@YES] && !running[@"highHeelPlayerTrial"]);
    [hub skyuiTrialToggled:toggle];
    assert(SkyUITrialSelected(other) && !SkyUITrialSelected(running) && shownNotice.length);
    assert(!bridgeCalls && ![fm fileExistsAtPath:[profilePath stringByAppendingPathComponent:@".skyrimios-plugin-baseline-v1"]]);
    NSArray *savedProfiles = MutableJSON([NSData dataWithContentsOfFile:StatePath()])[@"profiles"];
    assert(!SkyUITrialSelected(savedProfiles[0]) && SkyUITrialSelected(savedProfiles[1]));
    assert(!savedProfiles[0][@"highHeelPlayerTrial"] && [savedProfiles[1][@"highHeelPlayerTrial"] isEqual:@YES]);
    assert(!savedProfiles[0][@"scalarDllTrial"] && [savedProfiles[1][@"scalarDllTrial"] isEqual:@YES]);
    assert([fm removeItemAtPath:StatePath() error:NULL]);
    assert([fm createDirectoryAtPath:StatePath() withIntermediateDirectories:NO attributes:nil error:NULL]);
    toggle.on = NO;
    [hub highHeelTrialToggled:toggle];
    assert(toggle.on && [other[@"highHeelPlayerTrial"] isEqual:@YES] && [shownNotice containsString:@"Could not save"]);
    toggle.on = NO;
    [hub skyuiTrialToggled:toggle];
    assert(toggle.on && SkyUITrialSelected(other) && [shownNotice containsString:@"Could not save"]);
    toggle.on = NO;
    [hub dllTrialToggled:toggle];
    assert(toggle.on && [other[@"scalarDllTrial"] isEqual:@YES] && [shownNotice containsString:@"Could not save"]);
    assert([fm removeItemAtPath:StatePath() error:NULL]);
    start(game, 0);
    activeProfile = @"second";
    start(game, 1);
    assert(!launchNotice && SkyUIRequirementsFor(launchPackageIds).status == SKYRIM_SKYUI_REQ_OK);
    launchPackageIds = @[@"bad-skse"];
    start(game, 1);
    assert([launchNotice containsString:@"Scripts/SKSE.pex is not the SKSE 1.7.3 script."]);
    assert(SkyUIRequirementsFor(launchPackageIds).status != SKYRIM_SKYUI_REQ_OK);
    launchPackageIds = @[];
    toggle.on = NO;
    [hub skyuiTrialToggled:toggle];
    int before = bridgeCalls;
    assert(scanModPlugins(NO, NULL));
    assert(bridgeCalls == before && bridgeSelection == 1);
    start(game, 0);
    activeProfile = @"default";
    state[@"next"] = activeProfile;
    toggle.on = YES;
    [hub skyuiTrialToggled:toggle];
    start(game, 1);
    NSString *published = [NSString stringWithContentsOfFile:list encoding:NSUTF8StringEncoding error:NULL];
    assert([published containsString:@"sKyUI.EsP"]);
    launchSetup[@"highHeelPlayerTrial"] = @YES; // Model the selection handed back by FreezeFeatures.
    launchSetup[@"scalarDllTrial"] = @YES;
    skyrim_mods_frame(1800);
    NSDictionary *knownGood = running[@"lastGood"];
    assert(SkyUITrialSelected(knownGood));
    [running removeObjectForKey:@"skyuiTrial"];
    RestoreLastGoodSetup(running);
    assert(SkyUITrialSelected(running) && [running[@"highHeelPlayerTrial"] isEqual:@YES]);
    assert([running[@"scalarDllTrial"] isEqual:@YES]);

    // Safe mode keeps the preference for a future launch and restores the list.
    launchWithoutMods = YES;
    start(game, 0);
    assert(SkyUITrialSelected(running));
    assert([[NSData dataWithContentsOfFile:list] isEqualToData:original]);
    launchWithoutMods = NO;

    // An active data-only package can explicitly disable a baseline DLC.
    // The empty/vanilla setup and safe mode keep its unmanaged list.
    NSString *dawnguard = [game stringByAppendingPathComponent:@"Data/Dawnguard.esm"];
    assert([fm copyItemAtPath:[game stringByAppendingPathComponent:@"Data/sKyUI.EsP"] toPath:dawnguard error:NULL]);
    NSData *dlcList = [@"# original\r\nDawnguard.esm\r\n" dataUsingEncoding:NSUTF8StringEncoding];
    assert([dlcList writeToFile:list options:0 error:NULL]);
    launchPlugins = @[@{@"name":@"DAWNGUARD.esm", @"on":@NO}];
    assert(!skyrim_mods_manages_plugins());
    launchHasPackages = YES;
    assert(skyrim_mods_manages_plugins());
    start(game, 0);
    assert([[NSString stringWithContentsOfFile:list encoding:NSUTF8StringEncoding error:NULL]
            hasSuffix:@"\r\nSkyrim.esm\r\nUpdate.esm\r\n"]);
    launchWithoutMods = YES;
    start(game, 0);
    assert([[NSData dataWithContentsOfFile:list] isEqual:dlcList]);
    launchHasPackages = launchWithoutMods = NO;
    launchPlugins = @[@{@"name":@"SkyUI.esp", @"on":@YES}];
    assert([fm removeItemAtPath:dawnguard error:NULL]);

    // A previous list or a failed write must never activate the trial.
    assert([fm removeItemAtPath:list error:NULL]);
    assert([fm createDirectoryAtPath:list withIntermediateDirectories:NO attributes:nil error:NULL]);
    start(game, 0);
    assert(SkyUITrialSelected(running) && launchNotice.length);
    assert(launchPluginListFailed);
    skyrim_mods_frame(1800);
    assert(running[@"lastGood"] == knownGood);
    assert([MutableJSON([NSData dataWithContentsOfFile:LaunchPath()])[@"healthy"] boolValue]);
    assert([fm removeItemAtPath:list error:NULL]);

    NSString *plugin = [game stringByAppendingPathComponent:@"Data/sKyUI.EsP"];
    NSData *valid = [NSData dataWithContentsOfFile:plugin];
    assert(valid.length && [[@"broken" dataUsingEncoding:NSUTF8StringEncoding] writeToFile:plugin options:0 error:NULL]);
    start(game, 0); // The invalid but enabled file never enters the published order.
    assert([valid writeToFile:plugin options:0 error:NULL]);
    rejectSelection = 1;
    int callsBeforeFailure = bridgeCalls;
    launchSetup = [NSMutableDictionary dictionary];
    frozenFeaturesProfile = nil;
    assert(!skyrim_mobile_prepare_mods(game.fileSystemRepresentation));
    assert(bridgeCalls == callsBeforeFailure + 1 && !SkyUITrialSelected(launchSetup) && !frozenFeaturesProfile);
    rejectSelection = 0;
    launchPlugins = @[@{@"name":@"SkyUI.esp", @"on":@NO}];
    start(game, 0);
    launchPlugins = @[@{@"name":@"SkyUI.esp", @"on":@YES}];
    assert([fm removeItemAtPath:plugin error:NULL]);
    start(game, 0);
    assert(![fm fileExistsAtPath:list]);

    // A healthy setup from an earlier build had no trial keys.
    running[@"lastGood"] = @{@"packages":@[], @"plugins":@[]};
    RestoreLastGoodSetup(running);
    assert(!SkyUITrialSelected(running) && !running[@"highHeelPlayerTrial"]);
    assert(!running[@"scalarDllTrial"] && [other[@"scalarDllTrial"] isEqual:@YES]);
    assert([other[@"highHeelPlayerTrial"] isEqual:@YES]);

    // Stage settings only in the opted-in running named profile with a verified
    // frozen feature and the selected lifecycle hook. No menu replacement.
    NSString *named = [NSUUID UUID].UUIDString;
    running[@"id"] = named;
    state[@"next"] = activeProfile = named;
    running[@"features"] = @{@"papyrusutil":@YES};
    launchPackageIds = @[named];
    launchPluginListFailed = launchWithoutMods = NO;
    selectedHooks = PC_GUEST_MOD_HOOK_VM_LIFECYCLE;
    frozenEnabled = YES;
    launchSetup = [NSMutableDictionary dictionary];
    int baseline = bridgeCalls;
    assert(prepareForPlay(NO, game) && bridgeCalls == baseline && !SettingsLaunchAllowed());
    launchSetup[@"features"] = running[@"features"];
    assert(SettingsLaunchAllowed());
    activeProfile = @"default"; assert(!SettingsLaunchAllowed());
    activeProfile = [NSUUID UUID].UUIDString; assert(!SettingsLaunchAllowed());
    activeProfile = named;
    launchWithoutMods = YES; assert(!SettingsLaunchAllowed()); launchWithoutMods = NO;
    launchPluginListFailed = YES; assert(!SettingsLaunchAllowed()); launchPluginListFailed = NO;
    frozenEnabled = NO; assert(!SettingsLaunchAllowed()); frozenEnabled = YES;
    selectedHooks = 0; assert(!SettingsLaunchAllowed()); selectedHooks = PC_GUEST_MOD_HOOK_VM_LIFECYCLE;
    launchPackageIds = @[]; assert(!SettingsLaunchAllowed()); launchPackageIds = @[named];
    assert(skyrim_mods_start_dll_trial(YES) && papyrusLaunch.settings_ready && bridgeSelection == 2 && bridgeCalls == baseline + 1);
    assert(!SkyUITrialSelected(launchSetup));
    assert(prepareForPlay(NO, game) && skyrim_mods_start_dll_trial(NO) && !papyrusLaunch.settings_ready && bridgeSelection == 0);
    genericReady = YES;
    assert(prepareForPlay(NO, game) && skyrim_mods_start_dll_trial(NO) && bridgeSelection == 2);
    running[@"skyuiTrial"] = @YES;
    baseline = bridgeCalls;
    assert(prepareForPlay(YES, game) && skyrim_mods_start_dll_trial(YES) && bridgeSelection == 1 && bridgeCalls == baseline + 1);
    running[@"features"] = nil;
    assert(prepareForPlay(NO, game) && !SettingsLaunchAllowed());
    rejectSelection = 1;
    assert(!skyrim_mods_start_dll_trial(NO));
    puts("Classic SkyUI trial startup and recovery PASS");
} }
''', encoding="utf-8")
            flags = ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(PORT), "-I", str(VM),
                     "-I", str(ROOT / "ios/private-abi")]
            objects = []
            for c_source in (PORT / "mod_plugins.c", PORT / "mod_requirements.c", PORT / "mod_analyze.c",
                             VM / "classic_pex.c"):
                obj = root / f"{c_source.stem}.o"
                subprocess.run(["clang", *flags, "-c", str(c_source), "-o", str(obj)], check=True, timeout=60)
                objects.append(str(obj))
            binary = root / "trial"
            subprocess.run(["clang", *flags, "-DSKYRIM_IOS_CLASSIC_SKSE=1", "-fobjc-arc", str(source),
                            *objects, "-framework", "Foundation", "-o", str(binary)],
                           check=True, timeout=60)
            result = subprocess.run([str(binary), str(root)], check=True, text=True,
                                    capture_output=True, timeout=15)
            self.assertIn("Classic SkyUI trial startup and recovery PASS", result.stdout)

    @unittest.skipUnless(sys.platform == "darwin", "Foundation DLL selection requires the Mac host")
    def test_dll_selection_and_script_ownership(self):
        with tempfile.TemporaryDirectory(prefix="classic-dll-ui-") as tmp:
            root = Path(tmp).resolve()
            for name, value in {
                "early/SKSE/Plugins/Sample.dll": b"hidden",
                "early/SKSE/Plugins/First.dll": b"1",
                "late/skse/plugins/sample.DLL": b"2",
                "view/Data/SKSE/Plugins/sample.DLL": b"2",
                "view/Data/SKSE/Plugins/First.dll": b"1",
                "late/skse/plugins/replaced.dll": b"3",
                "view/Data/SKSE/Plugins/replaced.dll": b"4",
                "late/skse/plugins/StorageUtil.dll": b"reserved",
                "early/Scripts/Shared.pex": b"x",
                "late/scripts/Shared.pex": b"x",
                "view/Data/Scripts/Shared.pex": b"x",
                "late/scripts/Changed.pex": b"y",
                "view/Data/Scripts/Changed.pex": b"z",
            }.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(value)
            (root / "late/skse/plugins/Link.dll").symlink_to(root / "early/SKSE/Plugins/First.dll")
            source = root / "selection.m"
            source.write_text(r'''
#import "mod_dll_trial.h"
#import "ui_language.h"
#include "classic_dll.h"
#include <assert.h>
SKUILanguage SKCurrentUILanguage(void) { return SKUIEnglish; }
NSString *SKUIString(SKUILanguage lang, NSString *en, NSString *ja) { (void)lang; (void)ja; return en; }
static unsigned attempts;
SkyrimDllReport skyrim_classic_dll_prepare(const void *dll, size_t size, const char *name,
                                          SkyrimDllReadScript read, void *ctx) {
    (void)name;
    ++attempts;
    assert(size == 1);
    const void *bytes;
    size_t n;
    assert(!read(ctx, "../Escape", &bytes, &n));
    assert(!read(ctx, "Changed", &bytes, &n));
    bool match = read(ctx, "sHaReD", &bytes, &n);
    if (*(const char *)dll == '2') {
        assert(match && n == 1 && *(const char *)bytes == 'x');
        return (SkyrimDllReport){.status = SKYRIM_DLL_READY};
    }
    assert(!match);
    return (SkyrimDllReport){.status = SKYRIM_DLL_NO_MATCH};
}
static SkyrimDllReport current = {.status = SKYRIM_DLL_LINKED, .functions = 1, .calls = 2, .deferred = 3};
SkyrimDllReport skyrim_classic_dll_status(unsigned slot) {
    assert(!slot);
    return current;
}
int main(int argc, char **argv) { @autoreleasepool {
    assert(argc == 2);
    NSString *root = @(argv[1]);
    NSArray *roots = @[[root stringByAppendingPathComponent:@"early"], [root stringByAppendingPathComponent:@"late"]];
    NSString *view = [root stringByAppendingPathComponent:@"view"];
    assert([SKDllTrialResults().firstObject containsString:@"Off"]);
    assert(!SKPlanDllTrial(nil, view));
    assert(SKPlanDllTrial(roots, view) && !SKStartDllTrial(NO) && !attempts);
    assert(SKPlanDllTrial(roots, view) && SKStartDllTrial(YES) && attempts == 2);
    NSString *result = [SKDllTrialResults() componentsJoinedByString:@"\n"];
    for (NSString *token in @[@"Conflicting", @"Reserved", @"Failed", @"No matching", @"Submitted", @"Calls 2",
                              @"Partial support", @"Unavailable imported functions · 3"])
        assert([result containsString:token]);
    current = (SkyrimDllReport){.status = SKYRIM_DLL_FAILED, .reason = SKYRIM_DLL_REASON_CALLED_IMPORT,
        .deferred = 3, .missing_library = "sample.dll", .missing_symbol = "Example", .errors = 1};
    result = [SKDllTrialResults() componentsJoinedByString:@"\n"];
    assert([result containsString:@"Stopped when"] && [result containsString:@"sample.dll · Example"]);
    assert([result containsString:@"Errors 1"] && ![result containsString:@"Partial support"]);
    current = (SkyrimDllReport){.status = SKYRIM_DLL_UNSUPPORTED, .reason = SKYRIM_DLL_REASON_INTERFACE, .interface_id = 5};
    assert([[SKDllTrialResults() componentsJoinedByString:@"\n"] containsString:@"SKSE interface · ID 5"]);
    current = (SkyrimDllReport){.status = SKYRIM_DLL_FAILED, .reason = SKYRIM_DLL_REASON_EXECUTION};
    assert([[SKDllTrialResults() componentsJoinedByString:@"\n"] containsString:@"unexpected error"]);
} }
''', encoding="utf-8")
            flags = ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(PORT), "-I", str(VM)]
            objects = []
            for path in (PORT / "mod_plugins.c", VM / "probe_asset_file.c"):
                obj = root / f"{path.stem}.o"
                subprocess.run(["clang", *flags, "-c", str(path), "-o", str(obj)], check=True, timeout=60)
                objects.append(str(obj))
            binary = root / "selection"
            subprocess.run(["clang", *flags, "-fobjc-arc", str(source), str(PORT / "mod_dll_trial.m"),
                            *objects, "-framework", "Foundation", "-o", str(binary)], check=True, timeout=60)
            subprocess.run([str(binary), str(root)], check=True, timeout=15)
