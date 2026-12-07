/* SPDX-License-Identifier: GPL-3.0-only
 * MOD packages, profiles, launch view, safe mode and sharing.
 *
 * Layout under Application Support/SkyrimIOS:
 *   Mods/<id>/Data/...        immutable imported package files
 *   Mods/<id>/EnbPreset/...   host-only ENB preset assets
 *   Mods/<id>/package.json    name, source, digest, plugins, reports
 *   Profile/                  default runtime profile (existing saves)
 *   Profiles/<id>/            other runtime profiles (own saves and INIs)
 *   Views/<profile>/          launch view: clone of the game + packages
 *   mods-state.json           profiles, selections, safe-mode flags
 *   launch.json               last launch record for safe mode
 * No game-memory hooks; the guest only sees a different game folder. */
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <objc/runtime.h>
#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <sys/stat.h>
#include <strings.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "mobile_ui.h"
#include "mod_manager.h"
#include "game_language.h"
#import "ui_language.h"
#include "copy_pair.h"
#include "mod_save_transfer.h"
#include "save_paths.h"
#ifdef SKYRIM_IOS_CLASSIC_SKSE
#include "PcGuestSkseTrial.h"
#include "inspect.h"
#include "mod_requirements.h"
#include "mod_features.h"
#include "mod_hdt_xml.h"
#include "mod_ece_slot.h"
#include "mod_ece_save_slot.h"
#import "mod_ece_editor.h"
#ifdef SKYRIM_IOS_ENB
#include "enb_preset.h"
#include "enb_color_lut.h"
#endif
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
#include "mod_ece_profile.h"
#include "mod_ece_race.h"
#import "mod_ece_named_editor.h"
#include "ece_slot_vertices.h"
#include "PcGuestModHooksABI.h"
#include "mod_ece_live.h"
#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
#include "mod_ece_head_export.h"
#endif
#include "mod_ece_trial.h"
#include "ece_nose_edit.h"
#endif
#ifdef SKYRIM_TEST_RACEMENU_UI
#include "mod_racemenu_preset.h"
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
#include "PcGuestModHooksABI.h"
#include "classic_vm_epoch.h"
#include "mod_camera_host.h"
#include "mod_ece_tri_host.h"
#include "mod_fuz.h"
#include "mod_fuz_host.h"
#include "mod_hook_selection.h"
#include "mod_loading_menu_host.h"
#include "mod_menu_focus_host.h"
#include "mod_racemenu_preset.h"
#include "mod_save_host.h"
#include "highheel_identity.h"
#include "mod_highheel_class_host.h"
#include "mod_highheel_effect_host.h"
#include "mod_highheel_pex_host.h"
#include "mod_highheel_scene_host.h"
#include "probe_asset_file.h"
#ifdef SKYRIM_IOS_SKYUI_DENSITY
#include "skyui_density.h"
#endif
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
#import "mod_dll_trial.h"
#include "mod_papyrus_calls.h"
#include "classic_papyrus_status.h"
#include "classic_dll.h"
#include "mod_highheel_scene_requests.h"
static BOOL dllTrialPending;
static BOOL registrationDeferred, settingsRequested;
static SkyrimPapyrusLaunch papyrusLaunch;
#endif
/* classic_skse_control.h, in the staged skse_system.c */
void skyrim_classic_control_form_deleted(struct CPU *cpu, uint32_t vm, uint64_t handle);
#endif
#endif
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
#include "mod_dll_probe.h"
#endif
#include "mod_archive.h"
#include "mod_deploy.h"
#include "mod_plugins.h"
#include "mod_file_generation.h"
#include "mod_analyze.h"
#include "mod_optimize.h"
#include "mod_install.h"
#include "mesh_pack.h"
#include "mesh_opt_core.h"
#include "bsa_classic.h"
#include <limits.h>
#include <unistd.h>
#ifdef SKYRIM_HAVE_LIBARCHIVE
#include "mod_libarchive.h"
#endif

static NSString *T(NSString *english, NSString *japanese) {
    return SKUIString(SKCurrentUILanguage(), english, japanese);
}

/* ---- paths and state --------------------------------------------------- */
static NSString *Base(void) {
    static NSString *base;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSURL *support = [NSFileManager.defaultManager URLsForDirectory:NSApplicationSupportDirectory inDomains:NSUserDomainMask].firstObject;
        base = [support URLByAppendingPathComponent:@"SkyrimIOS" isDirectory:YES].path;
    });
    return base;
}
static NSString *ModsDir(void) { return [Base() stringByAppendingPathComponent:@"Mods"]; }
static BOOL ValidId(NSString *pid) {
    return [pid isKindOfClass:NSString.class] && pid.length == 36 && [[NSUUID alloc] initWithUUIDString:pid] != nil;
}
static NSString *PackageDir(NSString *pid) { return ValidId(pid) ? [ModsDir() stringByAppendingPathComponent:pid] : nil; }
static NSString *StatePath(void) { return [Base() stringByAppendingPathComponent:@"mods-state.json"]; }
static NSString *LaunchPath(void) { return [Base() stringByAppendingPathComponent:@"launch.json"]; }
static NSString *CanonicalSupportPath(NSString *path);

static NSMutableDictionary *state;          /* main thread only */
static NSString *activeProfile;             /* this launch */
static NSString *originalGameDirectory;     /* set at launch, before the installer is available */
static NSString *launchNotice;
static BOOL launchWithoutMods, healthyMarked;
static NSArray<NSDictionary *> *launchPlugins;
static NSArray<NSString *> *launchPackageIds; /* conflict owner order for the running view */
#ifdef SKYRIM_IOS_ENB
static NSArray<NSString *> *launchEnbPackageIds; /* selected package order, including host-only presets */
#endif
static NSMutableDictionary *launchSetup;
static BOOL launchHasPackages, launchPluginListFailed;

static id MutableJSON(NSData *data) {
    if (!data) return nil;
    return [NSJSONSerialization JSONObjectWithData:data options:NSJSONReadingMutableContainers error:NULL];
}
static BOOL WriteJSON(id object, NSString *path) {
    NSData *data = [NSJSONSerialization dataWithJSONObject:object options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys error:NULL];
    return data && [data writeToFile:path options:NSDataWritingAtomic error:NULL];
}
static BOOL SaveState(void) { return state && WriteJSON(state, StatePath()); }
static NSMutableArray<NSMutableDictionary *> *Profiles(void) { return state[@"profiles"]; }
static NSMutableDictionary *ProfileById(NSString *pid) {
    for (NSMutableDictionary *p in Profiles()) if ([p[@"id"] isEqual:pid]) return p;
    return nil;
}
static NSMutableDictionary *SelectedProfile(void) { return ProfileById(state[@"next"]) ?: Profiles().firstObject; }
static NSMutableDictionary *RunningProfile(void) { return ProfileById(activeProfile) ?: SelectedProfile(); }
static BOOL IsBenchmarkProfile(NSString *pid) {
    return ValidId(pid) && [pid isEqual:state[@"benchmarkProfile"]];
}
static NSString *ProfileName(NSDictionary *profile) {
    if ([profile[@"id"] isEqual:@"default"]) return T(@"Default", @"標準");
    if (IsBenchmarkProfile(profile[@"id"])) return T(@"Benchmark", @"ベンチマーク");
    id name = profile[@"name"];
    return [name isKindOfClass:NSString.class] && [name length] ? name : T(@"Profile", @"プロファイル");
}
static NSString *ProfileDir(NSDictionary *p) {
    NSString *pid = p[@"id"];
    if ([pid isEqual:@"default"]) return [Base() stringByAppendingPathComponent:@"Profile"];
    return ValidId(pid) ? [[Base() stringByAppendingPathComponent:@"Profiles"] stringByAppendingPathComponent:pid] : nil;
}

/* Published packages are immutable, so their package.json is read once and
 * kept; publishing or deleting a package clears the cache. Any thread. */
static NSMutableDictionary *packageCache;
static NSArray *installedCache;
static uint64_t packageGeneration;
static NSObject *PackageLock(void) {
    static NSObject *lock;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ lock = [NSObject new]; packageCache = [NSMutableDictionary dictionary]; });
    return lock;
}
static void InvalidatePackages(void) {
    @synchronized (PackageLock()) {
        ++packageGeneration;
        [packageCache removeAllObjects];
        installedCache = nil;
    }
}
static NSMutableDictionary *LoadPackage(NSString *pid) {
    if (!ValidId(pid)) return nil;
    for (;;) {
        uint64_t generation;
        @synchronized (PackageLock()) {
            id cached = packageCache[pid];
            if (cached) return cached == NSNull.null ? nil : cached;
            generation = packageGeneration;
        }
        NSMutableDictionary *p = MutableJSON([NSData dataWithContentsOfFile:[PackageDir(pid) stringByAppendingPathComponent:@"package.json"]]);
        if (![p isKindOfClass:NSMutableDictionary.class] || ![p[@"id"] isEqual:pid]) p = nil;
        @synchronized (PackageLock()) {
            if (generation != packageGeneration) continue;
            packageCache[pid] = p ?: (id)NSNull.null;
            return p;
        }
    }
}
static NSArray<NSMutableDictionary *> *InstalledPackages(void) {
    for (;;) {
        uint64_t generation;
        @synchronized (PackageLock()) {
            if (installedCache) return installedCache;
            generation = packageGeneration;
        }
        NSMutableArray *out = [NSMutableArray array];
        for (NSString *name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:ModsDir() error:NULL]) {
            if ([name hasPrefix:@"."]) continue;
            NSMutableDictionary *p = LoadPackage(name);
            if (p) [out addObject:p];
        }
        NSArray *snapshot = [out copy];
        @synchronized (PackageLock()) {
            if (generation != packageGeneration) continue;
            if (!installedCache) installedCache = snapshot;
            return installedCache;
        }
    }
}

static void EnsureState(void) {
    if (state) return;
    NSFileManager *fm = NSFileManager.defaultManager;
    state = MutableJSON([NSData dataWithContentsOfFile:StatePath()]);
    if (![state isKindOfClass:NSMutableDictionary.class] || ![state[@"profiles"] isKindOfClass:NSMutableArray.class]) {
        /* First run: the existing profile and saves become "Default". Plugin
         * choices from the plugin-only version are carried over. */
        NSMutableArray *plugins = [NSMutableArray array];
        id old = [NSUserDefaults.standardUserDefaults arrayForKey:@"mods-v1"];
        if ([old isKindOfClass:NSArray.class]) for (id row in old)
            if ([row isKindOfClass:NSDictionary.class] && [row[@"name"] isKindOfClass:NSString.class])
                [plugins addObject:[@{@"name":row[@"name"], @"on":@([row[@"on"] boolValue])} mutableCopy]];
        state = [@{@"version":@1, @"next":@"default", @"profiles":[@[[@{@"id":@"default", @"name":@"Default",
            @"dir":@"Profile", @"packages":[NSMutableArray array], @"plugins":plugins} mutableCopy]] mutableCopy]} mutableCopy];
    }
    NSMutableArray *validProfiles = [NSMutableArray array];
    for (id p in Profiles())
        if ([p isKindOfClass:NSMutableDictionary.class] && ProfileDir(p) &&
            [p[@"plugins"] isKindOfClass:NSMutableArray.class] && [p[@"packages"] isKindOfClass:NSMutableArray.class])
            [validProfiles addObject:p];
    state[@"profiles"] = validProfiles;
    if (!ProfileById(@"default")) [validProfiles insertObject:[@{@"id":@"default", @"name":@"Default", @"dir":@"Profile",
        @"packages":[NSMutableArray array], @"plugins":[NSMutableArray array]} mutableCopy] atIndex:0];
    /* Drop selections whose package no longer exists. */
    for (NSMutableDictionary *p in Profiles()) {
        NSMutableArray *keep = [NSMutableArray array];
        for (id row in p[@"packages"])
            if ([row isKindOfClass:NSMutableDictionary.class] && ValidId(row[@"id"]) &&
                [fm fileExistsAtPath:[PackageDir(row[@"id"]) stringByAppendingPathComponent:@"package.json"]]) [keep addObject:row];
        p[@"packages"] = keep;
    }
}

static NSMutableDictionary *CreateProfileFrom(NSDictionary *source, NSString *name) {
    NSString *pid = NSUUID.UUID.UUIDString;
    NSString *relative = [@"Profiles" stringByAppendingPathComponent:pid];
    NSString *root = [Base() stringByAppendingPathComponent:relative];
    NSFileManager *fm = NSFileManager.defaultManager;
    if (![fm createDirectoryAtPath:root.stringByDeletingLastPathComponent
        withIntermediateDirectories:YES attributes:nil error:NULL]) return nil;
    if (mkdir(root.fileSystemRepresentation, 0700)) return nil;

    NSString *settings = @"Documents/My Games/Skyrim";
    NSString *destination = [root stringByAppendingPathComponent:settings];
    NSString *origin = [ProfileDir(source) stringByAppendingPathComponent:settings];
    NSError *listError = nil;
    NSArray<NSString *> *files = [fm contentsOfDirectoryAtPath:origin error:&listError];
    BOOL absent = [listError.domain isEqualToString:NSCocoaErrorDomain] &&
        (listError.code == NSFileReadNoSuchFileError || listError.code == NSFileNoSuchFileError);
    BOOL ready = (files != nil || absent) && [fm createDirectoryAtPath:destination
        withIntermediateDirectories:YES attributes:nil error:NULL];
    for (NSString *file in files) {
        if (!ready) break;
        if (![file.pathExtension.lowercaseString isEqualToString:@"ini"]) continue;
        NSString *input = [origin stringByAppendingPathComponent:file];
        NSDictionary *attributes = [fm attributesOfItemAtPath:input error:NULL];
        ready = [attributes[NSFileType] isEqualToString:NSFileTypeRegular] &&
            [fm copyItemAtPath:input toPath:[destination stringByAppendingPathComponent:file] error:NULL];
    }
    if (!ready) {
        [fm removeItemAtPath:root error:NULL];
        return nil;
    }

    NSMutableArray *packages = [NSMutableArray array], *plugins = [NSMutableArray array];
    for (NSDictionary *row in source[@"packages"])
        if ([row isKindOfClass:NSDictionary.class]) [packages addObject:[row mutableCopy]];
    for (NSDictionary *row in source[@"plugins"])
        if ([row isKindOfClass:NSDictionary.class]) [plugins addObject:[row mutableCopy]];
    NSMutableDictionary *profile = [@{@"id":pid, @"name":name, @"dir":relative, @"packages":packages, @"plugins":plugins} mutableCopy];
    if ([source[@"meshoptMerge"] isKindOfClass:NSNumber.class]) profile[@"meshoptMerge"] = source[@"meshoptMerge"];
#ifdef SKYRIM_IOS_ENB
    if ([source[@"enbColorLut"] isKindOfClass:NSDictionary.class]) profile[@"enbColorLut"] = [source[@"enbColorLut"] copy];
#endif
    return profile;
}

#if defined(SKYRIM_IOS_ECE_PRESET_EDIT) || defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI)
static int OpenEceProfileDirectory(NSString *directory);
#endif
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
static BOOL EceTrialProfile(NSDictionary *p) {
    return ValidId(p[@"id"]) && [p[@"eceTrialId"] isEqual:p[@"id"]];
}
static BOOL EceTrialUsable(NSDictionary *p) {
    if (!EceTrialProfile(p)) return NO;
    NSString *path=CanonicalSupportPath(ProfileDir(p));
    int fd=path ? OpenEceProfileDirectory(path) : -1;
    BOOL clear=skyrim_ece_trial_clear(fd);
    if (fd>=0) close(fd);
    return clear;
}
static BOOL EceTrialFrom(NSDictionary *profile, NSString *sourceID) {
    return EceTrialProfile(profile) && [profile[@"eceSourceId"] isEqual:sourceID];
}
static NSDictionary *ExistingEceTrial(NSString *sourceID) {
    if (EceTrialFrom(SelectedProfile(),sourceID) && EceTrialUsable(SelectedProfile())) return SelectedProfile();
    for (NSDictionary *profile in Profiles())
        if (EceTrialFrom(profile,sourceID) && EceTrialUsable(profile)) return profile;
    return nil;
}
static BOOL CreateEceTrial(NSString *sourceID) {
    NSDictionary *source=ProfileById(sourceID);
    NSDictionary *selected=SelectedProfile();
    if (!source || ![sourceID isEqual:activeProfile] || EceTrialProfile(source) || IsBenchmarkProfile(sourceID) ||
        (![sourceID isEqual:selected[@"id"]] && !EceTrialFrom(selected,sourceID))) return NO;
    NSDictionary *existing=ExistingEceTrial(sourceID);
    if (existing) {
        if ([selected[@"id"] isEqual:existing[@"id"]]) return YES;
        id old=state[@"next"];
        state[@"next"]=existing[@"id"];
        if (!SaveState()) { state[@"next"]=old; return NO; }
        [NSNotificationCenter.defaultCenter postNotificationName:@"SKModsChanged" object:nil];
        return YES;
    }
    NSMutableDictionary *p=CreateProfileFrom(source,@"ECE");
    if (!p) return NO;
    p[@"eceTrialId"]=p[@"id"]; p[@"eceSourceId"]=sourceID;
    /* Keep MOD/plugin selections. CreateProfileFrom copies INIs only.
     * Slots/saves and any pending external edits belong to the original. */
    id old=state[@"next"];
    [Profiles() addObject:p]; state[@"next"]=p[@"id"];
    if (SaveState()) {
        [NSNotificationCenter.defaultCenter postNotificationName:@"SKModsChanged" object:nil];
        return YES;
    }
    state[@"next"]=old; [Profiles() removeObjectIdenticalTo:p];
    [NSFileManager.defaultManager removeItemAtPath:ProfileDir(p) error:NULL];
    return NO;
}
#endif
#ifdef SKYRIM_IOS_CLASSIC_SKSE
static bool EceDigest(const void *bytes,size_t n,uint8_t out[32]) {
    return bytes && n && n <= UINT32_MAX && CC_SHA256(bytes,(CC_LONG)n,out)!=NULL;
}
#endif

BOOL skyrim_mods_benchmark_profile_active(void) {
    return IsBenchmarkProfile(activeProfile) && ProfileById(activeProfile) != nil;
}

BOOL skyrim_mods_select_benchmark_for_next_launch(void) {
    EnsureState();
    NSString *previousBenchmark = state[@"benchmarkProfile"];
    id previousNext = state[@"next"];
    NSDictionary *benchmark = ValidId(previousBenchmark) ? ProfileById(previousBenchmark) : nil;
    NSMutableDictionary *newProfile = nil;
    if (!benchmark) {
        NSDictionary *source = RunningProfile();
        newProfile = CreateProfileFrom(source, @"Benchmark");
        if (!newProfile) return NO;
        newProfile[@"skyuiTrial"] = source[@"skyuiTrial"];
        newProfile[@"inventoryFit"] = source[@"inventoryFit"];
        newProfile[@"skyuiDensity"] = source[@"skyuiDensity"];
        newProfile[@"highHeelPlayerTrial"] = source[@"highHeelPlayerTrial"];
        if ([source[@"features"] isKindOfClass:NSDictionary.class])
            newProfile[@"features"] = [source[@"features"] mutableCopy];
        [Profiles() addObject:newProfile];
        benchmark = newProfile;
    }

    state[@"benchmarkProfile"] = benchmark[@"id"];
    state[@"next"] = benchmark[@"id"];
    if (!SaveState()) {
        state[@"benchmarkProfile"] = previousBenchmark;
        state[@"next"] = previousNext;
        if (newProfile) {
            [Profiles() removeObjectIdenticalTo:newProfile];
            [NSFileManager.defaultManager removeItemAtPath:ProfileDir(newProfile) error:NULL];
        }
        return NO;
    }
    [NSNotificationCenter.defaultCenter postNotificationName:@"SKModsChanged" object:nil];
    return YES;
}

/* A disabled package's previous choice must not activate a same-named file
 * from another source. A second enabled package may still provide the name. */
static NSSet<NSString *> *DisabledPluginNames(NSDictionary *profile) {
    NSMutableSet<NSString *> *disabled = [NSMutableSet set], *enabled = [NSMutableSet set];
    for (NSDictionary *row in profile[@"packages"]) {
        NSMutableSet *set = [row[@"on"] boolValue] ? enabled : disabled;
        for (id name in LoadPackage(row[@"id"])[@"plugins"])
            if ([name isKindOfClass:NSString.class]) [set addObject:[name lowercaseString]];
    }
    [disabled minusSet:enabled];
    return disabled;
}

static NSArray<NSDictionary *> *EffectivePlugins(NSDictionary *profile) {
    NSArray *choices = profile[@"plugins"];
    if (!choices.count) return @[];
    NSSet<NSString *> *disabled = DisabledPluginNames(profile);
    NSMutableArray *effective = [NSMutableArray array];
    for (id row in choices) {
        if (![row isKindOfClass:NSDictionary.class] || ![row[@"name"] isKindOfClass:NSString.class]) continue;
        BOOL on = [row[@"on"] boolValue] && ![disabled containsObject:[row[@"name"] lowercaseString]];
        [effective addObject:@{@"name":row[@"name"], @"on":@(on)}];
    }
    return effective;
}

static BOOL IsEnbPresetPackage(NSDictionary *package) { return [package[@"enbPresetOnly"] isEqual:@YES]; }
static NSString *EnbPresetGuidance(void) {
#ifdef SKYRIM_IOS_ENB
    return T(@"Color LUT changes the game and HUD colors. This preset’s shaders and weather lighting are unsupported.",
             @"「色調LUT」でゲーム画面とHUDの色を変えられます。プリセット独自のシェーダーと天候別の照明は未対応です。");
#else
    return T(@"This build cannot render ENB presets.", @"このビルドはENBプリセットの描画に対応していません。");
#endif
}

static BOOL AnyOn(NSArray *rows) {
    for (NSDictionary *row in rows) if ([row[@"on"] boolValue]) return YES;
    return NO;
}

#ifdef SKYRIM_IOS_CLASSIC_SKSE
/* Read-only: the original Data folder, then the profile's enabled packages in order. */
static NSArray<NSString *> *DataRootsFor(NSArray<NSString *> *packageIds, NSMutableArray<NSString *> *labels,
                                         BOOL *firstIsOriginal) {
    NSMutableArray<NSString *> *roots = [NSMutableArray array];
    if (firstIsOriginal) *firstIsOriginal = NO;
    if (originalGameDirectory.length) {
        char data[4096];
        if (skyrim_plugin_child_path(originalGameDirectory.fileSystemRepresentation, "Data", data, sizeof data) >= 0) {
            [roots addObject:@(data)];
            if (firstIsOriginal) *firstIsOriginal = YES;
            [labels addObject:T(@"Original game Data", @"元のゲームのData")];
        }
    }
    for (NSString *pid in packageIds) {
        NSString *dir = PackageDir(pid);
        if (!dir) continue;
        NSString *leaf = @"Data";
#ifdef SKYRIM_IOS_ENB
        if (IsEnbPresetPackage(LoadPackage(pid))) leaf = @"EnbPreset";
#endif
        [roots addObject:[dir stringByAppendingPathComponent:leaf]];
        if (labels) {
            id name = LoadPackage(pid)[@"name"];
            [labels addObject:[name isKindOfClass:NSString.class] && [name length] ? name : pid];
        }
    }
    return roots;
}

static SkyrimSkyUIRequirements SkyUIRequirementsFor(NSArray<NSString *> *packageIds) {
    NSArray<NSString *> *roots = DataRootsFor(packageIds, nil, NULL);
    const char **paths = calloc(roots.count + 1, sizeof *paths);
    SkyrimSkyUIRequirements result = {.status = SKYRIM_SKYUI_REQ_UNREADABLE};
    if (paths) {
        for (NSUInteger i = 0; i < roots.count; ++i) paths[i] = roots[i].fileSystemRepresentation;
        if (skyrim_skyui_requirements(paths, roots.count, &result)) result.status = SKYRIM_SKYUI_REQ_UNREADABLE;
        free(paths);
    }
    return result;
}

static NSArray<NSString *> *XpmseRequirementLines(NSArray<NSString *> *packageIds, NSArray<NSDictionary *> *choices) {
    NSArray<NSString *> *roots = DataRootsFor(packageIds, nil, NULL);
    const char **paths = calloc(roots.count + 1, sizeof *paths);
    if (!paths) return @[];
    for (NSUInteger i = 0; i < roots.count; ++i) paths[i] = roots[i].fileSystemRepresentation;
    SkyrimXpmseRequirements result;
    int status = skyrim_xpmse_requirements(paths, roots.count, &result);
    free(paths);
    if (status) return @[];
    NSMutableArray *lines = [NSMutableArray arrayWithArray:@[
        [NSString stringWithFormat:T(@"Common FNIS-related HKX files with a 32-bit Skyrim header: %u of %u.",
          @"Skyrimの32ビット形式を確認した主な関連HKX：%u／%u個。"),
          result.fnis_hkx32, (unsigned)SKYRIM_XPMSE_FNIS_HKX],
        [NSString stringWithFormat:T(@"Animation data lists found: %u of %u.",
          @"アニメーションデータの一覧ファイル：%u／%u個。"),
          result.fnis_lists, (unsigned)SKYRIM_XPMSE_FNIS_LISTS],
        result.skse_script ? T(@"SKSE Classic script found.", @"SKSE Classicのスクリプトを確認しました。")
                           : T(@"Add the SKSE Classic scripts to this profile.", @"このプロファイルにSKSE Classicのスクリプトを追加してください。"),
    ]];
    if (result.fnis_hkx64)
        [lines addObject:[NSString stringWithFormat:T(@"%u of the checked HKX files are 64-bit. Use Skyrim LE output.",
          @"確認したHKXのうち%u個は64ビット形式です。Skyrim LE用の出力を使ってください。"), result.fnis_hkx64]];
    if (result.fnis_hkx_unknown)
        [lines addObject:[NSString stringWithFormat:T(@"Format could not be confirmed for %u of the checked HKX files.",
          @"確認したHKXのうち%u個は形式を判定できませんでした。"), result.fnis_hkx_unknown]];
    BOOL fnisSelected = NO;
    for (NSDictionary *row in choices) {
        if ([row[@"name"] caseInsensitiveCompare:@"FNIS.esp"] != NSOrderedSame) continue;
        fnisSelected = [row[@"on"] boolValue];
        break;
    }
    if (result.fnis_plugin && fnisSelected)
        [lines addObject:T(@"FNIS.esp is selected for the next launch.", @"FNIS.espは次回起動時に有効にする設定です。")];
    else
        [lines addObject:T(@"Install and enable FNIS.esp to use FNIS Alternate Animations with XPMSE.",
                           @"XPMSEでFNISの代替アニメーションを使うには、FNIS.espを入れて有効にしてください。")];
    [lines addObject:T(@"For animation changes, import the full FNIS output generated on a PC for this Skyrim LE profile.",
                       @"アニメーションを変えるには、このSkyrim LEプロファイル用にPCで生成したFNISの出力をまとめて取り込んでください。")];
    [lines addObject:T(@"NiOverride is optional for the skeleton files. Some XPMSE options on PC use RaceMenu's bundled copy or the standalone package.",
                       @"骨格ファイルにNiOverrideは必須ではありません。PC版XPMSEの一部のオプションには、RaceMenu同梱版か単体版を使います。")];
    if (result.nioverride)
        [lines addObject:T(@"NiOverride DLL detected. Running NiOverride in the game on iPhone is still unsupported.",
                           @"NiOverrideのDLLを検出しました。iPhoneのゲーム内でのNiOverride実行は未対応です。")];
    if (result.unreadable) [lines addObject:T(@"Some dependency paths could not be checked.",
                                               @"前提ファイルの一部を確認できませんでした。")];
    return lines;
}

static SkyrimFeatureScan FeatureScanRoots(NSArray<NSString *> *roots, BOOL firstIsOriginal) {
    const char **paths = calloc(roots.count + 1, sizeof *paths);
    SkyrimFeatureScan scan;
    if (!paths) { memset(&scan, 0, sizeof scan); return scan; }
    for (NSUInteger i = 0; i < roots.count; ++i) paths[i] = roots[i].fileSystemRepresentation;
    if (skyrim_features_scan(paths, roots.count, firstIsOriginal, &scan)) memset(&scan, 0, sizeof scan);
    free(paths);
    return scan;
}

/* Text for a missing or unusable requirement, nil when SkyUI is absent or complete. */
static NSString *SkyUIRequirementText(SkyrimSkyUIRequirements r) {
    switch (r.status) {
    case SKYRIM_SKYUI_REQ_SKSE_SCRIPT_MISSING:
        return T(@"SkyUI needs the SKSE 1.7.3 scripts. Add your own SKSE Classic 1.7.3 archive to this profile.",
                 @"SkyUIにはSKSE 1.7.3のスクリプトが必要です。所有しているSKSE Classic 1.7.3のアーカイブをこのプロファイルに追加してください。");
    case SKYRIM_SKYUI_REQ_SKSE_SCRIPT_INVALID:
        return T(@"Scripts/SKSE.pex is not the SKSE 1.7.3 script. Add your own SKSE Classic 1.7.3 archive.",
                 @"Scripts/SKSE.pex がSKSE 1.7.3のスクリプトではありません。所有しているSKSE Classic 1.7.3のアーカイブを追加してください。");
    case SKYRIM_SKYUI_REQ_SKYUI_ARCHIVE_UNSUPPORTED:
        return T(@"SkyUI.esp is present, but SkyUI.bsa is missing or is not the Skyrim 2011 (LE) version.",
                 @"SkyUI.espはありますが、SkyUI.bsaがない、またはSkyrim 2011年版（LE）用ではありません。");
    case SKYRIM_SKYUI_REQ_UNREADABLE:
        return T(@"The SkyUI files in this profile cannot be checked (links, duplicate names or read errors).",
                 @"このプロファイルのSkyUIのファイルを確認できません（リンク、同名のファイル、読み取りエラー）。");
    case SKYRIM_SKYUI_REQ_OK:
        if (r.support_present < r.support_expected)
            return [NSString stringWithFormat:T(@"Some SKSE support scripts are missing (%u of %u present).",
                @"SKSEの補助スクリプトが一部ありません（%u／%u個）。"), r.support_present, r.support_expected];
        return nil;
    default: return nil;
    }
}

/* Chosen in the profile (profile[@"features"][key]); frozen at launch below. */
static BOOL FeatureSelected(NSDictionary *profile, unsigned feature) {
    NSDictionary *chosen = profile[@"features"];
    return [chosen isKindOfClass:NSDictionary.class] && [chosen[@(skyrim_feature_key(feature) ?: "")] isEqual:@YES];
}

static BOOL FeatureImplementedInApp(unsigned feature) {
#ifndef SKYRIM_IOS_MOD_HOOKS
    if (feature == SKYRIM_FEATURE_SAFETY_LOAD) return NO;
#endif
    return skyrim_feature_implemented(feature) != 0;
}
static uint32_t launchFeatureMask; /* set once on the startup thread before the guest runs */
int skyrim_mods_feature_enabled(unsigned feature) {
    return feature < SKYRIM_FEATURE_COUNT && (__atomic_load_n(&launchFeatureMask, __ATOMIC_RELAXED) >> feature & 1u);
}

#if defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI)
static NSString *HexDigest(NSData *data);
static NSArray<NSString *> *EnabledPackageIds(NSDictionary *profile);

static NSData *ReadBoundedDescriptor(int fd, size_t limit) {
    if (fd < 0) return nil;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || (uint64_t)st.st_size > limit) {
        close(fd);
        return nil;
    }
    NSMutableData *data = [NSMutableData dataWithLength:(NSUInteger)st.st_size];
    size_t offset = 0;
    while (offset < data.length) {
        ssize_t n = read(fd, (char *)data.mutableBytes + offset, data.length - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        offset += (size_t)n;
    }
    char excess;
    ssize_t extra;
    do { extra = read(fd, &excess, 1); } while (extra < 0 && errno == EINTR);
    close(fd);
    return offset == data.length && extra == 0 && data.length ? data : nil;
}

#ifdef SKYRIM_IOS_MOD_HOOKS
static NSData *ReadBoundedRegularFile(NSString *path, size_t limit) {
    if (!path) return nil;
    int flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK;
#ifdef O_NOFOLLOW_ANY
    flags |= O_NOFOLLOW_ANY;
#else
    flags |= O_NOFOLLOW;
#endif
    return ReadBoundedDescriptor(open(path.fileSystemRepresentation, flags), limit);
}

static BOOL VerifiedViewDLL(NSDictionary *profile, int (*find)(const char *, char *, size_t),
                            size_t size, NSString *sha256) {
    NSString *profileID = profile[@"id"];
    if (!launchPackageIds.count || !ValidId(profileID)) return NO;
    NSString *view = CanonicalSupportPath([[Base() stringByAppendingPathComponent:@"Views"]
                                          stringByAppendingPathComponent:profileID]);
    char data[4096], path[4096];
    if (!view || skyrim_plugin_child_path(view.fileSystemRepresentation, "Data", data, sizeof data) != 1 ||
        find(data, path, sizeof path) != 1) return NO;
    NSString *dllPath = [NSFileManager.defaultManager stringWithFileSystemRepresentation:path length:strlen(path)];
    NSData *dll = ReadBoundedRegularFile(dllPath, size);
    return dll.length == size && [HexDigest(dll) isEqualToString:sha256];
}

static bool SkipChargenPrecache(void) { return true; }  /* Only selected for the verified LE DLL. */

#endif

static BOOL RaceMenuSliderAvailable(void) {
#ifdef SKYRIM_IOS_MOD_HOOKS
    return (pc_guest_mod_hooks_compiled() & PC_GUEST_MOD_HOOK_CHARGEN_SLIDER) != 0;
#else
    return YES; /* Authored UIKit test supplies only the character-menu boundary. */
#endif
}

static NSString *RaceMenuPresetLeaf(NSDictionary *package) {
    if (package[@"dataPrefix"]) return nil; /* Archive/folder import, even if its directory name ends in .jslot. */
    id name = package[@"archive"];
    if (![name isKindOfClass:NSString.class] || ![[name pathExtension].lowercaseString isEqualToString:@"jslot"])
        return nil;
    const char *bytes = [name UTF8String];
    char normalized[NAME_MAX + 2];
    const size_t length = bytes ? strnlen(bytes, NAME_MAX + 1) : 0;
    if (!length || length > NAME_MAX || length != [name lengthOfBytesUsingEncoding:NSUTF8StringEncoding] ||
        strchr(bytes, '/') || strchr(bytes, '\\') ||
        skyrim_zip_normalize(bytes, length, 1, normalized, sizeof normalized) != 1) return nil;
    return [NSString stringWithUTF8String:normalized];
}

static int RaceMenuDataDirectory(NSString *packageID) {
    NSString *path = [PackageDir(packageID) stringByAppendingPathComponent:@"Data"];
    return OpenEceProfileDirectory(CanonicalSupportPath(path));
}

static void CollectRaceMenuPreset(const char *relative, void *context) {
    NSString *name = [NSString stringWithUTF8String:relative];
    if (name) [(__bridge NSMutableArray *)context addObject:name];
}

static NSArray<NSString *> *RaceMenuPresetFiles(NSDictionary *package) {
    int fd = RaceMenuDataDirectory(package[@"id"]);
    if (fd < 0) return @[];
    NSMutableArray *names = [NSMutableArray array];
    int error = skyrim_mod_list_racemenu_presets(fd, CollectRaceMenuPreset, (__bridge void *)names);
    close(fd);
    if (error) return @[];
    return [names sortedArrayUsingSelector:@selector(compare:)];
}

/* Only ask for the winning enabled package. Re-resolve the same relative
 * path and digest during startup, after the profile view has been built. */
static NSData *RaceMenuWinningPreset(NSDictionary *package, NSArray<NSString *> *enabled, NSString *file, BOOL *shadowed) {
    if (shadowed) *shadowed = NO;
    NSString *pid = package[@"id"];
    if (!ValidId(pid) || ![file isKindOfClass:NSString.class]) return nil;
    const char *relative = file.UTF8String;
    if (!relative || strlen(relative) != [file lengthOfBytesUsingEncoding:NSUTF8StringEncoding]) return nil;
    NSUInteger index = [enabled indexOfObject:pid];
    if (!enabled || index == NSNotFound) return nil;
    for (NSUInteger i = enabled.count; i > index; --i) {
        int dir = RaceMenuDataDirectory(enabled[i - 1]);
        if (dir < 0) {
            if (errno == ENOENT && i - 1 > index) continue;
            return nil;
        }
        int fd = skyrim_mod_open_racemenu_preset(dir, relative);
        int error = errno;
        close(dir);
        if (fd < 0) {
            if (error == ENOENT && i - 1 > index) continue;
            return nil;
        }
        if (i - 1 != index) {
            if (shadowed) *shadowed = YES;
            close(fd);
            return nil;
        }
        NSData *data = ReadBoundedDescriptor(fd, SKYRIM_RACEMENU_PRESET_LIMIT);
        NSString *leaf = RaceMenuPresetLeaf(package);
        if (!data || (leaf && (![leaf isEqual:file] || ![HexDigest(data) isEqual:package[@"sha256"]]))) return nil;
        return data;
    }
    return nil;
}

/* Read once on the startup thread. Guest menu callbacks only touch the
 * numeric state. The main-thread acknowledgement clears the same request,
 * even if the user navigated to another profile while the game was running. */
enum { RaceMenuEmpty, RaceMenuPending, RaceMenuTaken, RaceMenuApplied };
static atomic_uint raceMenuState;
static float raceMenuNose;
static NSDictionary *launchRaceMenuSelection;
static NSString *launchRaceMenuProfile;

static NSData *RaceMenuDeployedPreset(NSDictionary *profile, NSString *file) {
    NSString *view = CanonicalSupportPath([[Base() stringByAppendingPathComponent:@"Views"]
                                          stringByAppendingPathComponent:profile[@"id"]]);
    char viewData[4096];
    if (!view || skyrim_plugin_child_path(view.fileSystemRepresentation, "Data", viewData, sizeof viewData) != 1) return nil;
    int viewFD = OpenEceProfileDirectory(@(viewData));
    if (viewFD < 0) return nil;
    int presetFD = skyrim_mod_open_racemenu_preset(viewFD, file.UTF8String);
    close(viewFD);
    return ReadBoundedDescriptor(presetFD, SKYRIM_RACEMENU_PRESET_LIMIT);
}

static BOOL PrepareRaceMenuPreset(NSDictionary *profile) {
    if (launchWithoutMods || launchPluginListFailed ||
        !RaceMenuSliderAvailable()) return NO;
    id selection = profile[@"pendingPreset"];
    if (![selection isKindOfClass:NSDictionary.class] || !ValidId(selection[@"request"]) ||
        !ValidId(selection[@"package"]) || ![launchPackageIds containsObject:selection[@"package"]]) return NO;
    NSDictionary *package = LoadPackage(selection[@"package"]);
    SkyrimRaceMenuPreset preset;
    NSString *file = selection[@"file"];
    NSData *data = RaceMenuWinningPreset(package, launchPackageIds, file, NULL);
    if (!data || ![selection[@"sha256"] isEqual:HexDigest(data)] ||
        skyrim_racemenu_preset_parse(data.bytes, data.length, &preset) != SKYRIM_RACEMENU_PRESET_OK) return NO;
    if (![RaceMenuDeployedPreset(profile, file) isEqual:data]) return NO;
    launchRaceMenuProfile = [profile[@"id"] copy];
    launchRaceMenuSelection = [selection copy];
    raceMenuNose = preset.morphs[SKYRIM_RACEMENU_NOSE_HEIGHT];
    atomic_store_explicit(&raceMenuState, RaceMenuPending, memory_order_release);
    return YES;
}

static bool RaceMenuPendingValue(void) {
    return atomic_load_explicit(&raceMenuState, memory_order_acquire) == RaceMenuPending;
}

static bool TakeRaceMenuNoseHeight(uint32_t menu, uint32_t actor, uint32_t base, float min, float max, float *out) {
    if (!menu || !actor || !base || !out || !RaceMenuPendingValue() ||
        !isfinite(min) || !isfinite(max) || min >= max || raceMenuNose < min || raceMenuNose > max) return false;
    unsigned expected = RaceMenuPending;
    if (!atomic_compare_exchange_strong_explicit(&raceMenuState, &expected, RaceMenuTaken,
                                                  memory_order_acq_rel, memory_order_relaxed)) return false;
    *out = raceMenuNose;
    return true;
}

#ifdef SKYRIM_TEST_RACEMENU_UI
BOOL skyrim_test_take_profile_nose(float *height) {
    return PrepareRaceMenuPreset(ProfileById(activeProfile)) &&
           TakeRaceMenuNoseHeight(1, 2, 3, -1.0f, 1.0f, height) &&
           !TakeRaceMenuNoseHeight(1, 2, 3, -1.0f, 1.0f, height);
}
#endif

#ifdef SKYRIM_IOS_MOD_HOOKS
static void RaceMenuDidApply(void) {
    unsigned expected = RaceMenuTaken;
    if (!atomic_compare_exchange_strong_explicit(&raceMenuState, &expected, RaceMenuApplied,
                                                  memory_order_acq_rel, memory_order_relaxed)) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        NSMutableDictionary *profile = ProfileById(launchRaceMenuProfile);
        if (![profile[@"pendingPreset"] isEqual:launchRaceMenuSelection]) return;
        [profile removeObjectForKey:@"pendingPreset"];
        if (!SaveState()) profile[@"pendingPreset"] = launchRaceMenuSelection;
        skyrim_mobile_show_notice(T(@"Nose Height was applied. Save the game to keep it.",
                                    @"鼻の高さを設定しました。変更を残すにはゲーム内で保存してください。"));
    });
}
#endif
#endif

#ifdef SKYRIM_IOS_MOD_HOOKS
static bool DigestEceInput(int fd, size_t length, uint8_t result[32]) {
    CC_SHA256_CTX hash;
    if (CC_SHA256_Init(&hash) != 1) return false;
    unsigned char buffer[16384];
    while (length) {
        size_t count = length < sizeof buffer ? length : sizeof buffer;
        ssize_t n = read(fd, buffer, count);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || CC_SHA256_Update(&hash, buffer, (CC_LONG)n) != 1) return false;
        length -= (size_t)n;
    }
    ssize_t tail;
    do { tail = read(fd, buffer, 1); } while (tail < 0 && errno == EINTR);
    return tail == 0 && CC_SHA256_Final(result, &hash) == 1;
}

#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
static bool ConfigureEceEditAtLaunch(void) {
    NSDictionary *p=ProfileById(activeProfile);
    if (!EceTrialUsable(p) || launchWithoutMods || launchPluginListFailed || !launchPackageIds.count) return false;
    NSString *view=CanonicalSupportPath([[Base() stringByAppendingPathComponent:@"Views"] stringByAppendingPathComponent:activeProfile]);
    NSString *path=CanonicalSupportPath(ProfileDir(p));
    char data[PATH_MAX];
    if (!path || !view || skyrim_plugin_lookup_child_path(view.fileSystemRepresentation,"Data",data,sizeof data)!=1) return false;
    NSUUID *uuid=[[NSUUID alloc] initWithUUIDString:activeProfile];
    if (!uuid) return false;
    uuid_t idBytes; [uuid getUUIDBytes:idBytes];
    int pf=OpenEceProfileDirectory(path), df=OpenEceProfileDirectory(@(data));
    bool ok=pf>=0 && df>=0 && skyrim_ece_live_configure(idBytes,pf,df,EceDigest) &&
            skyrim_vm_epoch_subscribe(skyrim_ece_live_retire,NULL);
    if (pf>=0) close(pf);
    if (df>=0) close(df);
    return ok;
}
#endif
static bool PrepareEceTriObserver(void) {
    if (!launchPackageIds.count || !ValidId(activeProfile)) return false;
    BOOL plugin = NO;
    for (NSString *name in skyrim_mobile_loaded_plugins()) {
        if ([name caseInsensitiveCompare:@"CharacterMakingExtender.esp"] == NSOrderedSame ||
            [name caseInsensitiveCompare:@"EnhancedCharacterEdit.esp"] == NSOrderedSame) {
            plugin = YES;
            break;
        }
    }
    if (!plugin) return false;
    NSString *view = CanonicalSupportPath([[Base() stringByAppendingPathComponent:@"Views"]
                                          stringByAppendingPathComponent:activeProfile]);
    char data[4096];
    if (!view || skyrim_plugin_child_path(view.fileSystemRepresentation, "Data", data, sizeof data) != 1) return false;
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
#ifdef O_NOFOLLOW_ANY
    flags |= O_NOFOLLOW_ANY;
#else
    flags |= O_NOFOLLOW;
#endif
    int fd = open(data, flags);
    if (fd < 0) return false;
    const bool ready = skyrim_ece_tri_configure(fd, DigestEceInput);
    close(fd);
    return ready;
}

static bool DigestHighHeelPex(const void *bytes, size_t length, uint8_t output[32]) {
    return CC_SHA256(bytes, (CC_LONG)length, output) != NULL;
}

static bool HighHeelTrialUsesStockSettings(int data) {
    static const size_t expected_size = 194;
    uint8_t *bytes = NULL;
    size_t size = 0;
    if (skse_probe_asset_read_unique(&data, "SKSE/Plugins/hdtHighHeelNative.ini", expected_size, &bytes, &size))
        return false;
    const bool stock = size == expected_size &&
        [HexDigest([NSData dataWithBytes:bytes length:size])
            isEqualToString:@"db4e58a6c5b385a4e6cec2777688b818c4b0a00634f933465b09c1b4a5a81f33"];
    free(bytes);
    return stock;
}

static HighHeelIdentityResult PrepareHighHeelObservers(NSString *game, bool wantEffect, bool *effectReady,
                                                       bool *trialSettingsReady) {
    if (launchPackageIds.count) game = CanonicalSupportPath(game);
    char data[PATH_MAX];
    if (!game || skyrim_plugin_child_path(game.fileSystemRepresentation, "Data", data, sizeof data) != 1)
        return HIGHHEEL_IDENTITY_UNREADABLE;
    int noFollow = O_NOFOLLOW;
#ifdef O_NOFOLLOW_ANY
    if (launchPackageIds.count) noFollow = O_NOFOLLOW_ANY;
#endif
    const int fd = open(data, O_RDONLY | O_DIRECTORY | O_CLOEXEC | noFollow);
    if (fd < 0) return HIGHHEEL_IDENTITY_UNREADABLE;
    const HighHeelIdentityResult result = highheel_identity_check_assets(fd, DigestHighHeelPex);
    if (result == HIGHHEEL_IDENTITY_MATCH) {
        skyrim_highheel_pex_configure(DigestHighHeelPex);
        if (wantEffect && skyrim_highheel_effect_prepare(fd, DigestHighHeelPex)) {
            skyrim_highheel_pex_observe_class(skyrim_highheel_class_observe);
            *effectReady = true;
            if (trialSettingsReady) *trialSettingsReady = HighHeelTrialUsesStockSettings(fd);
        }
    }
    close(fd);
    return result;
}

#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
typedef enum {
    HeelLaunchUnknown, HeelLaunchOff, HeelLaunchSafeMode, HeelLaunchPluginList,
    HeelLaunchSkyUI, HeelLaunchHooks, HeelLaunchPluginMissing, HeelLaunchAssets,
    HeelLaunchSettings, HeelLaunchSetupFailed, HeelLaunchEnabled
} HeelLaunchStatus;

static HeelLaunchStatus heelLaunchStatus;
static NSString *heelLaunchProfile;

static HeelLaunchStatus HighHeelPrerequisite(bool requested, bool safeMode, bool pluginListFailed,
                                             bool classicActive, bool hasHooks) {
    if (!requested) return HeelLaunchOff;
    if (pluginListFailed) return HeelLaunchPluginList;
    if (safeMode) return HeelLaunchSafeMode;
    if (!classicActive) return HeelLaunchSkyUI;
    if (!hasHooks) return HeelLaunchHooks;
    return HeelLaunchPluginMissing;
}

static HeelLaunchStatus HighHeelAssetStatus(bool effectReady, bool stockSettings) {
    if (!effectReady) return HeelLaunchAssets;
    return stockSettings ? HeelLaunchSetupFailed : HeelLaunchSettings;
}

static uint32_t HighHeelPlayerTrialGroups(void) {
    return PC_GUEST_MOD_HOOK_HIGHHEEL_PEX_OBSERVE | PC_GUEST_MOD_HOOK_VM_LIFECYCLE |
           PC_GUEST_MOD_HOOK_HIGHHEEL_TRANSFORM_REQUIRED | PC_GUEST_MOD_HOOK_HIGHHEEL_LOCAL_TRANSFORM;
}

static void RetireHighHeelPlayerTrial(void) {
    if (skyrim_highheel_native_retire()) skyrim_highheel_scene_cancel_player_trial();
    else fputs("PRIVATE_GUEST HighHeels player trial native retirement failed\n", stderr);
}
#endif

/* Select the guest hook groups for the features allowed so far, before the
 * guest starts. Returns the features whose groups were selected. */
static uint32_t SelectModHooks(uint32_t requested, BOOL inventoryFit, bool heelTrialRequested,
                               NSString *saveProfile, NSString *game, SkyrimHookPlan *plan) {
    const uint32_t fuzGroups = PC_GUEST_MOD_HOOK_FUZ_MENU | PC_GUEST_MOD_HOOK_FUZ_WORLD;
    const BOOL menuObserver = skyrim_loading_menu_app_ready();
    const uint32_t host = fuzGroups | PC_GUEST_MOD_HOOK_VM_LIFECYCLE | PC_GUEST_MOD_HOOK_CHARGEN_SLIDER |
                          PC_GUEST_MOD_HOOK_CHARGEN_PRECACHE |
                          (menuObserver ? PC_GUEST_MOD_HOOK_LOADING_MENU_OBSERVE | PC_GUEST_MOD_HOOK_SAFETY_LOAD : 0);
    const uint32_t compiled = pc_guest_mod_hooks_compiled();
    skyrim_mod_hook_plan(requested, compiled, host, plan);
    if (plan->groups & fuzGroups) {
        NSArray<NSString *> *roots = DataRootsFor(launchPackageIds, nil, NULL);
        const char **paths = calloc(roots.count + 1, sizeof *paths);
        SkyrimFuzSettings settings;
        for (NSUInteger i = 0; paths && i < roots.count; ++i) paths[i] = roots[i].fileSystemRepresentation;
        const BOOL ready = paths && !skyrim_fuz_read_settings(paths, roots.count, &settings)
            && !skyrim_fuz_app_configure(&settings) && skyrim_vm_epoch_subscribe(skyrim_fuz_app_retire, NULL);
        free(paths);
        if (!ready) skyrim_mod_hook_plan(requested, compiled, host & ~fuzGroups, plan);
    }
    /* Camera diagnostics report observations while the original renderer runs. */
    if (!launchWithoutMods && !launchPluginListFailed && skyrim_camera_app_ready())
        plan->groups |= compiled & (PC_GUEST_MOD_HOOK_CAMERA_OBSERVE | PC_GUEST_MOD_HOOK_CAMERA_RENDER_OBSERVE |
                                   PC_GUEST_MOD_HOOK_CAMERA_CULL_OBSERVE);
    if (!launchWithoutMods && !launchPluginListFailed && menuObserver &&
        (compiled & PC_GUEST_MOD_HOOK_LOADING_MENU_OBSERVE)) plan->groups |= PC_GUEST_MOD_HOOK_LOADING_MENU_OBSERVE;
    bool eceObserve=skyrim_mobile_verbose()!=0;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    const uint32_t eceGroups=PC_GUEST_MOD_HOOK_ECE_TRI_OBSERVE|PC_GUEST_MOD_HOOK_ECE_NOSE_OBSERVE|
        PC_GUEST_MOD_HOOK_ECE_NOSE_COMMIT|PC_GUEST_MOD_HOOK_VM_LIFECYCLE;
    const bool eceTrial=(compiled & eceGroups)==eceGroups && EceTrialProfile(ProfileById(activeProfile)) &&
        !launchWithoutMods && !launchPluginListFailed && !(plan->groups & PC_GUEST_MOD_HOOK_CHARGEN_SLIDER);
    if (eceTrial) { eceObserve=true; skyrim_ece_tri_enable_verified_trial(); }
#endif
    if (!launchWithoutMods && !launchPluginListFailed && eceObserve &&
        (compiled & PC_GUEST_MOD_HOOK_ECE_TRI_OBSERVE) && PrepareEceTriObserver()) {
        plan->groups |= PC_GUEST_MOD_HOOK_ECE_TRI_OBSERVE;
        // Observe the stock path only when no preset substitution was selected.
        if (!(plan->groups & PC_GUEST_MOD_HOOK_CHARGEN_SLIDER))
            plan->groups |= compiled & PC_GUEST_MOD_HOOK_ECE_NOSE_OBSERVE;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
        if (eceTrial && ConfigureEceEditAtLaunch()) plan->groups |= eceGroups;
#endif
    }
    if (inventoryFit && (compiled & PC_GUEST_MOD_HOOK_INVENTORY_FIT))
        plan->groups |= PC_GUEST_MOD_HOOK_INVENTORY_FIT;
    if (saveProfile && (compiled & PC_GUEST_MOD_HOOK_SAVE_LIFECYCLE) &&
        skyrim_save_app_configure(saveProfile.fileSystemRepresentation)) {
        plan->groups |= PC_GUEST_MOD_HOOK_SAVE_LIFECYCLE;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
        unsigned text, voices;
        NSUUID *profileId = [[NSUUID alloc] initWithUUIDString:activeProfile];
        const BOOL supportsLoad = (compiled & PC_GUEST_MOD_HOOK_FRESH_LOAD) &&
            (plan->groups & PC_GUEST_MOD_HOOK_FRESH_LOAD_REQUIRED) == PC_GUEST_MOD_HOOK_FRESH_LOAD_REQUIRED;
        const BOOL hasLanguage = supportsLoad && profileId && skyrim_mobile_classic_game_language(&text, &voices);
        if (supportsLoad && profileId && !hasLanguage) papyrusLaunch.storage = PAPYRUS_STORAGE_LANGUAGE;
        if (hasLanguage) {
            uuid_t idBytes;
            [profileId getUUIDBytes:idBytes];
            if (skyrim_save_app_configure_storage(saveProfile.fileSystemRepresentation, idBytes, text, voices))
                plan->groups |= PC_GUEST_MOD_HOOK_FRESH_LOAD;
        }
#endif
    }
    const uint32_t heelGroups = PC_GUEST_MOD_HOOK_HIGHHEEL_PEX_OBSERVE | PC_GUEST_MOD_HOOK_VM_LIFECYCLE;
    const BOOL heelPex = (compiled & heelGroups) == heelGroups;
    const BOOL heelScene = (compiled & PC_GUEST_MOD_HOOK_HIGHHEEL_SCENE_OBSERVE) && skyrim_camera_app_ready();
    const bool heelEffect = (compiled & PC_GUEST_MOD_HOOK_HIGHHEEL_EFFECT_OBSERVE) != 0;
    const bool heelDiagnostics = skyrim_mobile_verbose();
    bool heelPlayerTrial = false;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    const uint32_t heelTrialGroups = HighHeelPlayerTrialGroups();
    heelLaunchStatus = HighHeelPrerequisite(heelTrialRequested, launchWithoutMods, launchPluginListFailed,
        pc_guest_classic_skse_active, (compiled & heelTrialGroups) == heelTrialGroups);
    heelPlayerTrial = heelLaunchStatus == HeelLaunchPluginMissing;
#else
    (void)heelTrialRequested;
#endif
    if (!launchWithoutMods && !launchPluginListFailed &&
        (heelPlayerTrial || (heelDiagnostics && (heelPex || heelScene)))) {
        for (NSString *name in skyrim_mobile_loaded_plugins()) {
            if ([name caseInsensitiveCompare:@"hdtHighHeel.esm"] == NSOrderedSame) {
                uint32_t observers = heelDiagnostics && heelScene ? PC_GUEST_MOD_HOOK_HIGHHEEL_SCENE_OBSERVE : 0;
                bool trialReady = false;
                bool effectReady = false;
                if (heelPex) {
                    bool stockSettings = false;
                    const HighHeelIdentityResult result = PrepareHighHeelObservers(
                        game, heelEffect, &effectReady, heelPlayerTrial ? &stockSettings : NULL);
                    fprintf(stderr, "IOS_CLASSIC_HIGHHEEL_ASSETS schema=1 result=%u\n", (unsigned)result);
                    if (result == HIGHHEEL_IDENTITY_MATCH) observers |= heelGroups;
                    if (effectReady) observers |= PC_GUEST_MOD_HOOK_HIGHHEEL_EFFECT_OBSERVE;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
                    if (heelPlayerTrial) heelLaunchStatus = HighHeelAssetStatus(effectReady, stockSettings);
                    if (heelPlayerTrial && effectReady && stockSettings && skyrim_highheel_scene_prepare_player_trial()) {
                        trialReady = skyrim_highheel_native_prepare(skyrim_highheel_scene_queue_player_update, NULL);
                        if (trialReady) observers |= heelTrialGroups;
                        else skyrim_highheel_scene_cancel_player_trial();
                    }
#endif
                }
                if (heelDiagnostics || trialReady) plan->groups |= observers;
                else if (effectReady) skyrim_highheel_effect_cancel();
                break;
            }
        }
    }
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    if (dllTrialPending) plan->groups |= compiled & PC_GUEST_MOD_HOOK_VM_LIFECYCLE;
#endif
    PcGuestModHooks table = {.version = PC_GUEST_MOD_HOOKS_ABI, .bytes = sizeof table, .groups = plan->groups};
    if (plan->groups & PC_GUEST_MOD_HOOK_VM_LIFECYCLE)
        table.vm_lifecycle = (PcGuestModVmHooks){skyrim_vm_epoch_before_revert, skyrim_vm_epoch_after_load,
                                                 skyrim_classic_control_form_deleted};
    if (plan->groups & fuzGroups) skyrim_fuz_app_fill(&table);
    if (plan->groups & PC_GUEST_MOD_HOOK_CHARGEN_PRECACHE)
        table.chargen_precache = (PcGuestModChargenHooks){SkipChargenPrecache};
    if (plan->groups & PC_GUEST_MOD_HOOK_CHARGEN_SLIDER)
        table.chargen_slider = (PcGuestModChargenSliderHooks){RaceMenuPendingValue, TakeRaceMenuNoseHeight, RaceMenuDidApply};
    if (plan->groups & PC_GUEST_MOD_HOOK_CAMERA_OBSERVE) table.camera.observe_return = skyrim_camera_app_observe;
    if (plan->groups & PC_GUEST_MOD_HOOK_CAMERA_RENDER_OBSERVE) table.camera_render.observe = skyrim_camera_app_observe_render;
    if (plan->groups & PC_GUEST_MOD_HOOK_CAMERA_CULL_OBSERVE) table.camera_cull.notify = skyrim_camera_app_observe_cull;
    if (plan->groups & PC_GUEST_MOD_HOOK_LOADING_MENU_OBSERVE) table.loading_menu.observe = skyrim_loading_menu_app_observe;
    if (plan->groups & PC_GUEST_MOD_HOOK_SAFETY_LOAD) table.safety_load.bypass_reclamation = skyrim_safety_load_app_bypass;
    if (plan->groups & PC_GUEST_MOD_HOOK_ECE_TRI_OBSERVE)
        table.ece_tri = (PcGuestModEceTriHooks){skyrim_ece_tri_app_begin, skyrim_ece_tri_app_finish};
    if (plan->groups & PC_GUEST_MOD_HOOK_ECE_NOSE_OBSERVE) table.ece_nose.notify = skyrim_ece_nose_app_observe;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    if (plan->groups & PC_GUEST_MOD_HOOK_ECE_NOSE_COMMIT) table.ece_commit=skyrim_ece_live_notify;
#endif
    if (plan->groups & PC_GUEST_MOD_HOOK_HIGHHEEL_PEX_OBSERVE) skyrim_highheel_pex_fill(&table);
    if (plan->groups & PC_GUEST_MOD_HOOK_HIGHHEEL_SCENE_OBSERVE) skyrim_highheel_scene_fill(&table);
    if (plan->groups & PC_GUEST_MOD_HOOK_HIGHHEEL_EFFECT_OBSERVE) skyrim_highheel_effect_fill(&table);
    if (plan->groups & PC_GUEST_MOD_HOOK_SAVE_LIFECYCLE) skyrim_save_app_fill(&table);
    if (pc_guest_select_mod_hooks(plan->groups, plan->groups ? &table : NULL) == 0) {
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
        if ((plan->groups & PC_GUEST_MOD_HOOK_ECE_NOSE_COMMIT) && !skyrim_ece_live_enable())
            fputs("IOS_ECE_EDIT disabled at launch\n",stderr);
#endif
        NSDictionary *touchSettings = [NSUserDefaults.standardUserDefaults dictionaryForKey:@"mobile-settings-v1"];
        skyrim_menu_focus_app_configure([touchSettings[@"menuFocus"] boolValue], skyrim_mobile_verbose());
        return plan->enabled;
    }
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    if (plan->groups & PC_GUEST_MOD_HOOK_HIGHHEEL_LOCAL_TRANSFORM) RetireHighHeelPlayerTrial();
#endif
    skyrim_highheel_effect_cancel();
    /* Keep the original paths: select nothing. */
    if (pc_guest_select_mod_hooks(0, NULL) != 0) fputs("IOS_MOD_HOOKS selection failed\n", stderr);
    for (unsigned f = 0; f < SKYRIM_FEATURE_COUNT; ++f)
        if (plan->enabled >> f & 1u) plan->reason[f] = SKYRIM_HOOK_PLAN_HOST_UNAVAILABLE;
    plan->enabled = plan->groups = 0;
    return 0;
}
#endif

#ifdef SKYRIM_IOS_ENB
static unsigned ConfigureLaunchEnbColor(NSDictionary *profile) {
    if (launchWithoutMods || launchPluginListFailed) return 0;
    id choice = profile[@"enbColorLut"];
    if (![choice isKindOfClass:NSDictionary.class]) return 0;
    NSString *pid = choice[@"package"], *file = choice[@"file"];
    if (!ValidId(pid) || ![file isKindOfClass:NSString.class] || ![launchEnbPackageIds containsObject:pid] ||
        !IsEnbPresetPackage(LoadPackage(pid))) return 0;
    NSString *root = [PackageDir(pid) stringByAppendingPathComponent:@"EnbPreset"];
    unsigned edge = 0;
    uint8_t *rgba = NULL;
    BOOL applied = skyrim_enb_read_lut(root.fileSystemRepresentation, file.UTF8String, &edge, &rgba) &&
                   skyrim_dxvk_configure_lut(edge, rgba);
    free(rgba);
    if (!applied) {
        NSString *message = T(@"The selected color LUT could not be loaded. Open its MOD to choose again.",
                              @"選んだ色調LUTを読み込めませんでした。該当のMODを開いて選び直してください。");
        launchNotice = launchNotice ? [launchNotice stringByAppendingFormat:@"\n%@", message] : message;
    }
    return applied ? 1u : 2u;
}

static void InspectLaunchEnb(unsigned lut) {
    if (!skyrim_mobile_verbose()) return;
    const bool blocked = launchWithoutMods || launchPluginListFailed;
    BOOL firstIsOriginal;
    NSArray<NSString *> *roots = DataRootsFor(blocked ? @[] : launchEnbPackageIds, nil, &firstIsOriginal);
    const NSUInteger firstPackage = firstIsOriginal ? 1 : 0;
    const size_t count = blocked ? 0 : roots.count - firstPackage;
    const char **paths = count ? calloc(count, sizeof *paths) : NULL;
    __attribute__((objc_precise_lifetime)) NSArray<NSString *> *packageRoots = roots;
    for (size_t i = 0; paths && i < count; ++i)
        paths[i] = packageRoots[firstPackage + i].fileSystemRepresentation;

    char summary[160];
    EnbLaunchStatus status = enb_preset_inspect_launch(paths, count, blocked, summary, sizeof summary);
    free(paths);
    fprintf(stderr, "IOS_ENB_LAUNCH schema=2 status=%u fx=0 lut=%u\n", (unsigned)status, lut);
    if (status == ENB_LAUNCH_INSPECTED) fprintf(stderr, "%s\n", summary);
}
#endif

/* Reasons: 0 enabled, 1 host implementation unavailable, 2 MOD not in the active packages, 3 safe mode or plugin list
 * failure, 4 the guest lacks the needed hook groups (rebuild it), 5 the MOD version could not be verified,
 * 6 the feature requires a named running profile. */
static void FreezeFeatures(NSDictionary *profile, NSString *game) {
    NSMutableDictionary *enabledKeys = [NSMutableDictionary dictionary];
    BOOL firstIsOriginal;
    NSArray<NSString *> *roots = DataRootsFor(launchWithoutMods ? @[] : launchPackageIds, nil, &firstIsOriginal);
#ifdef SKYRIM_IOS_ENB
    InspectLaunchEnb(ConfigureLaunchEnbColor(profile));
#endif
    SkyrimFeatureScan scan = FeatureScanRoots(roots, firstIsOriginal);
    uint32_t mask = 0;
    unsigned reasons[SKYRIM_FEATURE_COUNT];
    uint32_t hooked = 0;
    for (unsigned f = 0; f < SKYRIM_FEATURE_COUNT; ++f) {
        reasons[f] = launchWithoutMods || launchPluginListFailed ? 3 : !FeatureImplementedInApp(f) ? 1
                   : !scan.features[f].providers ? 2 : 0;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
        if (f == SKYRIM_FEATURE_PAPYRUSUTIL && !reasons[f]) {
            if (!ValidId(activeProfile) || ![activeProfile isEqual:profile[@"id"]]) reasons[f] = 6;
            else if (!launchPackageIds.count || (firstIsOriginal && !scan.features[f].winner)) reasons[f] = 2;
        }
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
        if (f == SKYRIM_FEATURE_PRECACHE_KILLER && FeatureSelected(profile, f) && !reasons[f] &&
            !VerifiedViewDLL(profile, skyrim_precache_killer_path, 108032,
                @"cec5d2b00f46867405e138702ab7fadcac949d5dded054a12f6d8ec2e70ba2e4")) reasons[f] = 5;
        if (f == SKYRIM_FEATURE_SAFETY_LOAD && FeatureSelected(profile, f) && !reasons[f] &&
            !VerifiedViewDLL(profile, skyrim_safety_load_path, 108032,
                @"5a6eb517ed331892f43f9f4516e89781a39150fe5f9564f1f9143324884892a9")) reasons[f] = 5;
        if (FeatureSelected(profile, f) && !reasons[f] && skyrim_mod_hook_requirements(f)) hooked |= 1u << f;
#endif
    }
#ifdef SKYRIM_IOS_MOD_HOOKS
    SkyrimHookPlan plan;
    if (PrepareRaceMenuPreset(profile)) hooked |= 1u << SKYRIM_FEATURE_RACEMENU;
    const BOOL inventoryFit = ![profile[@"inventoryFit"] isEqual:@NO];
    NSString *saveProfile = nil;
    if (!launchWithoutMods && !launchPluginListFailed &&
        [activeProfile isEqual:profile[@"id"]] && ![activeProfile isEqual:@"default"] &&
        FeatureSelected(profile, SKYRIM_FEATURE_PAPYRUSUTIL) && !reasons[SKYRIM_FEATURE_PAPYRUSUTIL])
        saveProfile = ProfileDir(profile);
    bool heelTrialRequested = false;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    const BOOL heelProfileRequested = [profile[@"highHeelPlayerTrial"] isEqual:@YES];
    const char *heelOption = getenv("SKYRIM_CLASSIC_HIGHHEEL_PLAYER_TRIAL");
    heelTrialRequested = heelProfileRequested || (heelOption && !strcmp(heelOption, "1"));
#endif
    const uint32_t selected = SelectModHooks(hooked,
        inventoryFit && !launchWithoutMods && !launchPluginListFailed, heelTrialRequested, saveProfile, game, &plan);
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    const bool heelTrialSelected = (plan.groups & PC_GUEST_MOD_HOOK_HIGHHEEL_LOCAL_TRANSFORM) != 0;
    if (heelTrialSelected) heelLaunchStatus = HeelLaunchEnabled;
    heelLaunchProfile = profile[@"id"];
    if (heelProfileRequested && heelTrialSelected) launchSetup[@"highHeelPlayerTrial"] = @YES;
    fprintf(stderr, "IOS_CLASSIC_HIGHHEEL_SELECTION schema=1 requested=%u selected=%u\n",
            (unsigned)heelTrialRequested, (unsigned)heelTrialSelected);
#endif
    launchSetup[@"inventoryFit"] = @(inventoryFit);
    fprintf(stderr, "IOS_INVENTORY_FIT armed=%d\n", (plan.groups & PC_GUEST_MOD_HOOK_INVENTORY_FIT) != 0);
    for (unsigned f = 0; f < SKYRIM_FEATURE_COUNT; ++f) {
        if ((hooked >> f & 1u) && !(selected >> f & 1u))
            reasons[f] = plan.reason[f] == SKYRIM_HOOK_PLAN_GUEST_HOOKS_MISSING ? 4 : 1;
    }
#else
    (void)game;
#endif
    for (unsigned f = 0; f < SKYRIM_FEATURE_COUNT; ++f) {
        if (!FeatureSelected(profile, f)) continue;
        const unsigned reason = reasons[f];
        if (!reason) { mask |= 1u << f; enabledKeys[@(skyrim_feature_key(f))] = @YES; }
        fprintf(stderr, "IOS_MOD_FEATURE id=%u requested=1 available=%u enabled=%u reason=%u\n", f,
                scan.features[f].providers ? 1u : 0u, reason ? 0u : 1u, reason);
    }
    if (enabledKeys.count) launchSetup[@"features"] = enabledKeys;
    __atomic_store_n(&launchFeatureMask, mask, __ATOMIC_RELAXED);
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    if (!settingsRequested) papyrusLaunch.common = PAPYRUS_SWITCH_OFF;
    else if (launchWithoutMods) papyrusLaunch.common = PAPYRUS_SAFE_MODE;
    else if (launchPluginListFailed) papyrusLaunch.common = PAPYRUS_PLUGIN_LIST;
    else if (!ValidId(activeProfile) || reasons[SKYRIM_FEATURE_PAPYRUSUTIL] == 6)
        papyrusLaunch.common = PAPYRUS_NAMED_PROFILE;
    else if (reasons[SKYRIM_FEATURE_PAPYRUSUTIL] == 2) papyrusLaunch.common = PAPYRUS_NO_PROVIDER;
    else if (reasons[SKYRIM_FEATURE_PAPYRUSUTIL] == 4) papyrusLaunch.common = PAPYRUS_NO_HOOK;
    if (papyrusLaunch.storage == PAPYRUS_UNEXPLAINED && !(pc_guest_mod_hooks_selected() & PC_GUEST_MOD_HOOK_FRESH_LOAD))
        papyrusLaunch.storage = PAPYRUS_STORAGE_SAVE;
#endif
}

void skyrim_mods_report_features_at_exit(void) {
#ifdef SKYRIM_IOS_MOD_HOOKS
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    if ([launchSetup[@"scalarDllTrial"] isEqual:@YES]) skyrim_classic_dll_retire();
    if (pc_guest_mod_hooks_selected() & PC_GUEST_MOD_HOOK_HIGHHEEL_LOCAL_TRANSFORM) RetireHighHeelPlayerTrial();
#endif
    skyrim_highheel_effect_cancel();
    if (skyrim_mods_feature_enabled(SKYRIM_FEATURE_FUZ)) skyrim_fuz_app_report(1);
#endif
}

static BOOL SkyUITrialSelected(NSDictionary *profile) {
    return [profile[@"skyuiTrial"] isEqual:@YES];
}

#ifdef SKYRIM_IOS_SKYUI_DENSITY
static enum SkyrimSkyUIDensity SkyUIDensityPreference(NSDictionary *profile) {
    id value = profile[@"skyuiDensity"];
    if ([value isEqual:@(SKYUI_COMPACT)]) return SKYUI_COMPACT;
    if ([value isEqual:@(SKYUI_LARGE_TEXT)]) return SKYUI_LARGE_TEXT;
    return SKYUI_STANDARD;
}

static BOOL ReviewedSkyUIArchive(NSString *game) {
    char view[PATH_MAX], data[PATH_MAX], archive[PATH_MAX], interfaceDir[PATH_MAX], subdir[PATH_MAX], loose[PATH_MAX];
    if (!game || !realpath(game.fileSystemRepresentation, view) ||
        skyrim_plugin_child_path(view, "Data", data, sizeof data) != 1 ||
        skyrim_plugin_child_path(data, "SkyUI.bsa", archive, sizeof archive) != 1) return NO;
    int interfaceFound = skyrim_plugin_child_path(data, "Interface", interfaceDir, sizeof interfaceDir);
    if (interfaceFound < 0) return NO;
    if (interfaceFound) {
        const char *menus[] = {"InventoryMenu.swf", "MagicMenu.swf", "InventoryMenu.gfx", "MagicMenu.gfx"};
        for (unsigned i = 0; i < sizeof menus / sizeof menus[0]; ++i)
            if (skyrim_plugin_child_path(interfaceDir, menus[i], loose, sizeof loose) != 0) return NO;
        int config = skyrim_plugin_child_path(interfaceDir, "skyui", subdir, sizeof subdir);
        if (config < 0 || (config && skyrim_plugin_child_path(subdir, "config.txt", loose, sizeof loose) != 0)) return NO;
    }
    int scripts = skyrim_plugin_child_path(data, "Scripts", subdir, sizeof subdir);
    if (scripts < 0 || (scripts && skyrim_plugin_child_path(subdir, "SKI_SettingsManager.pex", loose, sizeof loose) != 0)) return NO;
    const size_t length = 1476360;
    NSString *archivePath = [NSFileManager.defaultManager stringWithFileSystemRepresentation:archive length:strlen(archive)];
    NSData *bsa = ReadBoundedRegularFile(archivePath, length);
    return bsa.length == length && [HexDigest(bsa) isEqualToString:
        @"6d844c51dae24c28e1d52912fd97fedf94aeda1f9d1150a842df8c816e717b03"];
}

static NSString *SkyUIDensityLabel(enum SkyrimSkyUIDensity mode) {
    switch (mode) {
    case SKYUI_COMPACT: return T(@"Compact", @"コンパクト");
    case SKYUI_LARGE_TEXT: return T(@"Large text", @"大きい文字");
    default: return T(@"SkyUI default", @"SkyUI標準");
    }
}
#endif

#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
static BOOL PlanDllTrial(NSDictionary *profile, NSString *game) {
    if (![profile[@"scalarDllTrial"] isEqual:@YES]) return NO;
    NSMutableArray<NSString *> *roots = [NSMutableArray array];
    BOOL blocked = launchWithoutMods || launchPluginListFailed ||
        !(pc_guest_mod_hooks_compiled() & PC_GUEST_MOD_HOOK_VM_LIFECYCLE);
    if (!blocked) for (NSString *pid in launchPackageIds) {
        NSString *data = CanonicalSupportPath([PackageDir(pid) stringByAppendingPathComponent:@"Data"]);
        if (!data) { blocked = YES; break; }
        [roots addObject:data];
    }
    return SKPlanDllTrial(blocked ? nil : roots, CanonicalSupportPath(game));
}

static BOOL SettingsLaunchAllowed(void) {
    return settingsRequested && !launchWithoutMods && !launchPluginListFailed &&
        ValidId(activeProfile) && [RunningProfile()[@"id"] isEqual:activeProfile] && launchPackageIds.count &&
        FeatureSelected(launchSetup, SKYRIM_FEATURE_PAPYRUSUTIL) &&
        skyrim_mods_feature_enabled(SKYRIM_FEATURE_PAPYRUSUTIL) &&
        (pc_guest_mod_hooks_selected() & PC_GUEST_MOD_HOOK_VM_LIFECYCLE);
}

BOOL skyrim_mods_start_dll_trial(BOOL settingsPublished) {
    if (settingsPublished && !SettingsLaunchAllowed()) return NO;
    papyrusLaunch.settings_ready = settingsPublished;
    const BOOL trialReady = dllTrialPending &&
        SKStartDllTrial((pc_guest_mod_hooks_selected() & PC_GUEST_MOD_HOOK_VM_LIFECYCLE) != 0);
    dllTrialPending = NO;
    if (trialReady) launchSetup[@"scalarDllTrial"] = @YES;
    if (!registrationDeferred) return YES;
    registrationDeferred = NO;
    if (trialReady || settingsPublished) return pc_guest_select_classic_dll_only() == 0;
    return pc_guest_select_classic_skse(0) == 0;
}
#endif

BOOL skyrim_mods_prepare_skyui_trial(BOOL skyui_listed, NSString *game_view) {
    NSDictionary *profile = RunningProfile();
    BOOL requested = SkyUITrialSelected(profile);
    BOOL enabled = requested && !launchWithoutMods && !launchPluginListFailed && skyui_listed;
    BOOL selectNow = YES;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    dllTrialPending = PlanDllTrial(profile, game_view);
    papyrusLaunch = (SkyrimPapyrusLaunch){.captured = true};
    settingsRequested = FeatureSelected(profile, SKYRIM_FEATURE_PAPYRUSUTIL);
    /* High Heels needs the SkyUI selection during FreezeFeatures. Without
     * SkyUI, keep the original callbacks until a DLL provider is staged. */
    registrationDeferred = !enabled && (dllTrialPending || settingsRequested);
    selectNow = !registrationDeferred;
#endif
    if (selectNow && pc_guest_select_classic_skse(enabled) != 0) return NO;
    if (enabled) launchSetup[@"skyuiTrial"] = @YES;
    const SkyrimSkyUIRequirements needs = requested ? SkyUIRequirementsFor(launchWithoutMods ? @[] : launchPackageIds)
        : (SkyrimSkyUIRequirements){.status = SKYRIM_SKYUI_REQ_SKYUI_ABSENT};
    FreezeFeatures(profile, game_view);
    if (requested && !enabled && !launchNotice) {
        launchNotice = launchPluginListFailed
            ? T(@"SkyUI is off for this launch because the active plugin list could not be verified.",
                @"起動時のプラグイン一覧を確認できなかったため、今回のSkyUI試験はオフです。")
            : T(@"SkyUI trial is off for this session. Enable SkyUI.esp in this profile and restart.",
                @"今回はSkyUI試験が無効です。このプロファイルでSkyUI.espを有効にして、起動し直してください。");
    }
#ifdef SKYRIM_IOS_SKYUI_DENSITY
    const enum SkyrimSkyUIDensity density = SkyUIDensityPreference(profile);
    const BOOL densityReady = density != SKYUI_STANDARD && enabled && skyrim_loading_menu_app_ready() &&
                              needs.status == SKYRIM_SKYUI_REQ_OK && ReviewedSkyUIArchive(game_view);
    skyrim_skyui_density_configure(densityReady ? density : SKYUI_STANDARD);
    if (densityReady) launchSetup[@"skyuiDensity"] = @(density);
    if (density != SKYUI_STANDARD && enabled && !densityReady && !launchNotice)
        launchNotice = T(@"The phone list layout requires the original SkyUI 5.1 menus and configuration.",
                         @"スマホ向けの一覧表示には、SkyUI 5.1の元のメニューと設定が必要です。");
#endif
    fprintf(stderr, "IOS_CLASSIC_SKYUI requested=%d enabled=%d\n", (int)requested, (int)enabled);
    if (requested) {
        fprintf(stderr, "IOS_CLASSIC_SKYUI_INPUTS skyui=%d skse_pex=%d support=%u\n",
                needs.status != SKYRIM_SKYUI_REQ_SKYUI_ABSENT && needs.status != SKYRIM_SKYUI_REQ_UNREADABLE,
                needs.status == SKYRIM_SKYUI_REQ_OK, needs.support_present);
        NSString *warning = SkyUIRequirementText(needs);
        if (warning) launchNotice = launchNotice ? [launchNotice stringByAppendingFormat:@"\n%@", warning] : warning;
    }
    return YES;
}
#endif

/* ---- startup ----------------------------------------------------------- */
static void RestoreLastGoodSetup(NSMutableDictionary *profile) {
    NSDictionary *lastGood = profile[@"lastGood"];
    profile[@"packages"] = [lastGood[@"packages"] mutableCopy];
    profile[@"plugins"] = [lastGood[@"plugins"] mutableCopy];
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    profile[@"skyuiTrial"] = SkyUITrialSelected(lastGood) ? @YES : nil;
#ifdef SKYRIM_IOS_MOD_HOOKS
    profile[@"inventoryFit"] = [lastGood[@"inventoryFit"] isEqual:@NO] ? @NO : nil;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    profile[@"highHeelPlayerTrial"] = [lastGood[@"highHeelPlayerTrial"] isEqual:@YES] ? @YES : nil;
    profile[@"scalarDllTrial"] = [lastGood[@"scalarDllTrial"] isEqual:@YES] ? @YES : nil;
#endif
#endif
#ifdef SKYRIM_IOS_SKYUI_DENSITY
    const enum SkyrimSkyUIDensity density = SkyUIDensityPreference(lastGood);
    profile[@"skyuiDensity"] = density == SKYUI_STANDARD ? nil : @(density);
#endif
    profile[@"features"] = [lastGood[@"features"] isKindOfClass:NSDictionary.class] ? [lastGood[@"features"] mutableCopy] : nil;
#endif
}

static NSInteger AskBeforeLaunch(NSString *title, NSString *message, NSArray<NSString *> *choices) {
    UIWindow *window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    for (UIScene *scene in UIApplication.sharedApplication.connectedScenes)
        if ([scene isKindOfClass:UIWindowScene.class]) { window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene]; break; }
    window.rootViewController = [UIViewController new];
    window.windowLevel = UIWindowLevelAlert;
    [window makeKeyAndVisible];
    __block NSInteger answer = -1;
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:title message:message preferredStyle:UIAlertControllerStyleAlert];
    for (NSUInteger i = 0; i < choices.count; ++i)
        [alert addAction:[UIAlertAction actionWithTitle:choices[i] style:i ? UIAlertActionStyleDefault : UIAlertActionStyleCancel
                                                handler:^(UIAlertAction *a) { (void)a; answer = (NSInteger)i; }]];
    [window.rootViewController presentViewController:alert animated:NO completion:nil];
    while (answer < 0)
        [NSRunLoop.currentRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    window.hidden = YES;
    return answer;
}

NSString *skyrim_mods_select_profile(NSString *defaultProfile) {
    EnsureState();
    NSMutableDictionary *profile = SelectedProfile();
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    if (EceTrialProfile(profile) && !EceTrialUsable(profile)) {
        NSDictionary *source=ProfileById(profile[@"eceSourceId"]);
        profile=(source && !EceTrialProfile(source)) ? ProfileById(source[@"id"]) : ProfileById(@"default");
        state[@"next"]=profile[@"id"]; SaveState();
        launchNotice=T(@"The ECE trial ended before the edit was verified. Your original profile is open.",
                       @"ECEの編集を確認できなかったため、元のプロファイルで起動しました。");
    }
#endif
    NSDictionary *last = MutableJSON([NSData dataWithContentsOfFile:LaunchPath()]);
    launchPlugins = EffectivePlugins(profile);
    launchWithoutMods = [state[@"safeNext"] boolValue];
    if (launchWithoutMods) { [state removeObjectForKey:@"safeNext"]; SaveState(); launchNotice = T(@"Started without MODs, as requested.", @"指定どおり、MODなしで起動しました。"); }
    else if ([last isKindOfClass:NSDictionary.class] && [last[@"hadMods"] boolValue] &&
             [last[@"profile"] isEqual:profile[@"id"]] && (AnyOn(profile[@"packages"]) || AnyOn(launchPlugins)) &&
             ![last[@"healthy"] boolValue] && ![last[@"backgrounded"] boolValue]) {
        BOOL canRevert = [profile[@"lastGood"] isKindOfClass:NSDictionary.class];
        NSMutableArray *choices = [@[T(@"Start without MODs (this time)", @"MODなしで起動（今回だけ）")] mutableCopy];
        if (canRevert) [choices addObject:T(@"Restore the last setup that started", @"前回正常に起動した構成に戻す")];
        [choices addObject:T(@"Start as is", @"このまま起動")];
        NSInteger answer = AskBeforeLaunch(T(@"The last launch ended unexpectedly", @"前回の起動が途中で終了しました"),
            T(@"A MOD may be the cause. Do not save while testing without MODs if your save uses them.",
              @"MODが原因の可能性があります。MODを使ったセーブを、MODなしの状態で上書き保存しないでください。"), choices);
        if (answer == 0) {
            launchWithoutMods = YES;
            launchNotice = T(@"Started without MODs. Avoid saving over a modded save.", @"MODなしで起動しました。MODを使ったセーブへの上書き保存は避けてください。");
        } else if (canRevert && answer == 1) {
            RestoreLastGoodSetup(profile);
            launchPlugins = EffectivePlugins(profile);
            SaveState();
            launchNotice = T(@"Restored the last MOD setup that started.", @"前回正常に起動したMOD構成に戻しました。");
        }
    }
    activeProfile = profile[@"id"];
    NSString *dir = [activeProfile isEqual:@"default"] ? defaultProfile : ProfileDir(profile);
    if (![activeProfile isEqual:@"default"] &&
        ![NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL]) return nil;
    return dir;
}

static NSString *HexDigest(NSData *data) {
    unsigned char d[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data.bytes, (CC_LONG)data.length, d);
    NSMutableString *s = [NSMutableString string];
    for (int i = 0; i < CC_SHA256_DIGEST_LENGTH; ++i) [s appendFormat:@"%02x", d[i]];
    return s;
}
static NSString *MeshPrepareLaunch(NSMutableArray<NSString *> *ids);
/* This translation uses the English filenames. Keep it out of English and
 * Japanese game views even when the user keeps it enabled in the profile. */
static BOOL IsReviewedArabicTextPack(NSDictionary *package) {
    return [package[@"arabicText"] isEqual:@YES] ||
        [package[@"sha256"] isEqual:@"ab5059db24c89ef34a378fbf8b537fd88cd57e3ad649cbd5d18bddbff542c36a"];
}

static BOOL IsMeshPackage(NSDictionary *package) { return [package[@"generated"] isEqual:@"meshopt"]; }

static NSArray<NSString *> *EnabledPackageIdsForText(NSDictionary *profile, BOOL includeArabic) {
    NSMutableArray *ids = [NSMutableArray array];
    for (NSDictionary *row in profile[@"packages"]) {
        if (![row[@"on"] boolValue]) continue;
        NSDictionary *package = LoadPackage(row[@"id"]);
        if (package && (includeArabic || !IsReviewedArabicTextPack(package))) [ids addObject:row[@"id"]];
    }
    return ids;
}

static NSArray<NSString *> *EnabledPackageIds(NSDictionary *profile) {
    return EnabledPackageIdsForText(profile, YES);
}

BOOL skyrim_mods_has_arabic_text(void) {
    for (NSDictionary *row in SelectedProfile()[@"packages"])
        if ([row[@"on"] boolValue] && IsReviewedArabicTextPack(LoadPackage(row[@"id"]))) return YES;
    return NO;
}

/* Generated outputs are excluded from the source packages and source plugin list. */
static NSDictionary *GeneratedInputFingerprint(NSDictionary *profile, NSArray<NSString *> *enabled) {
    NSMutableArray<NSString *> *inputs = [NSMutableArray array];
    NSMutableSet<NSString *> *sourcePlugins = [NSMutableSet set];
    for (NSString *packageID in enabled) {
        NSDictionary *package = LoadPackage(packageID);
        if (package[@"generatedFor"] || IsReviewedArabicTextPack(package) || IsMeshPackage(package) ||
            IsEnbPresetPackage(package)) continue;
        [inputs addObject:packageID];
        for (id name in package[@"plugins"])
            if ([name isKindOfClass:NSString.class]) [sourcePlugins addObject:[name lowercaseString]];
    }
    char data[PATH_MAX];
    BOOL hasData = originalGameDirectory &&
        skyrim_plugin_child_path(originalGameDirectory.fileSystemRepresentation, "Data", data, sizeof data) == 1;
    /* The launch list visits explicit choices first, then inherited DLC from Data. */
    unsigned inheritedDlc = 0;
    if (hasData) skyrim_plugin_read_profile_dlc(ProfileDir(profile).fileSystemRepresentation, &inheritedDlc);
    __block SkyrimPluginDirectory directory = {0};
    __block int indexError = -1;
    const char *dataPath = data;
    BOOL batch = [profile[@"plugins"] count] + __builtin_popcount(inheritedDlc) > 1;
    BOOL (^inOriginalData)(const char *) = ^BOOL(const char *name) {
        if (!hasData) return NO;
        if (batch && indexError == -1) indexError = skyrim_plugin_directory_read(dataPath, &directory);
        return indexError == 0 ? skyrim_plugin_directory_contains(&directory, name) : skyrim_plugin_file_present(dataPath, name);
    };
    NSMutableArray<NSString *> *choices = [NSMutableArray array];
    for (id row in profile[@"plugins"]) {
        if (![row isKindOfClass:NSDictionary.class] || ![row[@"name"] isKindOfClass:NSString.class]) continue;
        NSString *name = row[@"name"];
        const char *plugin = name.UTF8String;
        if (!skyrim_plugin_name_valid(plugin) || skyrim_plugin_is_base(plugin)) continue;
        inheritedDlc &= ~skyrim_plugin_dlc_bit(plugin);
        if (![row[@"on"] boolValue]) continue;
        NSString *key = name.lowercaseString;
        if ([sourcePlugins containsObject:key] || inOriginalData(plugin))
            [choices addObject:key];
    }
    if (inheritedDlc) {
        for (NSString *name in @[@"dawnguard.esm", @"hearthfires.esm", @"dragonborn.esm"])
            if ((inheritedDlc & skyrim_plugin_dlc_bit(name.UTF8String)) &&
                inOriginalData(name.UTF8String)) [choices addObject:name];
    }
    skyrim_plugin_directory_free(&directory);
    return @{@"profile":profile[@"id"],
             @"packagesSHA256":HexDigest([[inputs componentsJoinedByString:@","] dataUsingEncoding:NSUTF8StringEncoding]),
             @"pluginsSHA256":HexDigest([[choices componentsJoinedByString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding])};
}

static NSString *GeneratedOutputWarning(NSDictionary *package, NSDictionary *fingerprint) {
    id stored = package[@"generatedFor"];
    if ([stored isEqual:fingerprint]) return nil;
    if ([stored isKindOfClass:NSDictionary.class] && !stored[@"pluginsSHA256"] &&
        [stored[@"profile"] isEqual:fingerprint[@"profile"]] &&
        [stored[@"packagesSHA256"] isEqual:fingerprint[@"packagesSHA256"]])
        return T(@"The original plugin setup was not recorded. Check it before adding these generated files again.",
                 @"取り込み時のプラグイン設定が記録されていません。構成を確認してから生成ファイルを追加し直してください。");
    return T(@"These generated files were added with a different MOD setup. Regenerate for this profile.",
             @"別のMOD構成で追加した生成ファイルです。このプロファイル用に再生成してください。");
}

static NSString *PreparePackageView(NSString *game, NSString *profileID, NSArray<NSString *> *ids) {
    uint64_t signature = 0;
    int signatureError = skyrim_tree_signature(game.fileSystemRepresentation, &signature);
    NSMutableString *keySource = [NSMutableString stringWithFormat:@"v2|%llx|%@", (unsigned long long)signature,
                                   [ids componentsJoinedByString:@","]];
    for (NSString *pid in ids) {
        if (!IsMeshPackage(LoadPackage(pid))) continue;
        NSString *path = [PackageDir(pid) stringByAppendingPathComponent:@"exclude.txt"];
        NSData *ledger = [NSData dataWithContentsOfFile:path];
        if (!ledger.length || ledger.length > (16u << 20)) return nil;
        [keySource appendFormat:@"|mesh:%@", HexDigest(ledger)];
    }
    NSString *key = HexDigest([keySource dataUsingEncoding:NSUTF8StringEncoding]);
    NSString *views = [Base() stringByAppendingPathComponent:@"Views"];
    [NSFileManager.defaultManager createDirectoryAtPath:views withIntermediateDirectories:YES attributes:nil error:NULL];
    NSString *view = [views stringByAppendingPathComponent:profileID];
    NSString *conflicts = [view stringByAppendingString:@".conflicts.tsv"];
    if (!signatureError && skyrim_deploy_matches(view.fileSystemRepresentation,
                                                 conflicts.fileSystemRepresentation, key.UTF8String)) return view;
    NSMutableArray *roots = [NSMutableArray array];
    for (NSString *pid in ids) [roots addObject:[PackageDir(pid) stringByAppendingPathComponent:@"Data"]];
    const char **c = calloc(roots.count, sizeof *c);
    if (c) for (NSUInteger i = 0; i < roots.count; ++i) c[i] = [roots[i] fileSystemRepresentation];
    char err[512] = "";
    NSTimeInterval started = NSDate.date.timeIntervalSince1970;
    int r = signatureError ? signatureError : !c ? ENOMEM :
        skyrim_deploy_build(game.fileSystemRepresentation, c, roots.count, view.fileSystemRepresentation,
                            conflicts.fileSystemRepresentation, key.UTF8String, err, sizeof err);
    free(c);
    fprintf(stderr, "IOS_MODS deploy packages=%lu result=%d seconds=%.3f\n", (unsigned long)ids.count, r,
            NSDate.date.timeIntervalSince1970 - started);
    return r ? nil : view;
}

static NSString *UseOriginalAfterDeploymentFailure(NSString *game) {
    launchWithoutMods = YES; launchHasPackages = NO; launchPlugins = @[];
    launchSetup = nil; launchPackageIds = nil;
    [NSFileManager.defaultManager removeItemAtPath:LaunchPath() error:NULL];
    launchNotice = T(@"Could not prepare the MODs, so the game started without them.", @"MODを準備できなかったため、MODなしで起動しました。");
    return game;
}

static void RecordOmittedLaunchPackages(NSSet<NSString *> *excluded) {
    if (!excluded.count) return;
    NSMutableArray<NSDictionary *> *packages = [NSMutableArray array];
    for (NSDictionary *row in launchSetup[@"packages"]) {
        NSString *pid = row[@"id"];
        if (pid && [excluded containsObject:pid]) {
            NSMutableDictionary *disabled = [row mutableCopy];
            disabled[@"on"] = @NO;
            [packages addObject:disabled];
        } else [packages addObject:row];
    }
    // Recovery reflects what started, while the next-launch profile remains unchanged.
    launchSetup[@"packages"] = packages;
}

#ifdef SKYRIM_IOS_ENB
static void CaptureEnbPackageOrder(NSArray<NSString *> *ordered, NSArray<NSString *> *deployed) {
    NSSet *deployedSet = [NSSet setWithArray:deployed];
    NSMutableArray *retained = [NSMutableArray array];
    for (NSString *pid in ordered) {
        if ([deployedSet containsObject:pid] || IsEnbPresetPackage(LoadPackage(pid))) [retained addObject:pid];
    }
    launchEnbPackageIds = [retained copy];
}
#endif

NSString *skyrim_mods_prepare_game(NSString *game, BOOL arabicText) {
    EnsureState();
    originalGameDirectory = game;
    launchPackageIds = nil;
    NSMutableDictionary *profile = RunningProfile();
    NSArray<NSString *> *selectedIds = launchWithoutMods ? @[] : EnabledPackageIdsForText(profile, arabicText);
    NSMutableArray<NSString *> *selectedGameIds = [NSMutableArray array];
    for (NSString *pid in selectedIds)
        if (!IsEnbPresetPackage(LoadPackage(pid))) [selectedGameIds addObject:pid];
    NSMutableArray<NSString *> *ids = [selectedGameIds mutableCopy];
    NSString *meshNotice = launchWithoutMods ? nil : MeshPrepareLaunch(ids);
#ifdef SKYRIM_IOS_ENB
    CaptureEnbPackageOrder(selectedIds, ids);
#endif
    if (meshNotice) launchNotice = launchNotice ? [launchNotice stringByAppendingFormat:@"\n%@", meshNotice] : meshNotice;
    launchHasPackages = ids.count > 0;
    launchPluginListFailed = NO;
    if (launchWithoutMods) launchPlugins = @[];
    if (!ids.count && !AnyOn(launchPlugins)) {
        /* Consume a previous MOD run once. A fresh/vanilla launch creates
         * no marker and leaves the guest input and chosen profile as-is. */
        if ([NSFileManager.defaultManager fileExistsAtPath:LaunchPath()])
            [NSFileManager.defaultManager removeItemAtPath:LaunchPath() error:NULL];
        launchSetup = nil;
        return game;
    }
    /* Changes made in Settings during this session apply to the next
     * launch. Retain an independent copy of what actually started. */
    launchSetup = [@{@"packages":[[NSArray alloc] initWithArray:profile[@"packages"] copyItems:YES],
                     @"plugins":[[NSArray alloc] initWithArray:profile[@"plugins"] copyItems:YES]} mutableCopy];
    if (selectedGameIds.count != ids.count) {
        NSMutableSet<NSString *> *excluded = [NSMutableSet setWithArray:selectedGameIds];
        [excluded minusSet:[NSSet setWithArray:ids]];
        RecordOmittedLaunchPackages(excluded);
    }
    if (!WriteJSON(@{@"profile":profile[@"id"], @"hadMods":@YES, @"healthy":@NO, @"backgrounded":@NO,
                     @"started":@(NSDate.date.timeIntervalSince1970)}, LaunchPath())) {
        launchWithoutMods = YES; launchHasPackages = NO; launchPlugins = @[]; launchSetup = nil;
        launchNotice = T(@"Could not record the MOD setup for recovery. Started without MODs.",
                         @"復旧用のMOD構成を記録できなかったため、MODなしで起動しました。");
        return game;
    }
    [NSNotificationCenter.defaultCenter addObserverForName:UIApplicationDidEnterBackgroundNotification object:nil
        queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) {
        (void)n;
        NSMutableDictionary *l = MutableJSON([NSData dataWithContentsOfFile:LaunchPath()]);
        if ([l isKindOfClass:NSMutableDictionary.class]) { l[@"backgrounded"] = @YES; WriteJSON(l, LaunchPath()); }
    }];
    if (!ids.count) return game;
    NSDictionary *fingerprint = nil;
    for (NSString *packageID in ids) {
        NSDictionary *package = LoadPackage(packageID);
        if (!package[@"generatedFor"]) continue;
        if (!fingerprint) fingerprint = GeneratedInputFingerprint(profile, ids);
        NSString *warning = GeneratedOutputWarning(package, fingerprint);
        if (warning) {
            NSString *message = [NSString stringWithFormat:@"%@ — %@", package[@"name"] ?: @"MOD", warning];
            launchNotice = launchNotice ? [launchNotice stringByAppendingFormat:@"\n%@", message] : message;
            break;
        }
    }
    NSString *view = PreparePackageView(game, profile[@"id"], ids);
    if (!view) return UseOriginalAfterDeploymentFailure(game);
    launchPackageIds = [ids copy];
    return view;
}

NSString *skyrim_mods_exclude_failed_arabic_text(NSString *gameView) {
    if (!launchPackageIds.count) return gameView;
    NSMutableArray<NSString *> *ids = [NSMutableArray array];
    NSMutableSet<NSString *> *excluded = [NSMutableSet set];
    for (NSString *pid in launchPackageIds) {
        if (IsReviewedArabicTextPack(LoadPackage(pid))) [excluded addObject:pid];
        else [ids addObject:pid];
    }
    if (!excluded.count) return gameView;

    NSString *meshNotice = MeshPrepareLaunch(ids);
    if (meshNotice) launchNotice = launchNotice ? [launchNotice stringByAppendingFormat:@"\n%@", meshNotice] : meshNotice;
    [excluded addObjectsFromArray:launchPackageIds];
    [excluded minusSet:[NSSet setWithArray:ids]];
    NSString *view = ids.count ? PreparePackageView(originalGameDirectory, activeProfile, ids) : originalGameDirectory;
    if (!view) return UseOriginalAfterDeploymentFailure(originalGameDirectory);
    launchPackageIds = [ids copy];
    launchHasPackages = ids.count > 0;
#ifdef SKYRIM_IOS_ENB
    CaptureEnbPackageOrder(launchEnbPackageIds, ids);
#endif
    RecordOmittedLaunchPackages(excluded);
    if (!AnyOn(launchPlugins)) skyrim_mods_no_plugin_loaded();
    return view;
}

/* Skyrim LE Arabic falta uses English filenames. Pin the user-provided archive
 * and the base game, Update and Interface files, in this order. DLC string
 * tables are used by the game only when their own ESMs are present. */
static BOOL ArabicTextFilesMatch(const char *data) {
    static const struct { const char *file; off_t bytes; } files[] = {
        {"FontConfig.txt", 1066}, {"fonts_en.swf", 1652614},
        {"fonts_en2.swf", 74230}, {"Translate_english.txt", 54102},
        {"Skyrim_english.STRINGS", 1331960}, {"Skyrim_english.DLSTRINGS", 2894890},
        {"Skyrim_english.ILSTRINGS", 5361511}, {"Update_english.STRINGS", 46963},
        {"Update_english.DLSTRINGS", 136390}, {"Update_english.ILSTRINGS", 25947},
    };
    char interfaceDir[PATH_MAX], stringsDir[PATH_MAX], path[PATH_MAX];
    if (skyrim_plugin_child_path(data, "Interface", interfaceDir, sizeof interfaceDir) != 1 ||
        skyrim_plugin_child_path(data, "Strings", stringsDir, sizeof stringsDir) != 1) return NO;
    CC_SHA256_CTX hash;
    if (CC_SHA256_Init(&hash) != 1) return NO;
    unsigned char buffer[16384], digest[CC_SHA256_DIGEST_LENGTH];
    for (size_t i = 0; i < sizeof files / sizeof *files; ++i) {
        if (skyrim_plugin_child_path(i < 4 ? interfaceDir : stringsDir, files[i].file, path, sizeof path) != 1)
            return NO;
        int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0) return NO;
        struct stat st;
        BOOL valid = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size == files[i].bytes;
        off_t remaining = files[i].bytes;
        while (valid && remaining > 0) {
            size_t count = remaining < (off_t)sizeof buffer ? (size_t)remaining : sizeof buffer;
            ssize_t got = read(fd, buffer, count);
            if (got < 0 && errno == EINTR) continue;
            valid = got > 0 && CC_SHA256_Update(&hash, buffer, (CC_LONG)got) == 1;
            if (valid) remaining -= got;
        }
        if (close(fd) || !valid) return NO;
    }
    static const unsigned char expected[] = {
        0xef, 0x16, 0x4e, 0x51, 0x0c, 0x30, 0x91, 0x5e, 0xb6, 0x79, 0x79, 0x0b, 0xf2, 0x95, 0xce, 0x21,
        0x2a, 0xa8, 0x9a, 0x9e, 0x72, 0xea, 0x0f, 0x2a, 0x38, 0x67, 0xe6, 0xd4, 0x1c, 0x20, 0x6e, 0x9c,
    };
    return CC_SHA256_Final(digest, &hash) == 1 && !memcmp(digest, expected, sizeof digest);
}

unsigned skyrim_mods_arabic_text_status(NSString *gameView) {
    for (NSString *pid in launchPackageIds) {
        NSDictionary *package = LoadPackage(pid);
        if (!IsReviewedArabicTextPack(package)) continue;
        char data[PATH_MAX];
        return skyrim_plugin_child_path(gameView.fileSystemRepresentation, "Data", data, sizeof data) == 1 &&
            ArabicTextFilesMatch(data) ? SKYRIM_ARABIC_MOD_READY : SKYRIM_ARABIC_MOD_OVERRIDDEN;
    }
    return SKYRIM_ARABIC_MOD_OFF;
}

#if defined(SKYRIM_IOS_CLASSIC_SKSE) && defined(SKYRIM_IOS_SKSE_DLL_PROBE)
static int AcquirePapyrusInputs(SkyrimPapyrusInputs *inputs, BOOL forPlay) {
    if (!inputs) return EINVAL;
    *inputs = (SkyrimPapyrusInputs){.settings_fd = -1, .game_fd = -1};
    if (![NSThread isMainThread]) return EPERM;
    BOOL allowed = [launchSetup[@"skyuiTrial"] isEqual:@YES];
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    if (forPlay) allowed = SettingsLaunchAllowed();
#else
    (void)forPlay;
#endif
    if (!allowed || launchWithoutMods || launchPluginListFailed || !ValidId(activeProfile) ||
        !launchPackageIds.count) return ENOENT;

    NSString *directory = CanonicalSupportPath(Base());
    if (!directory.length) return ENOENT;
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
#ifdef O_NOFOLLOW_ANY
    flags |= O_NOFOLLOW_ANY;
#else
    flags |= O_NOFOLLOW;
#endif
    int support = open(directory.fileSystemRepresentation, flags);
    if (support < 0) return errno;
    NSArray<NSString *> *packages = launchPackageIds;
    const char **ids = calloc(packages.count, sizeof *ids);
    int result = ENOMEM;
    if (ids) {
        for (NSUInteger i = 0; i < packages.count; ++i) ids[i] = [packages[i] UTF8String];
        result = skyrim_papyrus_inputs_open(support, activeProfile.UTF8String, ids, packages.count, inputs);
        free(ids);
    }
    close(support);
    return result;
}

int skyrim_mods_acquire_papyrus_inputs(SkyrimPapyrusInputs *inputs) {
    return AcquirePapyrusInputs(inputs, NO);
}
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
int skyrim_mods_acquire_settings_for_play(SkyrimPapyrusInputs *inputs) {
    int error = AcquirePapyrusInputs(inputs, YES);
    if (!inputs) return error;
    if (!error) {
        if (!inputs->util_pex) papyrusLaunch.util = PAPYRUS_UTIL_SCRIPT;
        if (!inputs->storage_pex_owned && papyrusLaunch.storage == PAPYRUS_UNEXPLAINED)
            papyrusLaunch.storage = PAPYRUS_STORAGE_SCRIPT;
    } else {
        switch (inputs->problem) {
            case SKYRIM_PAPYRUS_DLL_ABSENT: papyrusLaunch.common = PAPYRUS_NO_DLL; break;
            case SKYRIM_PAPYRUS_JSON_ABSENT: papyrusLaunch.common = PAPYRUS_NO_JSON_SCRIPT; break;
            case SKYRIM_PAPYRUS_PAIR_UNCONFIRMED: papyrusLaunch.common = PAPYRUS_UNVERIFIED_PAIR; break;
            default: break;
        }
    }
    return error;
}

void skyrim_mods_note_papyrus_status(SkyrimPapyrusCallStatus status, bool storage) {
    if (status == PAPYRUS_GAME_IDENTITY || status == PAPYRUS_PAIR_API)
        papyrusLaunch.common = status;
    else if (status == PAPYRUS_SCRIPT_API) {
        if (storage) papyrusLaunch.storage = status;
        else papyrusLaunch.util = status;
    }
}
#endif
#endif

NSString *skyrim_mods_launch_notice(void) { return launchNotice; }
void skyrim_mods_report_mesh_launch(void) {
    BOOL applied = NO;
    for (NSString *pid in launchPackageIds) {
        if (IsMeshPackage(LoadPackage(pid))) {
            applied = YES;
            break;
        }
    }
    fprintf(stderr, "IOS_MESHOPT final applied=%d\n", applied);
}

BOOL skyrim_mods_manages_plugins(void) {
    if (launchWithoutMods) return NO;
    if (AnyOn(launchPlugins)) return YES;
    /* A data-only MOD profile can also opt out of an inherited DLC. */
    if (launchHasPackages)
        for (NSDictionary *choice in launchPlugins)
            if (skyrim_plugin_dlc_bit([choice[@"name"] UTF8String])) return YES;
    return NO;
}
NSArray<NSDictionary *> *skyrim_mods_launch_plugin_choices(void) { return launchWithoutMods ? @[] : launchPlugins; }
void skyrim_mods_plugin_list_failed(void) { launchPluginListFailed = YES; }
void skyrim_mods_no_plugin_loaded(void) {
    if (launchHasPackages || !launchSetup) return;
    launchSetup = nil;
    [NSFileManager.defaultManager removeItemAtPath:LaunchPath() error:NULL];
}

static NSArray<NSDictionary *> *PluginChoiceSnapshot(NSDictionary *profile) {
    NSMutableArray<NSDictionary *> *out = [NSMutableArray array];
    for (id row in profile[@"plugins"]) {
        if (![row isKindOfClass:NSDictionary.class] || ![row[@"name"] isKindOfClass:NSString.class]) continue;
        [out addObject:@{@"name":row[@"name"], @"on":@([row[@"on"] boolValue])}];
    }
    return out;
}

NSDictionary *skyrim_mods_plugin_editor_snapshot(void) {
    EnsureState();
    NSDictionary *profile = SelectedProfile();
    NSSet<NSString *> *disabled = DisabledPluginNames(profile);
    NSMutableDictionary<NSString *, NSString *> *available = [NSMutableDictionary dictionary];
    char resolved[PATH_MAX];
    if (originalGameDirectory &&
        skyrim_plugin_child_path(originalGameDirectory.fileSystemRepresentation, "Data", resolved, sizeof resolved) == 1) {
        SkyrimPluginDirectory snapshot;
        NSMutableArray<NSString *> *files = [NSMutableArray array];
        if (skyrim_plugin_directory_read(resolved, &snapshot) == 0) {
            for (size_t i = 0; i < snapshot.count; ++i) [files addObject:@(snapshot.names[i])];
            skyrim_plugin_directory_free(&snapshot);
        } else {
            for (NSString *name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:@(resolved) error:NULL])
                if (skyrim_plugin_file_present(resolved, name.UTF8String)) [files addObject:name];
        }
        for (NSString *name in files) {
            NSString *key = name.lowercaseString;
            if (![disabled containsObject:key] && !skyrim_plugin_is_base(name.UTF8String)) available[key] = name;
        }
    }
    for (NSString *pid in EnabledPackageIds(profile)) {
        for (id name in LoadPackage(pid)[@"plugins"]) {
            if ([name isKindOfClass:NSString.class] && skyrim_plugin_name_valid([name UTF8String]) &&
                !skyrim_plugin_is_base([name UTF8String]))
                available[[name lowercaseString]] = name;
        }
    }
    unsigned inheritedDlc = 0;
    int dlcError = skyrim_plugin_read_profile_dlc(ProfileDir(profile).fileSystemRepresentation, &inheritedDlc);
    return @{@"profile":profile[@"id"], @"title":ProfileName(profile), @"runningTitle":ProfileName(RunningProfile()),
             @"choices":PluginChoiceSnapshot(profile), @"available":available,
             @"dlc":@(inheritedDlc), @"dlcReadable":@(dlcError == 0)};
}

BOOL skyrim_mods_commit_plugin_choices(NSString *profileID, NSArray<NSDictionary *> *expected,
                                       NSArray<NSDictionary *> *rows) {
    EnsureState();
    NSMutableDictionary *profile = SelectedProfile();
    if (![profile[@"id"] isEqual:profileID] || ![PluginChoiceSnapshot(profile) isEqualToArray:expected]) return NO;
    id previous = profile[@"plugins"];
    NSMutableArray *out = [NSMutableArray arrayWithCapacity:rows.count];
    for (NSDictionary *row in rows) [out addObject:[row mutableCopy]];
    profile[@"plugins"] = out;
    if (SaveState()) return YES;
    profile[@"plugins"] = previous;
    return NO;
}

void skyrim_mods_frame(uint64_t frames) {
    if (!launchSetup || healthyMarked || frames < 1800) return;
    healthyMarked = YES;
    NSMutableDictionary *l = MutableJSON([NSData dataWithContentsOfFile:LaunchPath()]);
    if ([l isKindOfClass:NSMutableDictionary.class]) { l[@"healthy"] = @YES; WriteJSON(l, LaunchPath()); }
    if (launchWithoutMods || launchPluginListFailed || !state) return;
    NSMutableDictionary *p = RunningProfile();
    p[@"lastGood"] = launchSetup;
    SaveState();
}

/* ---- import ------------------------------------------------------------ */
static dispatch_queue_t ImportQueue(void) {
    static dispatch_queue_t q;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ q = dispatch_queue_create("SkyrimIOS.mod-import", DISPATCH_QUEUE_SERIAL); });
    return q;
}
/* The game overlay sits behind Settings. Keep the latest import message in
 * the MOD menu, including after dismissal of a document picker or installer. */
static NSString *const ImportNoticeChanged = @"SKModImportNoticeChanged";
static NSString *lastImportNotice; /* main thread */
static void Notice(NSString *text) {
    void (^publish)(void) = ^{
        lastImportNotice = [text copy];
        [NSNotificationCenter.defaultCenter postNotificationName:ImportNoticeChanged object:nil];
        skyrim_mobile_show_notice(text);
    };
    if (NSThread.isMainThread) publish();
    else dispatch_async(dispatch_get_main_queue(), publish);
}
static NSString *FileDigest(NSString *path) {
    FILE *f = fopen(path.fileSystemRepresentation, "rb");
    if (!f) return nil;
    CC_SHA256_CTX ctx; CC_SHA256_Init(&ctx);
    unsigned char buf[1 << 16]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) CC_SHA256_Update(&ctx, buf, (CC_LONG)n);
    BOOL complete = !ferror(f);
    if (fclose(f) || !complete) return nil;
    unsigned char d[CC_SHA256_DIGEST_LENGTH]; CC_SHA256_Final(d, &ctx);
    NSMutableString *s = [NSMutableString string];
    for (int i = 0; i < CC_SHA256_DIGEST_LENGTH; ++i) [s appendFormat:@"%02x", d[i]];
    return s;
}
static NSNumber *AvailableVolumeCapacity(void) {
    NSString *path = Base();
    NSURL *url = [NSURL fileURLWithPath:path isDirectory:YES];
    id capacity = nil;
    if (![url getResourceValue:&capacity forKey:NSURLVolumeAvailableCapacityForImportantUsageKey error:NULL] ||
        ![capacity isKindOfClass:NSNumber.class] || [capacity longLongValue] < 0)
        capacity = [NSFileManager.defaultManager attributesOfFileSystemForPath:path error:NULL][NSFileSystemFreeSize];
    return [capacity isKindOfClass:NSNumber.class] && [capacity longLongValue] >= 0 ? capacity : nil;
}
static BOOL ImportSpaceAvailable(uint64_t bytes) {
    NSNumber *capacity = AvailableVolumeCapacity();
    if (!capacity) {
        Notice(T(@"Could not check the free space for this MOD.", @"このMODの追加に必要な空き容量を確認できませんでした。"));
        return NO;
    }
    if (bytes > SKYRIM_ZIP_MAX_TOTAL || bytes + (256ull << 20) > [capacity unsignedLongLongValue]) {
        Notice(T(@"Not enough free space on this iPhone for this MOD.", @"このMODを入れるための空き容量が足りません。"));
        return NO;
    }
    return YES;
}
static NSArray<NSString *> *PluginsIn(NSString *data) {
    NSMutableArray *out = [NSMutableArray array];
    for (NSString *name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:data error:NULL]) {
        NSString *ext = name.pathExtension.lowercaseString;
        if ([ext isEqualToString:@"esp"] || [ext isEqualToString:@"esm"]) [out addObject:name];
    }
    return [out sortedArrayUsingSelector:@selector(caseInsensitiveCompare:)];
}

/* Inspect / convert a staged package in place before it is published.
 * Returns NO with *message to refuse the package. */
static unsigned TextureLimit(void) {
    id v = [NSUserDefaults.standardUserDefaults objectForKey:@"mods-texture-max"];
    return [v isKindOfClass:NSNumber.class] ? [v unsignedIntValue] : 2048;
}

static void RecordExtractedTexture(const char *relative, int fd, void *context) {
    const char *ext = strrchr(relative, '.');
    if (!ext || strcasecmp(ext, ".dds")) return;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size < 128 || st.st_size > (512u << 20)) return;
    NSString *key = [NSString stringWithUTF8String:relative];
    if (!key) return;
    SkyrimFileGeneration value = skyrim_file_generation(&st);
    NSMutableDictionary *observed = (__bridge NSMutableDictionary *)context;
    observed[key] = [NSData dataWithBytes:&value length:sizeof value];
}

static const NSInteger PackageFileCheckVersion = 2;

/* Inspect only the installed layout. Conversion belongs exclusively to import. */
static NSDictionary *ScanPackageFiles(NSString *data) {
    SkyrimModReport r;
    if (!data.length || skyrim_mod_analyze(data.fileSystemRepresentation, &r)) return nil;
    return @{@"scanVersion":@(PackageFileCheckVersion), @"incomplete":@(r.incomplete), @"plugins":@(r.plugins), @"sePlugins":@(r.se_plugins), @"esl":@(r.esl), @"bsas":@(r.bsas),
        @"seBsas":@(r.se_bsas), @"foreignBsas":@(r.foreign_bsas), @"textures":@(r.textures), @"dx10":@(r.dx10_textures),
        @"bc7":@(r.bc7_textures), @"tex4k":@(r.textures_4k), @"noMips":@(r.textures_no_mips), @"maxTexture":@(r.max_texture),
        @"textureMB":@(r.texture_bytes >> 20), @"meshes":@(r.meshes), @"seMeshes":@(r.se_meshes), @"foreignMeshes":@(r.foreign_meshes),
        @"hkx64":@(r.hkx_64bit), @"scripts":@(r.scripts), @"skseScripts":@(r.skse_scripts), @"mcm":@(r.mcm_scripts), @"skseDlls":@(r.skse_dlls),
        @"unknownTextures":@(r.textures_unknown), @"textureBytes":@(r.texture_bytes)};
}

static BOOL ProcessStaged(NSString *data, NSMutableDictionary *package, NSDictionary<NSString *, NSData *> *observed,
                          NSString **message) {
    (void)message;
    NSFileManager *fm = NSFileManager.defaultManager;
    NSMutableDictionary *opt = [NSMutableDictionary dictionary];
    BOOL optimize = ![NSUserDefaults.standardUserDefaults boolForKey:@"mods-optimize-off"];
    /* Special Edition archives become loose files the classic engine reads. */
    unsigned extracted = 0, archives = 0;
    for (NSString *name in [fm contentsOfDirectoryAtPath:data error:NULL]) {
        if (!optimize || ![name.pathExtension.lowercaseString isEqualToString:@"bsa"]) continue;
        NSString *path = [data stringByAppendingPathComponent:name];
        NSData *head = [[NSFileHandle fileHandleForReadingAtPath:path] readDataOfLength:8];
        if (head.length < 8 || skyrim_bsa_version(head.bytes, head.length) != 105) continue;
        unsigned files = 0;
        if (!skyrim_bsa_extract_se(path.fileSystemRepresentation, data.fileSystemRepresentation, &files)) {
            [fm removeItemAtPath:path error:NULL]; ++archives; extracted += files;
        }
    }
    opt[@"seArchives"] = @(archives); opt[@"seArchiveFiles"] = @(extracted);
    if (optimize) {
        NSMutableArray<NSString *> *textures = [NSMutableArray array];
        NSDirectoryEnumerator *en = [fm enumeratorAtPath:data];
        for (NSString *rel in en)
            if ([rel.pathExtension.lowercaseString isEqualToString:@"dds"]) [textures addObject:rel];
        unsigned *counts = calloc(SKYRIM_TEX_ERROR + 1, sizeof *counts);   /* shared with the block */
        unsigned limit = TextureLimit();
        NSObject *lock = [NSObject new];
        NSUInteger total = counts ? textures.count : 0;
        __block NSUInteger done = 0;
        /* At most two textures at once: imports can run while the game is
         * playing, and a decoded 4K texture alone needs 64 MB. */
        dispatch_semaphore_t slots = dispatch_semaphore_create(2);
        dispatch_group_t group = dispatch_group_create();
        dispatch_queue_t workers = dispatch_get_global_queue(QOS_CLASS_UTILITY, 0);
        for (NSUInteger i = 0; i < total; ++i) {
            dispatch_semaphore_wait(slots, DISPATCH_TIME_FOREVER);
            dispatch_group_async(group, workers, ^{
            NSString *rel = textures[i];
            NSString *path = [data stringByAppendingPathComponent:rel];
            NSData *stamp = observed[rel];
            SkyrimFileGeneration verified;
            BOOL known = stamp.length == sizeof verified;
            if (known) [stamp getBytes:&verified length:sizeof verified];
            int action = skyrim_texture_optimize_staged(path.fileSystemRepresentation, limit, known ? &verified : NULL);
            @synchronized (lock) {
                ++counts[action];
                if (++done % 500 == 0)
                    Notice([NSString stringWithFormat:T(@"Optimizing textures… %lu / %lu", @"テクスチャを最適化中… %lu / %lu"), (unsigned long)done, (unsigned long)total]);
            }
            dispatch_semaphore_signal(slots);
            });
        }
        dispatch_group_wait(group, DISPATCH_TIME_FOREVER);
        if (!counts) counts = calloc(SKYRIM_TEX_ERROR + 1, sizeof *counts);
        if (!counts) return YES;
        opt[@"trimmed"] = @(counts[SKYRIM_TEX_TRIMMED]); opt[@"reheadered"] = @(counts[SKYRIM_TEX_REHEADERED]);
        opt[@"transcoded"] = @(counts[SKYRIM_TEX_TRANSCODED]); opt[@"unsupported"] = @(counts[SKYRIM_TEX_UNSUPPORTED]);
        opt[@"failed"] = @(counts[SKYRIM_TEX_ERROR]); opt[@"limit"] = @(limit);
        free(counts);
    }
    package[@"optimized"] = opt;
    package[@"report"] = ScanPackageFiles(data) ?: @{@"scanVersion":@(PackageFileCheckVersion), @"incomplete":@YES};
    return YES;
}

static BOOL ProfileHasPackage(NSDictionary *profile, NSString *packageID) {
    for (NSDictionary *row in profile[@"packages"])
        if ([row[@"id"] isEqual:packageID]) return YES;
    return NO;
}

/* Main-thread only. Both new and known packages use this profile transaction. */
static void AttachPackage(NSMutableDictionary *profile, NSDictionary *package) {
    NSString *name = [package[@"name"] isKindOfClass:NSString.class] ? package[@"name"] : @"MOD";
    if (!profile) {
        Notice([NSString stringWithFormat:T(@"%@ is installed, but the selected profile was removed.",
            @"%@ は取り込み済みですが、選んだプロファイルが削除されています。"), name]);
        return;
    }
    NSString *profileName = ProfileName(profile);
    NSString *packageID = package[@"id"];
    if (ProfileHasPackage(profile, packageID)) {
        Notice([NSString stringWithFormat:T(@"%@ is already in %@.", @"%@ は「%@」に追加済みです。"),
            name, profileName]);
        return;
    }

    NSMutableArray *oldPackages = profile[@"packages"];
    NSMutableArray *oldPlugins = profile[@"plugins"];
    NSMutableArray *packages = [oldPackages mutableCopy];
    NSMutableArray *plugins = [oldPlugins mutableCopy];
    [packages addObject:[@{@"id":packageID, @"on":@YES} mutableCopy]];
    NSMutableSet *configured = [NSMutableSet set];
    for (NSDictionary *row in oldPlugins)
        if ([row isKindOfClass:NSDictionary.class] && [row[@"name"] isKindOfClass:NSString.class])
            [configured addObject:[row[@"name"] lowercaseString]];
    NSArray *names = [package[@"plugins"] isKindOfClass:NSArray.class] ? package[@"plugins"] : @[];
    for (NSString *plugin in names) {
        if (![plugin isKindOfClass:NSString.class] || !plugin.length) continue;
        NSString *key = plugin.lowercaseString;
        if ([configured containsObject:key]) continue;
        [plugins addObject:[@{@"name":plugin, @"on":@YES} mutableCopy]];
        [configured addObject:key];
    }

    profile[@"packages"] = packages;
    profile[@"plugins"] = plugins;
    if (!SaveState()) {
        profile[@"packages"] = oldPackages;
        profile[@"plugins"] = oldPlugins;
        Notice([NSString stringWithFormat:T(@"Could not add %@ to %@.",
            @"%@ を「%@」に追加できませんでした。"), name, profileName]);
        return;
    }
    [NSNotificationCenter.defaultCenter postNotificationName:@"SKModsChanged" object:nil];
    NSString *added = [NSString stringWithFormat:T(@"Added %@ to profile \"%@\". Save your game, then fully close and reopen the app.",
        @"%@ をプロファイル「%@」に追加しました。ゲーム内で保存し、アプリを完全終了して開き直すと反映します。"), name, profileName];
    if (IsReviewedArabicTextPack(package))
        added = [added stringByAppendingFormat:@"\n%@", T(
            @"Choose العربية under Settings → Game text, then restart the app.",
            @"設定の「ゲームのテキスト」で「العربية」を選び、アプリを再起動してください。")];
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    BOOL providesSkyUI = NO;
    for (id plugin in names) if ([plugin isKindOfClass:NSString.class] && [[plugin lowercaseString] isEqualToString:@"skyui.esp"]) providesSkyUI = YES;
    NSString *skyuiWarning = providesSkyUI ? SkyUIRequirementText(SkyUIRequirementsFor(EnabledPackageIds(profile))) : nil;
    if (skyuiWarning) added = [added stringByAppendingFormat:@"\n%@", skyuiWarning];
#endif
    if (IsEnbPresetPackage(package))
        added = [added stringByAppendingFormat:@"\n%@", EnbPresetGuidance()];
    Notice(added);
}

static BOOL ReuseInstalledArchive(NSString *digest, NSString *targetProfileID) {
    if (!digest.length) return NO;
    NSMutableArray<NSString *> *matchingIDs = [NSMutableArray array];
    for (NSDictionary *candidate in InstalledPackages())
        if ([candidate[@"sha256"] isEqual:digest]) [matchingIDs addObject:candidate[@"id"]];
    if (!matchingIDs.count) return NO;

    __block BOOL handled = NO;
    dispatch_sync(dispatch_get_main_queue(), ^{
        EnsureState();
        NSMutableDictionary *profile = ProfileById(targetProfileID);
        NSDictionary *match = nil;
        BOOL ambiguous = NO;
        for (NSString *packageID in matchingIDs) {
            NSDictionary *candidate = LoadPackage(packageID);
            if (![candidate[@"sha256"] isEqual:digest]) continue;
            if (ProfileHasPackage(profile, packageID)) {
                match = candidate;
                ambiguous = NO;
                break;
            }
            ambiguous |= match != nil;
            match = candidate;
        }
        if (!match) return; // The installed package changed. Use the staged archive.
        handled = YES;
        if (ambiguous) {
            Notice(T(@"This archive has more than one installed setup.",
                @"このアーカイブは複数の構成で取り込み済みです。"));
            return;
        }
        AttachPackage(profile, match);
    });
    return handled;
}

/* Publish the staged package on the import queue, then attach its immutable
 * metadata to the captured profile on the main thread. */
static void PublishStaged(NSString *staging, NSMutableDictionary *package, NSString *targetProfileID,
                          NSDictionary<NSString *, NSData *> *observedTextures) {
    NSString *data = [staging stringByAppendingPathComponent:@"Data"];
    NSString *message = nil;
#ifdef SKYRIM_IOS_ENB
    if (IsEnbPresetPackage(package)) {
        __attribute__((objc_precise_lifetime)) NSString *preset = [staging stringByAppendingPathComponent:@"EnbPreset"];
        const char *root = preset.fileSystemRepresentation;
        if (enb_preset_find(&root, 1) != 0) {
            skyrim_remove_tree(staging.fileSystemRepresentation);
            Notice(T(@"Could not read the ENB preset.", @"ENBプリセットを読み込めませんでした。"));
            return;
        }
    }
#endif
    if (!ProcessStaged(data, package, observedTextures, &message)) {
        skyrim_remove_tree(staging.fileSystemRepresentation);
        Notice(message ?: T(@"This MOD cannot be used.", @"このMODは使えません。"));
        return;
    }
    package[@"plugins"] = PluginsIn(data);
    if (ArabicTextFilesMatch(data.fileSystemRepresentation)) package[@"arabicText"] = @YES;
    if (!package[@"files"]) {
        unsigned long long files = 0, bytes = 0;
        NSDirectoryEnumerator *en = [NSFileManager.defaultManager enumeratorAtPath:data];
        for (NSString *rel in en) { (void)rel; if ([en.fileAttributes[NSFileType] isEqual:NSFileTypeRegular]) { ++files; bytes += en.fileAttributes.fileSize; } }
        package[@"files"] = @(files); package[@"bytes"] = @(bytes);
    }
    NSString *pid = package[@"id"];
    if (!WriteJSON(package, [staging stringByAppendingPathComponent:@"package.json"]) ||
        rename(staging.fileSystemRepresentation, PackageDir(pid).fileSystemRepresentation)) {
        skyrim_remove_tree(staging.fileSystemRepresentation);
        Notice(T(@"Could not save the MOD.", @"MODを保存できませんでした。"));
        return;
    }
    InvalidatePackages();
    dispatch_async(dispatch_get_main_queue(), ^{
        EnsureState();
        AttachPackage(ProfileById(targetProfileID), package);
    });
}
static NSString *NewStagingWithPrefix(NSString *prefix) {
    NSString *s = [ModsDir() stringByAppendingPathComponent:[prefix stringByAppendingString:NSUUID.UUID.UUIDString]];
    if (![NSFileManager.defaultManager createDirectoryAtPath:[s stringByAppendingPathComponent:@"Data"] withIntermediateDirectories:YES attributes:nil error:NULL]) return nil;
    [[NSURL fileURLWithPath:ModsDir() isDirectory:YES] setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:NULL];
    return s;
}
static NSString *NewStaging(void) { return NewStagingWithPrefix(@".staging-"); }
static BOOL FindBareEnbPreset(const char *const *paths, size_t count, char *prefix, size_t capacity) {
#ifdef SKYRIM_IOS_ENB
    return skyrim_archive_enb_root(paths, count, prefix, capacity) != 0;
#else
    (void)paths; (void)count; (void)prefix; (void)capacity;
    return NO;
#endif
}

static NSString *StagedDataDirectory(NSString *staging, BOOL enbOnly) {
    if (!enbOnly) return [staging stringByAppendingPathComponent:@"Data"];
    NSString *directory = [staging stringByAppendingPathComponent:@"EnbPreset"];
    return [NSFileManager.defaultManager createDirectoryAtPath:directory withIntermediateDirectories:NO
                                                    attributes:nil error:NULL] ? directory : nil;
}

static NSString *ZipErrorText(int status) {
    switch (status) {
    case SKYRIM_ZIP_NOT_ZIP: return T(@"This is not a zip file.", @"zipファイルではありません。");
    case SKYRIM_ZIP_UNSAFE_PATH: case SKYRIM_ZIP_LINK: return T(@"The archive contains unsafe file paths.", @"安全でないファイルパスが含まれています。");
    case SKYRIM_ZIP_ENCRYPTED: return T(@"Password-protected archives are not supported.", @"パスワード付きの圧縮ファイルには対応していません。");
    case SKYRIM_ZIP_UNSUPPORTED: return T(@"This zip uses an unsupported compression method.", @"非対応の圧縮方式のzipです。");
    case SKYRIM_ZIP_DUPLICATE: return T(@"The archive has files that differ only in capitals.", @"大文字・小文字だけ違う同名ファイルが含まれています。");
    case SKYRIM_ZIP_TOO_LARGE: return T(@"The archive is too large.", @"圧縮ファイルが大きすぎます。");
    default: return [NSString stringWithFormat:T(@"Could not read the archive (%s).", @"圧縮ファイルを読めませんでした（%s）。"), skyrim_zip_error_name(status)];
    }
}

/* ---- installers (FOMOD) ---------------------------------------------- */
static NSString *FindModuleConfig(NSString *root) {
    NSDirectoryEnumerator *en = [NSFileManager.defaultManager enumeratorAtPath:root];
    for (NSString *rel in en) {
        if (en.level > 4) { [en skipDescendants]; continue; }
        if ([rel.lastPathComponent caseInsensitiveCompare:@"ModuleConfig.xml"] == NSOrderedSame &&
            [rel.stringByDeletingLastPathComponent.lastPathComponent caseInsensitiveCompare:@"fomod"] == NSOrderedSame)
            return [root stringByAppendingPathComponent:rel];
    }
    return nil;
}

/* Add installed files in this directory and return the unresolved choices. */
static unsigned AddActiveOfficialDlc(NSMutableSet<NSString *> *active, NSString *data, unsigned selected) {
    if (!data || !selected) return selected;
    NSFileManager *fm = NSFileManager.defaultManager;
    for (NSString *name in [fm contentsOfDirectoryAtPath:data error:NULL]) {
        unsigned bit = skyrim_plugin_dlc_bit(name.UTF8String);
        if (!(selected & bit)) continue;
        NSDictionary *attrs = [fm attributesOfItemAtPath:[data stringByAppendingPathComponent:name] error:NULL];
        if (![attrs[NSFileType] isEqual:NSFileTypeRegular]) continue;
        [active addObject:name.lowercaseString];
        selected &= ~bit;
        if (!selected) break;
    }
    return selected;
}

static NSSet<NSString *> *InstallerActivePlugins(NSDictionary *profile) {
    NSMutableSet *active = [NSMutableSet setWithObjects:@"skyrim.esm", @"update.esm", nil];
    unsigned inherited = 0, explicitOn = 0;
    int error = skyrim_plugin_read_profile_dlc(ProfileDir(profile).fileSystemRepresentation, &inherited);
    if (error) fprintf(stderr, "IOS_MODS fomod_dlc_choices_read=%d\n", error);
    for (NSDictionary *row in EffectivePlugins(profile)) {
        NSString *name = row[@"name"];
        unsigned bit = skyrim_plugin_dlc_bit(name.UTF8String);
        inherited &= ~bit;  /* An explicit choice takes precedence even when off. */
        if (![row[@"on"] boolValue]) continue;
        if (bit) explicitOn |= bit;
        else [active addObject:name.lowercaseString];
    }
    char data[PATH_MAX];
    if ((inherited || explicitOn) &&
        skyrim_plugin_child_path(originalGameDirectory.fileSystemRepresentation, "Data", data, sizeof data) == 1)
        explicitOn &= AddActiveOfficialDlc(active, [NSString stringWithUTF8String:data], inherited | explicitOn);
    if (explicitOn) for (NSString *package in EnabledPackageIds(profile)) {
        explicitOn = AddActiveOfficialDlc(active, [PackageDir(package) stringByAppendingPathComponent:@"Data"], explicitOn);
        if (!explicitOn) break;
    }
    return active;
}

/* raw holds the whole extracted archive (inside staging). Shows the installer
 * on the main thread; publishes on the import queue when it finishes. */
static void RunInstallerFromRaw(NSString *staging, NSString *raw, NSMutableDictionary *package, NSString *targetProfileID) {
    NSString *config = FindModuleConfig(raw);
    if (!config) {
        skyrim_remove_tree(staging.fileSystemRepresentation);
        Notice(T(@"The installer file was not found.", @"インストーラーの設定ファイルが見つかりませんでした。"));
        return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
        EnsureState();
        NSDictionary *profile = ProfileById(targetProfileID);
        if (!profile) {
            dispatch_async(ImportQueue(), ^{ skyrim_remove_tree(staging.fileSystemRepresentation); });
            Notice(T(@"The profile for this MOD was removed. Choose a profile and add it again.",
                @"このMODの追加先のプロファイルが削除されました。プロファイルを選び直してから追加してください。"));
            return;
        }
        NSSet *active = InstallerActivePlugins(profile);
        skyrim_fomod_run(package[@"name"] ?: package[@"archive"] ?: @"MOD", raw, config, [staging stringByAppendingPathComponent:@"Data"], active, ^(BOOL installed, NSString *message) {
            dispatch_async(ImportQueue(), ^{
                skyrim_remove_tree(raw.fileSystemRepresentation);
                if (!installed) {
                    skyrim_remove_tree(staging.fileSystemRepresentation);
                    Notice(message ?: T(@"MOD installation canceled.", @"MODの追加を取り消しました。"));
                    return;
                }
                package[@"installer"] = @YES;
                PublishStaged(staging, package, targetProfileID, nil);
            });
        });
    });
}
static BOOL RunInstaller(SkyrimZip *zip, NSMutableDictionary *package, NSString *targetProfileID) {
    NSString *staging = NewStaging();
    if (!staging) return NO;
    NSString *raw = [staging stringByAppendingPathComponent:@"raw"];
    [NSFileManager.defaultManager createDirectoryAtPath:raw withIntermediateDirectories:YES attributes:nil error:NULL];
    int status = SKYRIM_ZIP_OK;
    for (size_t i = 0; i < zip->count && !status; ++i)
        if (!zip->entries[i].is_dir) status = skyrim_zip_extract(zip, i, raw.fileSystemRepresentation, zip->entries[i].path);
    if (status) { skyrim_remove_tree(staging.fileSystemRepresentation); Notice(ZipErrorText(status)); return YES; }
    RunInstallerFromRaw(staging, raw, package, targetProfileID);
    return YES;
}

/* 7z / rar through libarchive, when the build provides it. */
static BOOL ImportOther(NSString *path, NSString *name, NSString *digest, NSString *targetProfileID) {
    NSString *ext = name.pathExtension.lowercaseString;
    if (![ext isEqualToString:@"7z"] && ![ext isEqualToString:@"rar"]) return NO;
#ifdef SKYRIM_HAVE_LIBARCHIVE
    SkyrimArchiveList list;
    int status = skyrim_archive_list(path.fileSystemRepresentation, &list);
    if (status) { Notice(ZipErrorText(status)); return YES; }
    if (!ImportSpaceAvailable(list.total)) {
        skyrim_archive_list_free(&list);
        return YES;
    }
    char prefix[1024]; int installer = 0;
    int found = skyrim_mod_data_root((const char *const *)list.paths, list.count, prefix, sizeof prefix, &installer);
    BOOL enbOnly = !found && !installer &&
        FindBareEnbPreset((const char *const *)list.paths, list.count, prefix, sizeof prefix);
    skyrim_archive_list_free(&list);
    NSMutableDictionary *package = [@{@"id":NSUUID.UUID.UUIDString, @"name":name.stringByDeletingPathExtension,
        @"archive":name, @"sha256":digest ?: @"", @"imported":@(NSDate.date.timeIntervalSince1970)} mutableCopy];
    NSString *staging = NewStaging();
    if (!staging) { Notice(T(@"Could not save the MOD.", @"MODを保存できませんでした。")); return YES; }
    size_t files = 0; uint64_t bytes = 0;
    if (installer) {
        NSString *raw = [staging stringByAppendingPathComponent:@"raw"];
        [NSFileManager.defaultManager createDirectoryAtPath:raw withIntermediateDirectories:YES attributes:nil error:NULL];
        status = skyrim_archive_extract(path.fileSystemRepresentation, "", SKYRIM_ARCHIVE_ALL, raw.fileSystemRepresentation, &files, &bytes);
        if (status) { skyrim_remove_tree(staging.fileSystemRepresentation); Notice(ZipErrorText(status)); return YES; }
        RunInstallerFromRaw(staging, raw, package, targetProfileID);
        return YES;
    }
    if (!found && !enbOnly) {
        skyrim_remove_tree(staging.fileSystemRepresentation);
        Notice(T(@"No Skyrim game files were found in this archive.", @"この圧縮ファイルにSkyrimのゲーム用ファイルが見つかりませんでした。"));
        return YES;
    }
    NSString *destination = StagedDataDirectory(staging, enbOnly);
    SkyrimArchiveSelection selection = enbOnly ? SKYRIM_ARCHIVE_ENB_PRESET : SKYRIM_ARCHIVE_GAME_DATA;
    NSMutableDictionary *observed = enbOnly || [NSUserDefaults.standardUserDefaults boolForKey:@"mods-optimize-off"] ?
        nil : [NSMutableDictionary dictionary];
    status = destination ? skyrim_archive_extract_observed(path.fileSystemRepresentation, prefix, selection,
        destination.fileSystemRepresentation, &files, &bytes, observed ? RecordExtractedTexture : NULL,
        (__bridge void *)observed) : SKYRIM_ZIP_WRITE;
    if (status) { skyrim_remove_tree(staging.fileSystemRepresentation); Notice(ZipErrorText(status)); return YES; }
    package[@"files"] = @(files); package[@"bytes"] = @(bytes); package[@"dataPrefix"] = @(prefix);
    if (enbOnly) package[@"enbPresetOnly"] = @YES;
    PublishStaged(staging, package, targetProfileID, observed);
    return YES;
#else
    (void)path; (void)digest; (void)targetProfileID;
    Notice(T(@"This build cannot open 7z or RAR archives. Choose a ZIP file or folder.",
             @"このビルドは7z・RAR形式に対応していません。ZIPファイルまたはフォルダを選んでください。"));
    return YES;
#endif
}

static void ImportZip(NSString *path, NSString *name, NSString *digest, NSString *targetProfileID) {
    SkyrimZip zip;
    int status = skyrim_zip_open(path.fileSystemRepresentation, &zip);
    if (status) { Notice(ZipErrorText(status)); return; }
    NSMutableDictionary *package = [@{@"id":NSUUID.UUID.UUIDString, @"name":name.stringByDeletingPathExtension,
        @"archive":name, @"sha256":digest ?: @"", @"imported":@(NSDate.date.timeIntervalSince1970)} mutableCopy];
    if (!ImportSpaceAvailable(zip.total)) {
        skyrim_zip_close(&zip);
        return;
    }
    const char **paths = calloc(zip.count ? zip.count : 1, sizeof *paths);
    if (!paths) { skyrim_zip_close(&zip); Notice(ZipErrorText(SKYRIM_ZIP_NO_MEMORY)); return; }
    size_t n = 0;
    for (size_t i = 0; i < zip.count; ++i) if (!zip.entries[i].is_dir) paths[n++] = zip.entries[i].path;
    char prefix[1024]; int installer = 0;
    int found = skyrim_mod_data_root(paths, n, prefix, sizeof prefix, &installer);
    BOOL enbOnly = !found && !installer && FindBareEnbPreset(paths, n, prefix, sizeof prefix);
    free(paths);
    if (installer && RunInstaller(&zip, package, targetProfileID)) { skyrim_zip_close(&zip); return; }
    if (!found && !enbOnly) {
        skyrim_zip_close(&zip);
        Notice(installer ? T(@"This MOD needs its installer, which is not available in this version.", @"このMODはインストーラーが必要ですが、この版では使えません。")
                         : T(@"No Skyrim game files were found in this archive.", @"この圧縮ファイルにSkyrimのゲーム用ファイルが見つかりませんでした。"));
        return;
    }
    NSString *staging = NewStaging();
    if (!staging) { skyrim_zip_close(&zip); Notice(T(@"Could not save the MOD.", @"MODを保存できませんでした。")); return; }
    NSString *data = StagedDataDirectory(staging, enbOnly);
    SkyrimArchiveSelection selection = enbOnly ? SKYRIM_ARCHIVE_ENB_PRESET : SKYRIM_ARCHIVE_GAME_DATA;
    if (!data) status = SKYRIM_ZIP_WRITE;
    size_t files = 0;
    uint64_t bytes = 0;
    NSMutableDictionary *observed = enbOnly || [NSUserDefaults.standardUserDefaults boolForKey:@"mods-optimize-off"] ?
        nil : [NSMutableDictionary dictionary];
    for (size_t i = 0; i < zip.count && !status; ++i) {
        SkyrimZipEntry *e = &zip.entries[i];
        if (e->is_dir) continue;
        const char *rel = skyrim_archive_selected_path(e->path, prefix, selection);
        if (!rel) continue;
        status = skyrim_zip_extract_observed(&zip, i, data.fileSystemRepresentation, rel,
                                              observed ? RecordExtractedTexture : NULL, (__bridge void *)observed);
        ++files; bytes += e->size;
    }
    skyrim_zip_close(&zip);
    if (status) { skyrim_remove_tree(staging.fileSystemRepresentation); Notice(ZipErrorText(status)); return; }
    package[@"files"] = @(files); package[@"bytes"] = @(bytes);
    package[@"dataPrefix"] = [NSString stringWithUTF8String:prefix];
    if (enbOnly) package[@"enbPresetOnly"] = @YES;
    PublishStaged(staging, package, targetProfileID, observed);
}

static void ImportRaceMenuPreset(NSString *path, NSString *name, NSString *digest, NSString *targetProfileID) {
    uint64_t bytes = [[NSFileManager.defaultManager attributesOfItemAtPath:path error:NULL] fileSize];
    if (!ImportSpaceAvailable(bytes)) return;
    NSString *staging = NewStaging();
    NSString *data = [staging stringByAppendingPathComponent:@"Data"];
    if (!staging || skyrim_mod_stage_racemenu_preset(path.fileSystemRepresentation, name.fileSystemRepresentation,
                                                  data.fileSystemRepresentation)) {
        if (staging) skyrim_remove_tree(staging.fileSystemRepresentation);
        Notice(T(@"Could not add the RaceMenu preset.", @"RaceMenuプリセットを追加できませんでした。"));
        return;
    }
    NSMutableDictionary *package = [@{@"id":NSUUID.UUID.UUIDString, @"name":name.stringByDeletingPathExtension,
        @"archive":name, @"sha256":digest ?: @"", @"imported":@(NSDate.date.timeIntervalSince1970),
        @"files":@1, @"bytes":@(bytes)} mutableCopy];
    PublishStaged(staging, package, targetProfileID, nil);
}

static int OpenEceProfileDirectory(NSString *directory) {
    if (!directory.length) { errno = ENOENT; return -1; }
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
#ifdef O_NOFOLLOW_ANY
    flags |= O_NOFOLLOW_ANY;
#else
    flags |= O_NOFOLLOW;
#endif
    return open(directory.fileSystemRepresentation, flags);
}

static void ImportEceSlot(NSString *staged, NSString *name, NSString *targetProfileID) {
    // The serial import queue copied the file into Inbox first. Hold the main
    // queue only for profile lookup and the final metadata-only publication.
    dispatch_sync(dispatch_get_main_queue(), ^{
        EnsureState();
        NSDictionary *profile = ProfileById(targetProfileID);
        NSString *directory = CanonicalSupportPath(ProfileDir(profile));
        int fd = OpenEceProfileDirectory(directory);
        if (fd < 0) {
            Notice(T(@"The selected profile is unavailable.", @"選んだプロファイルを開けませんでした。"));
            return;
        }
        unsigned slot = 0;
        int error = skyrim_mod_publish_ece_slot(fd, staged.fileSystemRepresentation, name.fileSystemRepresentation, &slot);
        close(fd);
        if (!slot) {
            Notice(T(@"Choose a numbered ECE slot such as _1_commonTriRaces.slot (1–40).",
                @"_1_commonTriRaces.slot のような、1〜40番のECEスロットを選んでください。"));
        } else if (error == EEXIST) {
            Notice([NSString stringWithFormat:T(@"Slot %u in %@ is already in use.",
                @"スロット%uは「%@」で使用中です。"), slot, ProfileName(profile)]);
        } else if (error) {
            Notice(T(@"Could not prepare the ECE slot.", @"ECEスロットを用意できませんでした。"));
        } else {
            Notice([NSString stringWithFormat:T(@"Stored ECE slot %u in %@. Your character is unchanged.",
                @"ECEスロット%uを「%@」に保存しました。キャラクターの外見は変わっていません。"), slot, ProfileName(profile)]);
        }
    });
}

/* Import a folder chosen in the Files app (copied; the source is unchanged). */
static void ImportFolder(NSString *folder, NSString *targetProfileID, NSDictionary *generatedFor) {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSMutableArray<NSString *> *rels = [NSMutableArray array];
    NSDirectoryEnumerator *en = [fm enumeratorAtPath:folder];
    for (NSString *rel in en)
        if ([en.fileAttributes[NSFileType] isEqual:NSFileTypeRegular]) [rels addObject:rel];
    const char **paths = calloc(rels.count ? rels.count : 1, sizeof *paths);
    if (!paths) { Notice(T(@"Could not read the folder.", @"フォルダを読み込めませんでした。")); return; }
    for (NSUInteger i = 0; i < rels.count; ++i) paths[i] = rels[i].UTF8String;
    char prefix[1024]; int installer = 0;
    int found = skyrim_mod_data_root(paths, rels.count, prefix, sizeof prefix, &installer);
    BOOL enbOnly = !generatedFor && !found && !installer && FindBareEnbPreset(paths, rels.count, prefix, sizeof prefix);
    free(paths);
    if (installer && generatedFor) {
        Notice(T(@"Select the generated output folder, without a MOD installer.",
                 @"MODインストーラーを含まない生成済み出力フォルダを選んでください。"));
        return;
    }
    if (!found && !installer && !enbOnly) {
        Notice(T(@"No Skyrim game files were found in this folder.", @"このフォルダにSkyrimのゲーム用ファイルが見つかりませんでした。"));
        return;
    }
    NSString *staging = NewStaging();
    if (!staging) { Notice(T(@"Could not save the MOD.", @"MODを保存できませんでした。")); return; }
    NSString *destination = installer ? [staging stringByAppendingPathComponent:@"raw"] : StagedDataDirectory(staging, enbOnly);
    SkyrimArchiveSelection selection = installer ? SKYRIM_ARCHIVE_ALL :
        enbOnly ? SKYRIM_ARCHIVE_ENB_PRESET : SKYRIM_ARCHIVE_GAME_DATA;
    int status = destination ? SKYRIM_ZIP_OK : SKYRIM_ZIP_WRITE;
    if (installer && ![fm createDirectoryAtPath:destination withIntermediateDirectories:YES attributes:nil error:NULL])
        status = SKYRIM_ZIP_WRITE;
    uint64_t bytes = 0; NSUInteger files = 0;
    for (NSString *rel in rels) {
        if (status) break;
        const char *inner = skyrim_archive_relative_path(rel.UTF8String, installer ? NULL : prefix);
        if (!inner) continue;
        char safe[1024];
        int normalized = skyrim_zip_normalize(inner, strlen(inner), 1, safe, sizeof safe);
        if (normalized != 1) {
            if (installer) status = SKYRIM_ZIP_UNSAFE_PATH;
            continue;
        }
        if (!skyrim_archive_selected_path(safe, NULL, selection)) continue;
        NSString *source = [folder stringByAppendingPathComponent:rel];
        if (skyrim_make_parents(destination.fileSystemRepresentation, safe) ||
            skyrim_clone_file(source.fileSystemRepresentation,
                              [destination stringByAppendingPathComponent:@(safe)].fileSystemRepresentation)) {
            status = SKYRIM_ZIP_WRITE;
            break;
        }
        bytes += [[fm attributesOfItemAtPath:source error:NULL] fileSize];
        ++files;
    }
    if (status || !files) {
        skyrim_remove_tree(staging.fileSystemRepresentation);
        Notice(status == SKYRIM_ZIP_UNSAFE_PATH ? ZipErrorText(status) :
               T(@"Could not copy the folder.", @"フォルダをコピーできませんでした。"));
        return;
    }
    NSMutableDictionary *package = [@{@"id":NSUUID.UUID.UUIDString, @"name":folder.lastPathComponent, @"archive":folder.lastPathComponent,
        @"sha256":@"", @"imported":@(NSDate.date.timeIntervalSince1970)} mutableCopy];
    if (installer) {
        // The installer operates on the staged copy after Files access ends.
        RunInstallerFromRaw(staging, destination, package, targetProfileID);
        return;
    }
    package[@"files"] = @(files);
    package[@"bytes"] = @(bytes);
    package[@"dataPrefix"] = [NSString stringWithUTF8String:prefix];
    if (generatedFor) package[@"generatedFor"] = generatedFor;
    if (enbOnly) package[@"enbPresetOnly"] = @YES;
    PublishStaged(staging, package, targetProfileID, nil);
}

static void ImportModList(NSString *path);

static void ImportURL(NSURL *url, BOOL scoped, BOOL generated) {
    if (!url.isFileURL) {
        Notice(T(@"Select a file saved in the Files app.", @"「ファイル」アプリに保存したファイルを選んでください。"));
        return;
    }
    /* A profile can change while the archive is being unpacked or optimized. */
    __block NSString *targetProfileID;
    __block NSDictionary *generatedFor;
    void (^captureProfile)(void) = ^{
        EnsureState();
        NSDictionary *profile = SelectedProfile();
        targetProfileID = [profile[@"id"] copy];
        if (generated) generatedFor = GeneratedInputFingerprint(profile, EnabledPackageIds(profile));
    };
    if (NSThread.isMainThread) captureProfile();
    else dispatch_sync(dispatch_get_main_queue(), captureProfile);

    BOOL accessing = scoped && [url startAccessingSecurityScopedResource];
    /* Copy into the app first, so the import continues after the share sheet
     * or picker releases the original. */
    NSString *inbox = [Base() stringByAppendingPathComponent:@"Inbox"];
    [NSFileManager.defaultManager createDirectoryAtPath:inbox withIntermediateDirectories:YES attributes:nil error:NULL];
    NSNumber *isDir = nil;
    [url getResourceValue:&isDir forKey:NSURLIsDirectoryKey error:NULL];
    NSString *name = url.lastPathComponent ?: @"mod.zip";
    if (isDir.boolValue) {
        NSString *source = url.path;
        Notice(T(@"Adding MOD folder…", @"MODフォルダを追加しています…"));
        dispatch_async(ImportQueue(), ^{
            ImportFolder(source, targetProfileID, generatedFor);
            if (accessing) [url stopAccessingSecurityScopedResource];
        });
        return;
    }
    if (generatedFor) {
        if (accessing) [url stopAccessingSecurityScopedResource];
        Notice(T(@"Select a generated output folder.", @"生成済み出力フォルダを選んでください。"));
        return;
    }
    NSString *copy = [inbox stringByAppendingPathComponent:[NSUUID.UUID.UUIDString stringByAppendingPathExtension:name.pathExtension]];
    void (^stageArchive)(void) = ^{
        __block BOOL copied = NO;
        if (scoped) {
            NSFileCoordinator *coordinator = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
            [coordinator coordinateReadingItemAtURL:url options:0 error:NULL byAccessor:^(NSURL *readURL) {
                copied = [NSFileManager.defaultManager copyItemAtPath:readURL.path toPath:copy error:NULL];
            }];
        } else {
            copied = [NSFileManager.defaultManager copyItemAtPath:url.path toPath:copy error:NULL];
        }
        if (accessing) [url stopAccessingSecurityScopedResource];
        if (!copied) {
            [NSFileManager.defaultManager removeItemAtPath:copy error:NULL];
            Notice(T(@"Could not open the selected file. Try saving a local copy in Files.",
                     @"選んだファイルを開けませんでした。「ファイル」アプリでこのiPhone内にコピーしてみてください。"));
            return;
        }
        Notice([NSString stringWithFormat:T(@"Adding %@…", @"%@ を追加しています…"), name]);
        dispatch_async(ImportQueue(), ^{
            NSString *ext = name.pathExtension.lowercaseString;
            if ([ext isEqualToString:@"json"]) dispatch_sync(dispatch_get_main_queue(), ^{ ImportModList(copy); });
            else if ([ext isEqualToString:@"slot"]) ImportEceSlot(copy, name, targetProfileID);
            else {
                NSString *digest = FileDigest(copy);
                if (!ReuseInstalledArchive(digest, targetProfileID)) {
                    if ([ext isEqualToString:@"zip"]) ImportZip(copy, name, digest, targetProfileID);
                    else if ([ext isEqualToString:@"jslot"]) ImportRaceMenuPreset(copy, name, digest, targetProfileID);
                    else if (!ImportOther(copy, name, digest, targetProfileID))
                        Notice(T(@"This file type is not supported.", @"このファイル形式には対応していません。"));
                }
            }
            [NSFileManager.defaultManager removeItemAtPath:copy error:NULL];
        });
    };
    if (scoped) {
        Notice([NSString stringWithFormat:T(@"Reading %@…", @"%@ を読み込んでいます…"), name]);
        dispatch_async(ImportQueue(), stageArchive);
    } else {
        // The built-in browser releases its temporary download after this call.
        stageArchive();
    }
}

void skyrim_mods_import_url(NSURL *url, BOOL scoped) { ImportURL(url, scoped, NO); }

/* Files shared with "Open in SkyrimIOS". SDL owns the application delegate;
 * its open-URL method is replaced once at load time so early cold-launch
 * URLs are not lost as SDL drop events. */
static BOOL SKOpenURL(id self, SEL cmd, UIApplication *app, NSURL *url, NSDictionary *options) {
    (void)self; (void)cmd; (void)app; (void)options;
    skyrim_mods_import_url(url, YES);
    return YES;
}
@interface SKModURLHook : NSObject @end
@implementation SKModURLHook
+ (void)load {
    Class c = NSClassFromString(@"SDLUIKitDelegate");
    if (c) class_replaceMethod(c, @selector(application:openURL:options:), (IMP)SKOpenURL, "B@:@@@");
}
@end

/* ---- MOD list export / import ----------------------------------------- */
static NSURL *ExportModList(NSDictionary *profile) {
    NSMutableArray *packages = [NSMutableArray array];
    for (NSDictionary *row in profile[@"packages"]) {
        NSDictionary *p = LoadPackage(row[@"id"]);
        if (p) [packages addObject:@{@"name":p[@"name"] ?: @"", @"archive":p[@"archive"] ?: @"", @"sha256":p[@"sha256"] ?: @"",
            @"bytes":p[@"bytes"] ?: @0, @"source":p[@"source"] ?: @"", @"on":row[@"on"] ?: @NO}];
    }
    NSDictionary *doc = @{@"format":@"skyrimios-modlist", @"version":@1, @"name":profile[@"name"] ?: @"",
                          @"packages":packages, @"plugins":profile[@"plugins"] ?: @[]};
    NSString *safe = [[profile[@"name"] componentsSeparatedByCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"/\\:*?\"<>|"]] componentsJoinedByString:@"_"];
    NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"%@.skyrimios-modlist.json", safe]];
    return WriteJSON(doc, path) ? [NSURL fileURLWithPath:path] : nil;
}
static void ImportModList(NSString *path) {
    NSDictionary *doc = MutableJSON([NSData dataWithContentsOfFile:path]);
    if (![doc isKindOfClass:NSDictionary.class] || ![doc[@"format"] isEqual:@"skyrimios-modlist"]) {
        Notice(T(@"This is not a SkyrimIOS MOD list.", @"SkyrimIOSのMOD構成ファイルではありません。"));
        return;
    }
    EnsureState();
    NSArray *installed = InstalledPackages();
    NSMutableArray *rows = [NSMutableArray array], *missing = [NSMutableArray array];
    for (NSDictionary *want in doc[@"packages"]) {
        if (![want isKindOfClass:NSDictionary.class]) continue;
        NSDictionary *match = nil;
        for (NSDictionary *p in installed) if ([want[@"sha256"] length] && [p[@"sha256"] isEqual:want[@"sha256"]]) match = p;
        if (!match) for (NSDictionary *p in installed) if ([p[@"archive"] isEqual:want[@"archive"]]) match = p;
        if (match) [rows addObject:[@{@"id":match[@"id"], @"on":@([want[@"on"] boolValue])} mutableCopy]];
        else [missing addObject:[want[@"name"] description] ?: @"?"];
    }
    NSMutableArray *plugins = [NSMutableArray array];
    for (NSDictionary *row in doc[@"plugins"])
        if ([row isKindOfClass:NSDictionary.class] && [row[@"name"] isKindOfClass:NSString.class])
            [plugins addObject:[@{@"name":row[@"name"], @"on":@([row[@"on"] boolValue])} mutableCopy]];
    NSString *pid = NSUUID.UUID.UUIDString;
    NSString *name = [NSString stringWithFormat:@"%@ (%@)", [doc[@"name"] description] ?: @"MOD", T(@"imported", @"読み込み")];
    [Profiles() addObject:[@{@"id":pid, @"name":name, @"dir":[@"Profiles" stringByAppendingPathComponent:pid],
                             @"packages":rows, @"plugins":plugins} mutableCopy]];
    SaveState();
    [NSNotificationCenter.defaultCenter postNotificationName:@"SKModsChanged" object:nil];
    Notice(missing.count ?
        [NSString stringWithFormat:T(@"Created profile \"%@\". Missing MODs: %@", @"プロファイル「%@」を作成しました。足りないMOD：%@"), name, [missing componentsJoinedByString:@", "]] :
        [NSString stringWithFormat:T(@"Created profile \"%@\" with all MODs.", @"プロファイル「%@」を作成しました（MODはすべてそろっています）。"), name]);
}

/* ---- conflicts --------------------------------------------------------- */
static NSArray<NSDictionary *> *ConflictSummary(void) {
    NSArray *ids = launchPackageIds;
    if (!ids.count) return @[];
    NSString *view = [[Base() stringByAppendingPathComponent:@"Views"] stringByAppendingPathComponent:activeProfile ?: @""];
    NSString *text = [NSString stringWithContentsOfFile:[view stringByAppendingString:@".conflicts.tsv"] encoding:NSUTF8StringEncoding error:NULL];
    if (!text) return @[];
    NSMutableDictionary<NSString *, NSMutableArray *> *groups = [NSMutableDictionary dictionary];
    /* Names are looked up once per package, not once per conflicting file. */
    NSMutableArray<NSString *> *names = [NSMutableArray arrayWithCapacity:ids.count];
    for (id pid in ids) [names addObject:([pid isKindOfClass:NSString.class] ? LoadPackage(pid)[@"name"] : nil) ?: @"?"];
    NSString *original = T(@"Original game", @"元のゲーム");
    NSString *(^owner)(int) = ^NSString *(int i) { return i < 0 || i >= (int)names.count ? original : names[i]; };
    for (NSString *line in [text componentsSeparatedByString:@"\n"]) {
        NSArray *f = [line componentsSeparatedByString:@"\t"];
        if (f.count != 3) continue;
        NSString *key = [NSString stringWithFormat:@"%@\t%@", owner([f[2] intValue]), owner([f[1] intValue])];
        if (!groups[key]) groups[key] = [NSMutableArray array];
        [groups[key] addObject:f[0]];
    }
    NSMutableArray *out = [NSMutableArray array];
    for (NSString *key in [groups.allKeys sortedArrayUsingSelector:@selector(compare:)]) {
        NSArray *names = [key componentsSeparatedByString:@"\t"];
        [out addObject:@{@"winner":names[0], @"loser":names[1], @"files":groups[key]}];
    }
    return out;
}

/* ---- save consistency ---------------------------------------------------- */
/* Saves of the running profile, newest first, with plugins they list that
 * this launch does not load. Reads only the save header. */
static NSArray<NSDictionary *> *SaveChecksIn(NSString *dir, NSSet<NSString *> *loaded, NSUInteger limit);
static NSString *ProfileSavesDir(NSDictionary *profile) {
    return [ProfileDir(profile) stringByAppendingPathComponent:@"Documents/My Games/Skyrim/Saves"];
}
static NSString *SavesDir(void) { return ProfileSavesDir(RunningProfile()); }
static NSSet<NSString *> *LoadedPluginSet(void) {
    NSMutableSet *loaded = [NSMutableSet set];
    for (NSString *n in skyrim_mobile_loaded_plugins()) [loaded addObject:n.lowercaseString];
    return loaded;
}
static NSArray<NSDictionary *> *SaveChecks(NSUInteger limit) { return SaveChecksIn(SavesDir(), LoadedPluginSet(), limit); }
/* List all saves once; a copy picker needs names and dates only. */
static NSArray<NSDictionary *> *SaveNamesIn(NSString *dir) {
    NSMutableArray *saves = [NSMutableArray array];
    for (NSString *name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:NULL]) {
        if (![name.pathExtension.lowercaseString isEqualToString:@"ess"]) continue;
        NSDictionary *a = [NSFileManager.defaultManager attributesOfItemAtPath:[dir stringByAppendingPathComponent:name] error:NULL];
        if ([a[NSFileType] isEqual:NSFileTypeRegular] && a[NSFileModificationDate])
            [saves addObject:@{@"name":name, @"date":a[NSFileModificationDate]}];
    }
    [saves sortUsingComparator:^NSComparisonResult(NSDictionary *x, NSDictionary *y) { return [y[@"date"] compare:x[@"date"]]; }];
    return saves;
}
/* Any thread: only reads files. */
static NSArray<NSDictionary *> *SaveChecksIn(NSString *dir, NSSet<NSString *> *loaded, NSUInteger limit) {
    NSMutableArray *out = [NSMutableArray array];
    for (NSDictionary *save in SaveNamesIn(dir)) {
        if (out.count >= limit) break;
        char *names = NULL; unsigned count = 0;
        NSString *path = [dir stringByAppendingPathComponent:save[@"name"]];
        if (skyrim_save_plugins(path.fileSystemRepresentation, &names, &count)) {
            [out addObject:@{@"name":save[@"name"], @"date":save[@"date"], @"unreadable":@YES}];
            continue;
        }
        NSMutableArray *missing = [NSMutableArray array];
        for (unsigned i = 0, o = 0; i < count; ++i) {
            NSString *n = [[NSString alloc] initWithBytes:names + o length:strlen(names + o) encoding:NSWindowsCP1252StringEncoding] ?: @"?";
            if (![loaded containsObject:n.lowercaseString]) [missing addObject:n];
            o += (unsigned)strlen(names + o) + 1;
        }
        free(names);
        [out addObject:@{@"name":save[@"name"], @"date":save[@"date"], @"missing":missing}];
    }
    return out;
}
NSString *skyrim_mods_save_notice(void) {
    if (!launchSetup) return nil;
    NSDictionary *latest = SaveChecks(1).firstObject;
    NSArray *missing = latest[@"missing"];
    if (!missing.count) return nil;
    return [NSString stringWithFormat:T(@"Your latest save uses MODs that are not loaded now: %@. Load it only if you meant to remove them.",
        @"最新のセーブは、今は読み込まれていないMODを使っています：%@。外すつもりの場合だけ、そのセーブを読み込んでください。"),
        [missing componentsJoinedByString:@", "]];
}

/* Resolve Apple's container alias only. Open paths below it without following links. */
static NSString *CanonicalSupportPath(NSString *path) {
    NSString *support = [NSFileManager.defaultManager URLsForDirectory:NSApplicationSupportDirectory
                                                            inDomains:NSUserDomainMask].firstObject.path;
    NSString *prefix = [support stringByAppendingString:@"/"];
    if (!support.length || ![path hasPrefix:prefix]) return nil;
    char resolved[PATH_MAX];
    if (!realpath(support.fileSystemRepresentation, resolved)) return nil;
    NSString *root = [NSFileManager.defaultManager stringWithFileSystemRepresentation:resolved length:strlen(resolved)];
    return [root stringByAppendingPathComponent:[path substringFromIndex:prefix.length]];
}

static NSString *RelativeSavesDir(NSDictionary *profile) {
    NSString *prefix = [Base() stringByAppendingString:@"/"];
    NSString *path = ProfileSavesDir(profile);
    return prefix.length && [path hasPrefix:prefix] ? [path substringFromIndex:prefix.length] : nil;
}

static dispatch_queue_t SaveCopyQueue(void) {
    static dispatch_queue_t queue;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        queue = dispatch_queue_create("SkyrimIOS.save-copy",
            dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
    });
    return queue;
}

static int OpenSaveProfileRoot(void) {
    NSString *path = CanonicalSupportPath(Base());
    if (!path.length) { errno = ENOENT; return -1; }
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
#ifdef O_NOFOLLOW_ANY
    flags |= O_NOFOLLOW_ANY;
#else
    flags |= O_NOFOLLOW;
#endif
    return open(path.fileSystemRepresentation, flags);
}

static int CopySelectedSave(NSString *source, NSString *target, NSString *profileDirectory,
                            NSString *profileID, NSString *name, int *side) {
    int root = OpenSaveProfileRoot();
    if (root < 0) return errno;
#if defined(SKYRIM_IOS_CLASSIC_PAPYRUSUTIL) && defined(SKYRIM_IOS_MOD_HOOKS)
    NSUUID *uuid = [[NSUUID alloc] initWithUUIDString:profileID];
    uuid_t bytes;
    if (uuid) [uuid getUUIDBytes:bytes];
    NSString *profile = CanonicalSupportPath(profileDirectory);
    int error = skyrim_save_app_copy_selected(root, source.fileSystemRepresentation, target.fileSystemRepresentation,
        profile.fileSystemRepresentation, uuid ? bytes : NULL, name.fileSystemRepresentation, side);
#else
    (void)profileDirectory; (void)profileID;
    int error = skse_copy_named_save(root, source.fileSystemRepresentation, target.fileSystemRepresentation,
                                    name.fileSystemRepresentation, side);
#endif
    close(root);
    return error;
}

/* Backups use private, short-lived copies so Files never receives a live save.
 * Restores retain only app-owned staging on interruption. Selecting the same
 * files and profile reuses identical staging for the pair publisher's retry. */
static NSString *SaveWorkspacePath(NSString *relative) {
    return relative.length ? CanonicalSupportPath([Base() stringByAppendingPathComponent:relative]) : nil;
}

static NSString *NewSaveWorkspace(int *error) {
    int root = OpenSaveProfileRoot();
    if (root < 0) { *error = errno; return nil; }
    if (mkdirat(root, "SaveTransfers", 0700) && errno != EEXIST) {
        *error = errno;
        close(root);
        return nil;
    }
    int transfers = openat(root, "SaveTransfers", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    *error = transfers < 0 ? errno : 0;
    close(root);
    if (transfers < 0) return nil;
    NSString *path = SaveWorkspacePath(@"SaveTransfers");
    if (!path) { close(transfers); *error = ENOENT; return nil; }
    static dispatch_once_t discoverInterruptedWork;
    dispatch_once(&discoverInterruptedWork, ^{
        [[NSURL fileURLWithPath:path isDirectory:YES] setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:NULL];
        /* Performed on the save queue before the first new workspace. UUID
         * folders were never submitted for a recoverable restore. */
        for (NSString *leaf in [NSFileManager.defaultManager contentsOfDirectoryAtPath:path error:NULL])
            if (ValidId(leaf)) {
                NSString *abandoned = [path stringByAppendingPathComponent:leaf];
                (void)skyrim_remove_tree(abandoned.fileSystemRepresentation);
            }
    });
    NSString *unique = NSUUID.UUID.UUIDString;
    if (mkdirat(transfers, unique.fileSystemRepresentation, 0700)) *error = errno;
    close(transfers);
    return *error ? nil : [@"SaveTransfers" stringByAppendingPathComponent:unique];
}

static void RemoveSaveWorkspace(NSString *relative) {
    if (relative) {
        NSString *path = SaveWorkspacePath(relative);
        if (path) (void)skyrim_remove_tree(path.fileSystemRepresentation);
    }
}

static int CopyExternalSave(NSString *source, NSString *target, NSString *name, int *side) {
    int root = OpenSaveProfileRoot();
    if (root < 0) return errno;
    const int error = skse_copy_named_save(root, source.fileSystemRepresentation,
        target.fileSystemRepresentation, name.fileSystemRepresentation, side);
    close(root);
    return error;
}

static int VerifiedSaveFiles(NSString *directory, NSString *name, NSArray<NSURL *> **output) {
    int companion = 0;
    const int error = skyrim_save_transfer_check(directory.fileSystemRepresentation, name.fileSystemRepresentation, &companion);
    if (error) return error;
    NSArray<NSString *> *files = [NSFileManager.defaultManager contentsOfDirectoryAtPath:directory error:NULL];
    if (files.count != (NSUInteger)(1 + companion) || ![files containsObject:name]) return EBADMSG;
    NSMutableArray<NSURL *> *urls = [NSMutableArray arrayWithObject:
        [NSURL fileURLWithPath:[directory stringByAppendingPathComponent:name] isDirectory:NO]];
    if (companion) {
        for (NSString *leaf in files)
            if (![leaf isEqualToString:name]) [urls addObject:
                [NSURL fileURLWithPath:[directory stringByAppendingPathComponent:leaf] isDirectory:NO]];
    }
    *output = urls;
    return 0;
}

/* Require one ESS, and at most one same-stem SKSE explicitly selected in Files. */
static NSString *SelectedBackupName(NSArray<NSURL *> *urls) {
    if (urls.count < 1 || urls.count > 2) return nil;
    NSURL *base = nil, *side = nil;
    for (NSURL *url in urls) {
        if (!url.isFileURL) return nil;
        NSString *ext = url.pathExtension.lowercaseString;
        if (!base && [ext isEqualToString:@"ess"]) base = url;
        else if (!side && [ext isEqualToString:@"skse"]) side = url;
        else return nil;
    }
    NSString *name = base.lastPathComponent, *sideName = side.lastPathComponent;
    const char *leaf = name.fileSystemRepresentation;
    size_t stem = skse_save_stem(leaf);
    if (!stem) return nil;
    const char *companion = sideName.fileSystemRepresentation;
    if (side && (!companion || strlen(companion) != stem + 5 ||
        !skse_save_ascii_equal(leaf, companion, stem))) return nil;
    return name;
}

static int StageSaveFile(NSURL *original, NSString *directory) {
    BOOL scoped = [original startAccessingSecurityScopedResource];
    NSFileCoordinator *coordinator = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
    __block int result = EIO;
    [coordinator coordinateReadingItemAtURL:original options:0 error:NULL byAccessor:^(NSURL *url) {
        NSString *path = url.path;
        /* Avoid the system /var alias while still rejecting links in the chosen path. */
        if ([path hasPrefix:@"/var/"]) path = [@"/private" stringByAppendingString:path];
        result = skyrim_save_transfer_stage(directory.fileSystemRepresentation,
            path.fileSystemRepresentation, original.lastPathComponent.fileSystemRepresentation);
    }];
    if (scoped) [original stopAccessingSecurityScopedResource];
    return result;
}

static NSString *SaveTransferDigest(NSArray<NSURL *> *files, NSString *targetID) {
    NSMutableArray<NSString *> *parts = [NSMutableArray arrayWithObjects:@"restore-v1", targetID, nil];
    for (NSURL *file in files) {
        NSString *digest = FileDigest(file.path);
        if (!digest) return nil;
        [parts addObjectsFromArray:@[file.lastPathComponent, digest]];
    }
    return HexDigest([[parts componentsJoinedByString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding]);
}

static int RestoreSelectedSave(NSArray<NSURL *> *files, NSString *target, NSString *targetID, NSString *name, int *side) {
    int error = 0;
    NSString *incoming = NewSaveWorkspace(&error);
    NSString *directory = incoming ? SaveWorkspacePath(incoming) : nil;
    if (!directory && !error) error = EIO;
    for (NSURL *url in files) {
        if (error) break;
        error = StageSaveFile(url, directory);
    }
    NSArray<NSURL *> *validated = nil;
    if (!error) error = VerifiedSaveFiles(directory, name, &validated);
    NSString *digest = error ? nil : SaveTransferDigest(validated, targetID);
    if (!error && !digest) error = EIO;
    NSString *staged = digest ? [@"SaveTransfers" stringByAppendingPathComponent:
        [@"Restore-" stringByAppendingString:digest]] : nil;
    BOOL reusedStage = NO;
    if (!error) {
        NSString *path = SaveWorkspacePath(staged);
        if (!path) error = EIO;
        else if (!renameatx_np(AT_FDCWD, directory.fileSystemRepresentation, AT_FDCWD, path.fileSystemRepresentation, RENAME_EXCL))
            incoming = nil;
        else if (errno == EEXIST) {
            reusedStage = YES;
            NSArray<NSURL *> *previous = nil;
            error = VerifiedSaveFiles(path, name, &previous);
            if (!error && ![SaveTransferDigest(previous, targetID) isEqualToString:digest]) error = ESTALE;
        } else error = errno;
    }
    RemoveSaveWorkspace(incoming);
    if (error) return error;
    error = CopyExternalSave(staged, target, name, side);
    /* Only the copy engine can report an incomplete rollback. A repeat with
     * the same authenticated stage can recover a partial published pair. */
    if (error != EIO && (error != EEXIST || !reusedStage)) RemoveSaveWorkspace(staged);
    return error;
}

static NSString *saveCopyTargetID; /* main thread, one explicit copy or restore at a time */

static NSString *SaveCopyMessage(int error, int side, NSString *profile) {
    switch (error) {
    case 0:
        if (side & 2) return [NSString stringWithFormat:T(@"Copied the save and its StorageUtil data to %@.",
                                                          @"%@ にセーブとStorageUtilの追加データをコピーしました。"), profile];
        return [NSString stringWithFormat:side ? T(@"Copied both .ess and .skse files to %@.", @"%@ に .ess と .skse の両方をコピーしました。") :
            T(@"Copied the .ess file to %@.", @"%@ に .ess をコピーしました。"), profile];
    case EBADMSG:
        return T(@"Choose a valid Skyrim LE save and an optional matching SKSE Classic file.",
                 @"有効なSkyrim LEのセーブと、必要なら同名のSKSE Classicファイルを選んでください。");
    case EFBIG:
        return T(@"The save or its companion is too large to transfer.", @"セーブまたは追加セーブが大きすぎて転送できません。");
    case EEXIST:
        return T(@"A save or companion with this name already exists.", @"同じ名前のセーブまたは追加セーブがあります。");
    case ESTALE:
        return T(@"The save or its companion changed during copying.", @"コピー中にセーブまたは追加セーブが変わりました。");
    case ENOSPC:
        return T(@"There is not enough space for the save copy.", @"セーブのコピーに必要な空き容量がありません。");
    case EBUSY:
        return T(@"The companion save is being written. Try copying again shortly.",
                 @"追加セーブを保存中です。少し待ってからコピーし直してください。");
    case ENOTSUP:
        return T(@"Choose a named profile to carry over the StorageUtil data.",
                 @"StorageUtilの追加データを引き継ぐには、名前付きプロファイルを選んでください。");
    case ENOENT:
        return T(@"The save, its companion, or the profile folder is unavailable.", @"セーブ、追加セーブ、またはプロファイルのフォルダが見つかりません。");
    default:
        return T(@"The save file and its optional companion could not be copied.", @"セーブと、同名の追加セーブがある場合はそのファイルをコピーできませんでした。");
    }
}

@interface SKSaveCopyProfiles : UITableViewController
@property(nonatomic, copy) NSString *sourceID, *saveName;
@property(nonatomic, copy) NSString *eceTargetID;
@property(nonatomic, copy) NSArray<NSURL *> *restoreFiles;
@property(nonatomic, copy) NSArray<NSDictionary *> *targets;
@end

@implementation SKSaveCopyProfiles
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = self.restoreFiles ? T(@"Restore save to profile", @"セーブの復元先") :
        T(@"Copy save to profile", @"セーブのコピー先");
    NSMutableArray<NSMutableDictionary *> *targets = [NSMutableArray array];
    NSCountedSet *names = [NSCountedSet set];
    NSUInteger number = 0;
    for (NSDictionary *profile in Profiles()) {
        ++number;
        NSString *pid = profile[@"id"];
        if ([pid isEqual:self.sourceID] || (self.eceTargetID && ![pid isEqual:self.eceTargetID])) continue;
        NSString *name = ProfileName(profile);
        [names addObject:name];
        [targets addObject:[@{@"id":pid, @"name":name, @"number":@(number)} mutableCopy]];
    }
    for (NSMutableDictionary *target in targets)
        if ([names countForObject:target[@"name"]] > 1)
            target[@"detail"] = [NSString stringWithFormat:T(@"Profile %lu in the list", @"一覧で%lu番目のプロファイル"),
                [target[@"number"] unsignedLongValue]];
    self.targets = targets;
}
- (NSInteger)tableView:(UITableView *)table numberOfRowsInSection:(NSInteger)section {
    (void)table; (void)section;
    return self.targets.count ? (NSInteger)self.targets.count : 1;
}
- (UITableViewCell *)tableView:(UITableView *)table cellForRowAtIndexPath:(NSIndexPath *)item {
    (void)table;
    UITableViewCell *cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:nil];
    if (!self.targets.count) {
        cell.textLabel.text = T(@"No other profiles available", @"コピー先にできるプロファイルがありません");
        cell.selectionStyle = UITableViewCellSelectionStyleNone;
        return cell;
    }
    NSDictionary *target = self.targets[item.row];
    cell.textLabel.text = target[@"name"];
    cell.detailTextLabel.text = target[@"detail"];
    return cell;
}
- (void)reportCopy:(int)error side:(int)side profile:(NSString *)profile {
    NSString *message = SaveCopyMessage(error, side, profile);
    NSString *title = error ? T(@"Could not copy save", @"セーブをコピーできませんでした") :
        T(@"Save copied", @"セーブをコピーしました");
    if (self.restoreFiles) {
        title = error ? T(@"Could not restore save", @"セーブを復元できませんでした") :
            T(@"Save restored", @"セーブを復元しました");
        if (!error) message = [NSString stringWithFormat:T(@"Restore complete. Select %@ and fully reopen SkyrimIOS to load the save.",
            @"復元しました。「%@」を選び、SkyrimIOSを完全終了して開き直すと読み込めます。"), profile];
    }
    if (!self.viewIfLoaded.window || self.navigationController.topViewController != self) {
        skyrim_mobile_show_notice(message);
        return;
    }
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:title message:message preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:T(@"OK", @"OK") style:UIAlertActionStyleDefault handler:nil]];
    [self presentViewController:alert animated:YES completion:nil];
}
- (void)tableView:(UITableView *)table didSelectRowAtIndexPath:(NSIndexPath *)item {
    [table deselectRowAtIndexPath:item animated:YES];
    if (saveCopyTargetID || self.presentedViewController || (NSUInteger)item.row >= self.targets.count) return;
    NSString *targetID = self.targets[item.row][@"id"];
    NSDictionary *source = ProfileById(self.sourceID), *target = ProfileById(targetID);
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    if (EceTrialProfile(source)) { [self reportCopy:EPERM side:0 profile:nil]; return; }
    if (self.eceTargetID && (!EceTrialFrom(target,self.sourceID) || ![targetID isEqual:SelectedProfile()[@"id"]])) {
        [self reportCopy:ESTALE side:0 profile:nil];
        return;
    }
#endif
    NSString *sourcePath = RelativeSavesDir(source), *targetPath = RelativeSavesDir(target);
    if (![self.sourceID isEqual:activeProfile] || [targetID isEqual:activeProfile] || !sourcePath || !targetPath) {
        [self reportCopy:ENOENT side:0 profile:nil];
        return;
    }
    NSString *targetName = ProfileName(target), *saveName = self.saveName, *targetDirectory = ProfileDir(target);
    NSArray<NSURL *> *restoreFiles = self.restoreFiles;
    saveCopyTargetID = targetID;
    self.navigationItem.hidesBackButton = YES;
    UIGestureRecognizer *back = self.navigationController.interactivePopGestureRecognizer;
    BOOL backEnabled = back.enabled;
    back.enabled = NO;
    table.userInteractionEnabled = NO;
    UIActivityIndicatorView *progress = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleMedium];
    progress.accessibilityLabel = T(@"Copying save", @"セーブをコピー中");
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithCustomView:progress];
    [progress startAnimating];
    dispatch_async(SaveCopyQueue(), ^{
        int side = 0;
        int error = restoreFiles ? RestoreSelectedSave(restoreFiles, targetPath, targetID, saveName, &side) :
            CopySelectedSave(sourcePath, targetPath, targetDirectory, targetID, saveName, &side);
        dispatch_async(dispatch_get_main_queue(), ^{
            saveCopyTargetID = nil;
            self.navigationItem.hidesBackButton = NO;
            self.navigationItem.rightBarButtonItem = nil;
            back.enabled = backEnabled;
            table.userInteractionEnabled = YES;
            [self reportCopy:error side:side profile:targetName];
        });
    });
}
@end

@interface SKSaves : UITableViewController <UIDocumentPickerDelegate>
@property(nonatomic, strong) NSArray<NSDictionary *> *saves;
@property(nonatomic, copy) NSString *sourceProfileID;
@property(nonatomic, copy) NSString *exportWorkspace;
@property(nonatomic, weak) UIDocumentPickerViewController *exportPicker;
@property(nonatomic) BOOL preparingBackup;
#ifdef SKYRIM_IOS_CLASSIC_SKSE
@property(nonatomic, copy) NSString *companionDirectory;
@property(nonatomic) BOOL checkingCompanion;
@property(nonatomic) BOOL chooseEceSave;
@property(nonatomic, copy) NSString *eceCopyTargetID;
#endif
@end
@implementation SKSaves
- (void)viewDidLoad {
    [super viewDidLoad]; self.title = T(@"Save check", @"セーブの確認"); self.saves = nil;
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:T(@"Restore from Files", @"ファイルから復元")
        style:UIBarButtonItemStylePlain target:self action:@selector(chooseRestore)];
    self.sourceProfileID = activeProfile;
    NSString *dir = SavesDir(); NSSet *loaded = LoadedPluginSet();
    BOOL namesOnly = NO;
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    self.companionDirectory = CanonicalSupportPath(dir);
    if (self.chooseEceSave) {
        self.title = T(@"Create preset from a save", @"セーブからプリセットを作成");
        self.navigationItem.rightBarButtonItem = nil;
    }
    if (self.eceCopyTargetID) {
        namesOnly = YES;
        self.title = T(@"Choose a save for ECE", @"ECEで使うセーブを選択");
        self.navigationItem.rightBarButtonItem = nil;
    }
#endif
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSArray *saves = namesOnly ? SaveNamesIn(dir) : SaveChecksIn(dir, loaded, 50);
        dispatch_async(dispatch_get_main_queue(), ^{ self.saves = saves; [self.tableView reloadData]; });
    });
}
- (void)dealloc {
    NSString *workspace = _exportWorkspace;
    if (workspace) dispatch_async(SaveCopyQueue(), ^{ RemoveSaveWorkspace(workspace); });
}
- (void)chooseRestore {
    if (saveCopyTargetID || self.preparingBackup || self.presentedViewController) return;
    if (Profiles().count < 2) {
        skyrim_mobile_show_notice(T(@"Create a separate MOD profile before restoring a save.",
                                    @"先にMOD設定で別のプロファイルを作成してください。"));
        return;
    }
    UIAlertController *explain = [UIAlertController alertControllerWithTitle:T(@"Restore from Files", @"ファイルから復元")
        message:T(@"Select one Skyrim LE .ess and, if available, its same-name .skse. Choose a profile other than the one currently running. Existing saves are kept.",
                  @"Skyrim LEの .ess を1件と、あれば同名の .skse を選択します。起動中とは別のプロファイルを選べます。既存のセーブは保持されます。")
        preferredStyle:UIAlertControllerStyleAlert];
    [explain addAction:[UIAlertAction actionWithTitle:T(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [explain addAction:[UIAlertAction actionWithTitle:T(@"Choose files", @"ファイルを選択") style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        (void)action;
        UIDocumentPickerViewController *picker = [[UIDocumentPickerViewController alloc]
            initForOpeningContentTypes:@[UTTypeData] asCopy:YES];
        picker.delegate = self;
        picker.allowsMultipleSelection = YES;
        [self presentViewController:picker animated:YES completion:nil];
    }]];
    [self presentViewController:explain animated:YES completion:nil];
}
- (void)finishExport {
    NSString *workspace = self.exportWorkspace;
    self.exportWorkspace = nil;
    self.exportPicker = nil;
    if (workspace) dispatch_async(SaveCopyQueue(), ^{ RemoveSaveWorkspace(workspace); });
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)picker {
    if (picker == self.exportPicker) [self finishExport];
}
- (void)documentPicker:(UIDocumentPickerViewController *)picker didPickDocumentsAtURLs:(NSArray<NSURL *> *)files {
    if (picker == self.exportPicker) { [self finishExport]; return; }
    NSString *name = SelectedBackupName(files);
    if (!name) {
        skyrim_mobile_show_notice(SaveCopyMessage(EBADMSG, 0, nil));
        return;
    }
    if (saveCopyTargetID || ![self.sourceProfileID isEqual:activeProfile] || self.navigationController.topViewController != self)
        return;
    SKSaveCopyProfiles *profiles = [[SKSaveCopyProfiles alloc] initWithStyle:UITableViewStyleInsetGrouped];
    profiles.sourceID = self.sourceProfileID;
    profiles.saveName = name;
    profiles.restoreFiles = files;
    [self.navigationController pushViewController:profiles animated:YES];
}
- (void)exportSave:(NSString *)name {
    if (saveCopyTargetID || self.preparingBackup || self.presentedViewController ||
        ![self.sourceProfileID isEqual:activeProfile]) return;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    if (EceTrialProfile(ProfileById(self.sourceProfileID))) {
        skyrim_mobile_show_notice(T(@"Saves stay in the ECE test profile.", @"セーブはECE試験用プロファイル内に残ります。"));
        return;
    }
#endif
    NSString *source = RelativeSavesDir(ProfileById(self.sourceProfileID));
    if (!source) return;
    self.preparingBackup = YES;
    skyrim_mobile_show_notice(T(@"Preparing save backup…", @"セーブのバックアップを準備しています…"));
    dispatch_async(SaveCopyQueue(), ^{
        int side = 0;
        NSString *sourceDirectory = SaveWorkspacePath(source);
        int error = skyrim_save_transfer_check(sourceDirectory.fileSystemRepresentation, name.fileSystemRepresentation, &side);
        NSString *workspace = error ? nil : NewSaveWorkspace(&error);
        NSArray<NSURL *> *files = nil;
        if (!error) error = CopyExternalSave(source, workspace, name, &side);
        if (!error) error = VerifiedSaveFiles(SaveWorkspacePath(workspace), name, &files);
        if (error) RemoveSaveWorkspace(workspace);
        dispatch_async(dispatch_get_main_queue(), ^{
            self.preparingBackup = NO;
            if (error) { skyrim_mobile_show_notice(SaveCopyMessage(error, side, nil)); return; }
            if (self.navigationController.topViewController != self || !self.viewIfLoaded.window || self.presentedViewController) {
                dispatch_async(SaveCopyQueue(), ^{ RemoveSaveWorkspace(workspace); });
                return;
            }
            UIDocumentPickerViewController *picker = [[UIDocumentPickerViewController alloc] initForExportingURLs:files asCopy:YES];
            picker.delegate = self;
            self.exportWorkspace = workspace;
            self.exportPicker = picker;
            [self presentViewController:picker animated:YES completion:nil];
        });
    });
}
- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)s { (void)t; (void)s; return self.saves.count ? (NSInteger)self.saves.count : 1; }
- (NSString *)tableView:(UITableView *)t titleForFooterInSection:(NSInteger)s {
    (void)t; (void)s;
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    if (self.eceCopyTargetID)
        return T(@"Select your save, then tap the ECE profile to copy it. For a new game, simply restart SkyrimIOS.",
                 @"セーブを選び、次の画面でECEのプロファイルをタップするとコピーできます。ニューゲームで始める場合は、このままSkyrimIOSを再起動してください。");
    if (self.chooseEceSave)
        return T(@"Choose a save to copy its 18 standard face settings into a new preset in this profile.",
                 @"セーブを選ぶと、顔の標準18項目をこのプロファイルの空きスロットにコピーします。");
#endif
    NSString *check = T(@"Swipe a save left to copy it to another profile. The check uses this launch's plugin list and available files. Saving again after loading without a MOD removes its items and changes from the save.",
                       @"セーブを左にスワイプすると別のプロファイルへコピーできます。確認は今回のプラグイン一覧と利用できるファイルに基づきます。使っていたMODを外して読み込み、保存すると、そのMODの物や変化がセーブから消えます。");
    return [NSString stringWithFormat:@"%@\n\n%@", check,
        T(@"Swipe a save to back up its .ess and any matching SKSE Classic file to Files. App-internal StorageUtil data stays in its profile.",
          @"セーブをスワイプすると、.ess と同名のSKSE Classicファイルを「ファイル」に書き出せます。アプリ内部のStorageUtilデータはプロファイル内に残ります。")];
}
- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)p {
    (void)t;
    UITableViewCell *c = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:nil];
    c.selectionStyle = UITableViewCellSelectionStyleNone; c.detailTextLabel.numberOfLines = 0;
    if (!self.saves.count) { c.textLabel.text = self.saves ? T(@"No saves in this profile", @"このプロファイルにセーブはありません") : T(@"Loading…", @"読み込み中…"); return c; }
    NSDictionary *save = self.saves[p.row];
    c.textLabel.text = [save[@"name"] stringByDeletingPathExtension];
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    if (self.companionDirectory) {
        c.selectionStyle = UITableViewCellSelectionStyleDefault;
        c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
    }
    if (self.eceCopyTargetID) {
        c.detailTextLabel.text = [NSDateFormatter localizedStringFromDate:save[@"date"]
            dateStyle:NSDateFormatterMediumStyle timeStyle:NSDateFormatterShortStyle];
        return c;
    }
#endif
    NSArray *missing = save[@"missing"];
    c.detailTextLabel.text = [save[@"unreadable"] boolValue] ? T(@"Could not read this save", @"このセーブは読めませんでした") :
        missing.count ? [NSString stringWithFormat:T(@"⚠️ Missing: %@", @"⚠️ 足りないプラグイン：%@"), [missing componentsJoinedByString:@", "]] : T(@"✅ No missing plugins detected", @"✅ 足りないプラグインは見つかりませんでした");
    return c;
}
- (UISwipeActionsConfiguration *)tableView:(UITableView *)table trailingSwipeActionsConfigurationForRowAtIndexPath:(NSIndexPath *)item {
    (void)table;
    if (saveCopyTargetID || self.preparingBackup || ![self.sourceProfileID isEqual:activeProfile] ||
        (NSUInteger)item.row >= self.saves.count) return nil;
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    if (self.checkingCompanion || self.chooseEceSave || self.eceCopyTargetID) return nil;
#endif
    NSString *name = self.saves[item.row][@"name"];
    UIContextualAction *copy = [UIContextualAction contextualActionWithStyle:UIContextualActionStyleNormal
        title:T(@"Copy to profile", @"別のプロファイルへコピー") handler:^(UIContextualAction *action, UIView *view, void (^done)(BOOL)) {
        (void)action; (void)view;
        if (saveCopyTargetID || self.navigationController.topViewController != self) { done(NO); return; }
        SKSaveCopyProfiles *targets = [[SKSaveCopyProfiles alloc] initWithStyle:UITableViewStyleInsetGrouped];
        targets.sourceID = self.sourceProfileID;
        targets.saveName = name;
        done(YES);
        [self.navigationController pushViewController:targets animated:YES];
    }];
    NSMutableArray<UIContextualAction *> *choices = [NSMutableArray arrayWithObject:copy];
    if (![self.saves[item.row][@"unreadable"] boolValue]) {
        UIContextualAction *backup = [UIContextualAction contextualActionWithStyle:UIContextualActionStyleNormal
            title:T(@"Back up to Files", @"ファイルにバックアップ") handler:^(UIContextualAction *action, UIView *view, void (^done)(BOOL)) {
            (void)action; (void)view;
            BOOL current = self.navigationController.topViewController == self;
            done(current);
            if (current) [self exportSave:name];
        }];
        [choices addObject:backup];
#ifdef SKYRIM_IOS_CLASSIC_SKSE
        if ([self.sourceProfileID isEqual:SelectedProfile()[@"id"]]) {
            UIContextualAction *preset = [UIContextualAction contextualActionWithStyle:UIContextualActionStyleNormal
                title:T(@"ECE preset", @"ECEプリセット") handler:^(UIContextualAction *action, UIView *view, void (^done)(BOOL)) {
                BOOL current = self.navigationController.topViewController == self;
                done(current);
                if (current) [self exportEcePreset:name];
            }];
            [choices addObject:preset];
        }
#endif
    }
    UISwipeActionsConfiguration *actions = [UISwipeActionsConfiguration configurationWithActions:choices];
    actions.performsFirstActionWithFullSwipe = NO;
    return actions;
}
#ifdef SKYRIM_IOS_CLASSIC_SKSE
static void PublishEditedEceSlot(NSString *pid, NSData *bytes, void (^completion)(int, unsigned));

- (void)exportEcePreset:(NSString *)name {
    NSString *pid = self.sourceProfileID;
    if (self.preparingBackup || self.checkingCompanion || !self.companionDirectory ||
        ![pid isEqual:activeProfile] || ![pid isEqual:SelectedProfile()[@"id"]] ||
        ![name.lastPathComponent isEqual:name] || ![name.pathExtension.lowercaseString isEqual:@"ess"]) return;
    self.checkingCompanion = YES;
    NSString *path = self.companionDirectory;
    dispatch_async(SaveCopyQueue(), ^{
        int directory = OpenEceProfileDirectory(path);
        int fd = directory < 0 ? -1 : openat(directory, name.fileSystemRepresentation, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        char slotBytes[SKYRIM_ECE_SAVE_SLOT_CAPACITY];
        size_t length = 0;
        int error = fd < 0 ? errno : skyrim_ece_editor_slot_from_save(fd, slotBytes, sizeof slotBytes, &length);
        if (fd >= 0) close(fd);
        if (directory >= 0) close(directory);
        NSData *bytes = error ? nil : [NSData dataWithBytes:slotBytes length:length];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (self.navigationController.topViewController != self || ![pid isEqual:SelectedProfile()[@"id"]]) {
                self.checkingCompanion = NO;
                return;
            }
            void (^finished)(int, unsigned) = ^(int result, unsigned number) {
                self.checkingCompanion = NO;
                if (self.navigationController.topViewController != self) return;
                NSString *message;
                if (!result) message = [NSString stringWithFormat:T(@"Saved in slot %u.", @"スロット%uに保存しました。"), number];
                else if (result == ENODATA) message = T(@"This save has no recorded player face.", @"このセーブにはプレイヤーの顔の記録がありません。");
                else if (result == ESTALE) message = T(@"The save changed during the check. Try again.", @"確認中に保存内容が変わりました。もう一度お試しください。");
                else if (result == ENOSPC) message = T(@"No free preset slot or device storage.", @"プリセットの空きスロットか端末の空き容量が足りません。");
                else message = T(@"Could not create a standard ECE preset from this save.", @"このセーブからECEの標準プリセットを作成できませんでした。");
                UIAlertController *alert = [UIAlertController alertControllerWithTitle:message message:nil preferredStyle:UIAlertControllerStyleAlert];
                [alert addAction:[UIAlertAction actionWithTitle:T(@"OK", @"OK") style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
                    if (!result && self.chooseEceSave) [self.navigationController popViewControllerAnimated:YES];
                }]];
                [self presentViewController:alert animated:YES completion:nil];
            };
            if (error) finished(error,0);
            else PublishEditedEceSlot(pid, bytes, finished);
        });
    });
}
static NSString *CompanionResult(SkseInspectStatus status, const SkseInspectInfo *info) {
    switch (status) {
    case SKSE_INSPECT_OK:
        return [NSString stringWithFormat:T(@"Found a same-name SKSE Classic file. Sections %u · Records %u",
                                             @"同名のSKSE Classic形式のファイルを確認しました。セクション %u 件、レコード %u 件。"),
                info->owners, info->records];
    case SKSE_INSPECT_MISSING:
        return T(@"There is no same-name .skse file in this profile.", @"このプロファイルに同名の .skse ファイルがありません。");
    case SKSE_INSPECT_BASE_MISSING:
        return T(@"This save disappeared before it could be checked.", @"確認する前に元のセーブが見つからなくなりました。");
    case SKSE_INSPECT_AMBIGUOUS:
        return T(@"More than one file matches this name.", @"同じ名前に該当するファイルが複数あります。");
    case SKSE_INSPECT_UNSUPPORTED:
        return T(@"The .skse file uses a different format or game version.", @"この .skse ファイルの形式かゲームの版が対応範囲外です。");
    case SKSE_INSPECT_INVALID:
        return T(@"The .skse file is incomplete or malformed.", @"この .skse ファイルは記録が欠けているか形式が壊れています。");
    case SKSE_INSPECT_LIMIT:
        return T(@"The .skse file exceeds the inspection limit.", @"この .skse ファイルは確認できる容量か件数の上限を超えています。");
    case SKSE_INSPECT_UNSTABLE:
        return T(@"The save changed during the check. Try again.", @"確認中に保存内容が変わりました。もう一度お試しください。");
    case SKSE_INSPECT_IO:
    case SKSE_INSPECT_ARGUMENT:
        return T(@"The additional save could not be read.", @"追加セーブを読み取れませんでした。");
    }
    return T(@"The additional save could not be read.", @"追加セーブを読み取れませんでした。");
}

- (void)tableView:(UITableView *)tableView didSelectRowAtIndexPath:(NSIndexPath *)indexPath {
    [tableView deselectRowAtIndexPath:indexPath animated:YES];
    if (saveCopyTargetID || self.preparingBackup || !self.companionDirectory || self.checkingCompanion ||
        (NSUInteger)indexPath.row >= self.saves.count) return;
    if (self.chooseEceSave) { [self exportEcePreset:self.saves[indexPath.row][@"name"]]; return; }
    if (self.eceCopyTargetID) {
        SKSaveCopyProfiles *targets=[[SKSaveCopyProfiles alloc] initWithStyle:UITableViewStyleInsetGrouped];
        targets.sourceID=self.sourceProfileID;
        targets.eceTargetID=self.eceCopyTargetID;
        targets.saveName=self.saves[indexPath.row][@"name"];
        [self.navigationController pushViewController:targets animated:YES];
        return;
    }
    self.checkingCompanion = YES;
    NSString *directory = self.companionDirectory;
    NSString *name = self.saves[indexPath.row][@"name"];
    UITableViewCell *cell = [tableView cellForRowAtIndexPath:indexPath];
    UIActivityIndicatorView *progress = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleMedium];
    cell.accessoryView = progress;
    [progress startAnimating];
    __weak SKSaves *weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        SkseInspectInfo info = {0};
        SkseInspectStatus status = skse_inspect_companion(directory.fileSystemRepresentation, name.fileSystemRepresentation, &info);
        dispatch_async(dispatch_get_main_queue(), ^{
            SKSaves *view = weakSelf;
            view.checkingCompanion = NO;
            cell.accessoryView = nil;
            if (!view.viewIfLoaded.window || view.navigationController.topViewController != view || view.presentedViewController) return;
            UIAlertController *alert = [UIAlertController alertControllerWithTitle:T(@"SKSE additional save", @"SKSE追加セーブ")
                message:CompanionResult(status, &info) preferredStyle:UIAlertControllerStyleAlert];
            [alert addAction:[UIAlertAction actionWithTitle:T(@"OK", @"OK") style:UIAlertActionStyleDefault handler:nil]];
            [view presentViewController:alert animated:YES completion:nil];
        });
    });
}
#endif
@end

/* ---- UI ---------------------------------------------------------------- */
static UIListContentConfiguration *ModListContent(void) {
    UIListContentConfiguration *content = [UIListContentConfiguration subtitleCellConfiguration];
    content.textProperties.numberOfLines = 0;
    content.secondaryTextProperties.numberOfLines = 0;
    content.secondaryTextProperties.color = UIColor.secondaryLabelColor;
    content.prefersSideBySideTextAndSecondaryText = NO;
    return content;
}

static NSString *EnabledModCount(NSDictionary *profile) {
    NSUInteger enabled = 0;
    for (NSDictionary *row in profile[@"packages"]) if ([row[@"on"] boolValue]) ++enabled;
    return [NSString stringWithFormat:T(@"Enabled MODs · %lu", @"有効なMOD · %lu個"), (unsigned long)enabled];
}
@interface SKListController : UITableViewController
@property(nonatomic, copy) NSString *footer;
@property(nonatomic, strong) NSArray<NSString *> *lines;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
@property(nonatomic, copy) NSString *callsPackage;
#endif
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
@property(nonatomic, strong) NSURL *dllProbeFolder;
- (void)updateDllCheckForPackage:(NSString *)pid report:(NSDictionary *)report;
#endif
#ifdef SKYRIM_IOS_CLASSIC_SKSE
@property(nonatomic, copy) NSDictionary<NSNumber *,void (^)(void)> *eceActions;
@property(nonatomic, copy) NSDictionary<NSNumber *,void (^)(void)> *eceDetails;
@property(nonatomic, copy) void (^eceShown)(SKListController *);
@property(nonatomic, copy) void (^eceReturnToCharacterMenu)(void);
@property(nonatomic) NSUInteger eceLoadGeneration;
#endif
#if defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI)
@property(nonatomic, copy) NSString *raceMenuPackage;
@property(nonatomic, copy) NSString *raceMenuProfile;
@property(nonatomic, copy) NSArray<NSString *> *raceMenuFiles;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
@property(nonatomic) BOOL raceMenuStockCopy, raceMenuCopyPending;
#endif
#endif
@end
#if defined(SKYRIM_IOS_ECE_PRESET_EDIT) && (defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI))
static void CopyRaceMenuStock(SKListController *screen, NSDictionary *profile, NSDictionary *package,
                              NSString *file, NSData *data, const SkyrimRaceMenuPreset *preset);
#endif
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
static NSString *PapyrusCallStatusText(SkyrimPapyrusCallStatus status) {
    switch (status) {
    case PAPYRUS_UNEXPLAINED: return T(@"No registration request was found. The startup checks did not identify why.",
        @"登録要求を確認できませんでした。起動時の情報では理由を特定できません。");
    case PAPYRUS_UNSUPPORTED_NATIVE: return T(@"Unsupported native function",
        @"未対応のネイティブ関数");
    case PAPYRUS_UNRESOLVED: return T(@"No native match · May be a script function",
        @"対応するネイティブ関数なし · スクリプト関数の可能性あり");
    case PAPYRUS_ARGUMENT_COUNT: return T(@"This function name is supported with a different number of arguments.",
        @"この関数名には対応していますが、呼び出しの引数の数が異なります。");
    case PAPYRUS_OTHER_PROFILE: return T(@"This profile was not used at startup. Restart with it selected to check registration.",
        @"今回の起動は別のプロファイルです。このプロファイルを選んで再起動すると登録状況を確認できます。");
    case PAPYRUS_SWITCH_OFF: return T(@"PapyrusUtil 3.3 was off when this profile started.",
        @"このプロファイルの起動時にはPapyrusUtil 3.3がオフでした。");
    case PAPYRUS_SAFE_MODE: return T(@"Disabled by safe mode.",
        @"セーフモードで無効になりました。");
    case PAPYRUS_PLUGIN_LIST: return T(@"The startup plugin list could not be verified.",
        @"起動時のプラグイン一覧を確認できませんでした。");
    case PAPYRUS_NAMED_PROFILE: return T(@"PapyrusUtil requires a named profile. Select one and restart.",
        @"PapyrusUtilには追加したプロファイルが必要です。選択して再起動してください。");
    case PAPYRUS_NO_PROVIDER: return T(@"The startup scan did not detect a StorageUtil DLL in the active mod packages.",
        @"起動時に、有効なMODからStorageUtilのDLLを検出できませんでした。");
    case PAPYRUS_NO_HOOK: return T(@"This game build lacks the Papyrus registration hook.",
        @"このゲームビルドにはPapyrusの登録に必要なフックがありません。");
    case PAPYRUS_GAME_IDENTITY: return T(@"The LE executable required for PapyrusUtil could not be verified at startup.",
        @"PapyrusUtilに必要なLEの実行ファイルを起動時に確認できませんでした。");
    case PAPYRUS_NO_DLL: return T(@"StorageUtil.dll was missing from the running game view.",
        @"起動時のゲームフォルダにStorageUtil.dllがありませんでした。");
    case PAPYRUS_NO_JSON_SCRIPT: return T(@"JsonUtil.pex was missing from the running game view.",
        @"起動時のゲームフォルダにJsonUtil.pexがありませんでした。");
    case PAPYRUS_UNVERIFIED_PAIR: return T(@"Startup could not verify StorageUtil.dll and JsonUtil.pex from the same winning mod.",
        @"起動時に同じ優先MODのStorageUtil.dllとJsonUtil.pexを確認できませんでした。");
    case PAPYRUS_PAIR_API: return T(@"The selected DLL and JsonUtil.pex failed the PapyrusUtil 3.3 version or API check.",
        @"起動時に選ばれたDLLとJsonUtil.pexが、PapyrusUtil 3.3の版またはAPIの検査に合格しませんでした。");
    case PAPYRUS_UTIL_SCRIPT: return T(@"Startup could not verify a winning PapyrusUtil.pex from the mod supplying the DLL.",
        @"起動時に、DLLを提供したMODのPapyrusUtil.pexが優先されていることを確認できませんでした。");
    case PAPYRUS_STORAGE_SCRIPT: return T(@"Startup could not verify a winning StorageUtil.pex from the mod supplying the DLL.",
        @"起動時に、DLLを提供したMODのStorageUtil.pexが優先されていることを確認できませんでした。");
    case PAPYRUS_SCRIPT_API: return T(@"The selected class script failed the PapyrusUtil 3.3 version or API check.",
        @"起動時に選ばれたクラスのスクリプトが、PapyrusUtil 3.3の版またはAPIの検査に合格しませんでした。");
    case PAPYRUS_STORAGE_LANGUAGE: return T(@"StorageUtil could not identify the game language at startup. Select the game text language and restart.",
        @"StorageUtilが起動時のゲーム言語を確認できませんでした。ゲームの文字言語を選んで再起動してください。");
    case PAPYRUS_STORAGE_SAVE: return T(@"StorageUtil could not prepare per-save storage at startup.",
        @"起動時にStorageUtilのセーブ別の保存機能を準備できませんでした。");
    case PAPYRUS_REQUESTED: return T(@"Partial support · Registration requested this launch",
        @"一部対応 · 今回の起動で登録を要求済み");
    case PAPYRUS_STATUS_COUNT: break;
    }
    return nil;
}
#endif

@implementation SKListController
#ifdef SKYRIM_IOS_CLASSIC_SKSE
- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (self.eceShown) self.eceShown(self);
}
#endif
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
- (void)checkPapyrusCalls {
    static BOOL busy; /* main thread only */
    NSString *progress = T(@"Checking scripts and LE archives…", @"スクリプトとLE用アーカイブを確認中…");
    if (busy) { skyrim_mobile_show_notice(progress); return; }
    NSString *data = CanonicalSupportPath([PackageDir(self.callsPackage) stringByAppendingPathComponent:@"Data"]);
    NSString *inspectedProfile = [SelectedProfile()[@"id"] copy];
    NSString *inspectedPackage = [self.callsPackage copy];
    SKListController *results = [[SKListController alloc] initWithStyle:UITableViewStyleInsetGrouped];
    results.title = self.title;
    results.lines = @[progress];
    [self.navigationController pushViewController:results animated:YES];
    busy = YES;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        SkyrimPapyrusCalls *report = malloc(sizeof *report);
        if (report) skyrim_papyrus_calls(data.fileSystemRepresentation, skyrim_papyrusutil_models_method, report);
        dispatch_async(dispatch_get_main_queue(), ^{
            busy = NO;
            NSMutableArray<NSString *> *lines = [NSMutableArray arrayWithObject:T(
                @"PapyrusUtil 3.3 · Static calls in this mod’s loose and LE BSA scripts. Overridden scripts may appear. Dependencies and actual use are not checked. Support depends on the arguments and active profile.",
                @"PapyrusUtil 3.3 · このMODの展開済みスクリプトとLE用BSA内の静的呼び出しを調べます。上書きされたスクリプトも含まれる場合があります。依存MODの有無や実際の動作は確認しません。対応範囲は引数と使用中のプロファイルによって異なります。")];
            if (!report || report->incomplete)
                [lines addObject:T(@"Incomplete check · Some archives, scripts or calls could not be inspected within the limits.",
                                   @"確認未完了 · 読み取れないか上限を超えたアーカイブ、スクリプト、呼び出しがあります。")];
            if (!report || !report->checked)
                [lines addObject:T(@"No scripts inspected.", @"確認できたスクリプトはありません。")];
            else {
                [lines addObject:[NSString stringWithFormat:T(@"Scripts inspected · Loose %u · BSA %u",
                    @"確認したスクリプト · 展開済み %u件 · BSA内 %u件"), report->checked - report->archived, report->archived]];
                if (!report->count)
                    [lines addObject:T(@"No static calls found to StorageUtil, JsonUtil, PapyrusUtil, ActorUtil, MiscUtil or ObjectUtil in the inspected scripts.",
                                       @"確認したスクリプトにはStorageUtil、JsonUtil、PapyrusUtil、ActorUtil、MiscUtil、ObjectUtilへの静的呼び出しがありませんでした。")];
                for (unsigned i = 0; i < report->count; ++i)
                    if (!strcmp(report->calls[i].script, "StorageUtil")) {
                        [lines addObject:T(@"StorageUtil supports selected calls for global values (None) and the player. Other NPCs and lists of game objects are unsupported.",
                                           @"StorageUtilでは全体（None）とプレイヤーを対象とする一部の関数を使えます。NPC別の値や、ゲーム内の物を並べたリストには未対応です。")];
                        break;
                    }
                const BOOL sameProfile = [inspectedProfile isEqual:activeProfile];
                if (report->count && sameProfile && papyrusLaunch.captured && inspectedPackage &&
                    ![launchPackageIds containsObject:inspectedPackage])
                    [lines addObject:T(@"This mod was not loaded at startup. The list shows calls found in its files.",
                                       @"このMODは今回の起動で読み込まれていません。一覧にはファイル内で見つかった呼び出しを表示します。")];
                if (report->count && sameProfile && papyrusLaunch.captured &&
                    [inspectedProfile isEqual:SelectedProfile()[@"id"]] &&
                    FeatureSelected(SelectedProfile(), SKYRIM_FEATURE_PAPYRUSUTIL) != settingsRequested)
                    [lines addObject:T(@"The PapyrusUtil switch has changed since startup. Restart to apply it.",
                                       @"起動後にPapyrusUtilのスイッチが変わりました。変更は再起動後に反映されます。")];
                SkyrimPapyrusCallStatus assessment[SKYRIM_PAPYRUS_CALL_ROWS];
                for (unsigned i = 0; i < report->count; ++i) {
                    const SkyrimPapyrusCall *call = &report->calls[i];
                    const bool knownName = !call->modeled && skyrim_papyrusutil_models_name(call->script, call->name);
                    const bool requested = sameProfile && call->modeled &&
                        skyrim_papyrusutil_requested_method(call->script, call->name, call->arity);
                    assessment[i] = skyrim_papyrus_call_status(call, knownName, requested, sameProfile, &papyrusLaunch);
                }
                for (unsigned group = 0; group < PAPYRUS_STATUS_COUNT; ++group) {
                    BOOL first = YES;
                    for (unsigned i = 0; i < report->count; ++i) {
                        const SkyrimPapyrusCall *call = &report->calls[i];
                        if (group != assessment[i]) continue;
                        if (first) { [lines addObject:PapyrusCallStatusText(assessment[i])]; first = NO; }
                        [lines addObject:[NSString stringWithFormat:T(@"%@.%@ · Arguments %u", @"%@.%@ · 引数 %u個"),
                            @(call->script), [NSString stringWithUTF8String:call->name], call->arity]];
                    }
                }
            }
            free(report);
            results.lines = lines;
            [results.tableView reloadData];
        });
    });
}
#endif
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
- (void)updateDllCheckForPackage:(NSString *)pid report:(NSDictionary *)report {
    if ([report[@"skseDlls"] unsignedIntValue] && ValidId(pid)) {
        self.dllProbeFolder = [NSURL fileURLWithPath:PackageDir(pid) isDirectory:YES];
        self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:T(@"Check DLLs", @"DLLを診断")
            style:UIBarButtonItemStylePlain target:self action:@selector(checkInstalledDlls)];
    } else if (self.dllProbeFolder) {
        self.dllProbeFolder = nil;
        self.navigationItem.rightBarButtonItem = nil;
    }
}
- (void)checkInstalledDlls {
    UIViewController *check = skyrim_mod_dll_probe_controller(SKCurrentUILanguage(), self.dllProbeFolder);
    [self.navigationController pushViewController:check animated:YES];
}
#endif
#ifdef SKYRIM_IOS_CLASSIC_SKSE
- (void)tableView:(UITableView *)t accessoryButtonTappedForRowWithIndexPath:(NSIndexPath *)p {
    (void)t;
    void (^details)(void)=self.eceDetails[@((NSUInteger)p.row)];
    if (details) details();
}
#endif
- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)s {
    (void)t; (void)s;
    NSInteger count = (NSInteger)self.lines.count;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    if (self.callsPackage) ++count;
#endif
#if defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI)
    count += (NSInteger)self.raceMenuFiles.count;
#endif
    return count;
}
#ifdef SKYRIM_IOS_CLASSIC_SKSE
- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)p {
    [t deselectRowAtIndexPath:p animated:YES];
    NSUInteger row = (NSUInteger)p.row;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    if (self.callsPackage) {
        if (!row) { [self checkPapyrusCalls]; return; }
        --row;
    }
#endif
    void (^ece)(void)=self.eceActions[@(row)];
    if (ece) { ece(); return; }
    void (^details)(void)=self.eceDetails[@(row)];
    if (details) { details(); return; }
#if defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI)
    if (row < self.lines.count || row - self.lines.count >= self.raceMenuFiles.count) return;
    NSMutableDictionary *profile = ProfileById(self.raceMenuProfile);
    NSDictionary *package = LoadPackage(self.raceMenuPackage);
    NSString *file = self.raceMenuFiles[row - self.lines.count];
    NSArray *enabled = EnabledPackageIds(profile);
    if (!profile || ![enabled containsObject:self.raceMenuPackage]) {
        skyrim_mobile_show_notice(T(@"Enable this preset package in the profile first.",
                                    @"先にこのプロファイルでプリセットのMODを有効にしてください。"));
        return;
    }
    SkyrimRaceMenuPreset preset;
    BOOL shadowed = NO;
    NSData *data = RaceMenuWinningPreset(package, enabled, file, &shadowed);
    if (shadowed) {
        skyrim_mobile_show_notice(T(@"A later enabled MOD supplies this preset. Open that MOD to select its copy.",
                                    @"後のMODのプリセットが優先されます。そのMODを開いて選択してください。"));
        return;
    }
    if (!data || skyrim_racemenu_preset_parse(data.bytes, data.length, &preset) != SKYRIM_RACEMENU_PRESET_OK) {
        skyrim_mobile_show_notice(T(@"This file is not a readable RaceMenu LE preset.",
                                    @"読み取れるRaceMenu LEプリセットではありません。"));
        return;
    }
#if defined(SKYRIM_IOS_ECE_PRESET_EDIT) && (defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI))
    if (self.raceMenuStockCopy) {
        CopyRaceMenuStock(self, profile, package, file, data, &preset);
        return;
    }
#endif
    id previous = profile[@"pendingPreset"];
    profile[@"pendingPreset"] = @{@"request":NSUUID.UUID.UUIDString, @"package":self.raceMenuPackage,
                                   @"file":file, @"sha256":HexDigest(data)};
    if (!SaveState()) {
        profile[@"pendingPreset"] = previous;
        skyrim_mobile_show_notice(T(@"Could not save the pending preset.", @"プリセットの適用設定を保存できませんでした。"));
        return;
    }
    skyrim_mobile_show_notice(T(@"After restarting, open character creation to apply only Nose Height.",
                                @"アプリ再起動後にキャラクター作成を開くと、鼻の高さだけを反映します。"));
#endif
}
#endif
- (NSString *)tableView:(UITableView *)t titleForFooterInSection:(NSInteger)s { (void)t; (void)s; return self.footer; }
- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)p {
    (void)t;
    UITableViewCell *c = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
    NSUInteger row = (NSUInteger)p.row;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    if (self.callsPackage) {
        if (!row) {
            c.textLabel.text = T(@"Check PapyrusUtil calls", @"PapyrusUtilの呼び出しを確認");
            c.textLabel.numberOfLines = 0;
            c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
            c.accessibilityIdentifier = @"mod-papyrusutil-calls";
            return c;
        }
        --row;
    }
#endif
#if defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI)
    if (row >= self.lines.count && row - self.lines.count < self.raceMenuFiles.count) {
        c.textLabel.text = T(@"Apply Nose Height on next launch", @"次回起動時に鼻の高さを反映");
#if defined(SKYRIM_IOS_ECE_PRESET_EDIT) && (defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI))
        if (self.raceMenuStockCopy)
            c.textLabel.text = T(@"Copy 18 standard sliders for the current character", @"現在のキャラクター用に標準スライダー18項目をコピー");
#endif
        NSString *file = self.raceMenuFiles[row - self.lines.count];
        c.textLabel.text = [c.textLabel.text stringByAppendingFormat:@"\n%@", file];
        c.accessibilityIdentifier = [@"mod-racemenu-apply-" stringByAppendingString:file];
        c.isAccessibilityElement = YES;
        c.accessibilityLabel = c.textLabel.text;
        c.accessibilityTraits |= UIAccessibilityTraitButton;
        c.textLabel.numberOfLines = 0;
        c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        return c;
    }
#endif
    c.textLabel.text = self.lines[row]; c.textLabel.numberOfLines = 0;
    c.textLabel.font = [UIFont systemFontOfSize:14]; c.selectionStyle = UITableViewCellSelectionStyleNone;
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    if (self.eceActions[@(row)] || self.eceDetails[@(row)]) {
        c.selectionStyle=UITableViewCellSelectionStyleDefault;
        c.accessoryType=self.eceDetails[@(row)] && self.eceActions[@(row)] ?
            UITableViewCellAccessoryDetailButton : UITableViewCellAccessoryDisclosureIndicator;
        c.accessibilityTraits|=UIAccessibilityTraitButton;
    }
#endif
    return c;
}
@end

@interface SKConflicts : UITableViewController
@property(nonatomic, strong) NSArray<NSDictionary *> *groups;
@end
@implementation SKConflicts
- (void)viewDidLoad {
    [super viewDidLoad]; self.title = T(@"Conflicts", @"競合"); self.groups = nil;
    /* Large MOD sets can list tens of thousands of files: read off the main thread. */
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSArray *groups = ConflictSummary();
        dispatch_async(dispatch_get_main_queue(), ^{ self.groups = groups; [self.tableView reloadData]; });
    });
}
- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)s { (void)t; (void)s; return self.groups.count ? (NSInteger)self.groups.count : 1; }
- (NSString *)tableView:(UITableView *)t titleForFooterInSection:(NSInteger)s {
    (void)t; (void)s;
    return T(@"Files from MODs lower in the MOD list replace the same files from MODs above them. Original .esm and .bsa files are never replaced. This shows the current launch.",
             @"MOD一覧で下にあるMODのファイルが、上のMODの同じファイルを上書きします。元の.esmと.bsaは上書きされません。今回の起動時の状態です。");
}
- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)p {
    (void)t;
    UITableViewCell *c = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:nil];
    if (!self.groups.count) {
        c.textLabel.text = self.groups ? T(@"No conflicts", @"競合はありません") : T(@"Loading…", @"読み込み中…");
        c.selectionStyle = UITableViewCellSelectionStyleNone; return c;
    }
    NSDictionary *g = self.groups[p.row];
    c.textLabel.text = [NSString stringWithFormat:T(@"%@ replaces %@", @"%@ が %@ を上書き"), g[@"winner"], g[@"loser"]];
    c.textLabel.numberOfLines = 2;
    c.detailTextLabel.text = [NSString stringWithFormat:T(@"%lu files", @"%lu個のファイル"), (unsigned long)[g[@"files"] count]];
    c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
    return c;
}
- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)p {
    [t deselectRowAtIndexPath:p animated:YES];
    if (!self.groups.count) return;
    SKListController *list = [[SKListController alloc] initWithStyle:UITableViewStyleInsetGrouped];
    NSArray *files = self.groups[p.row][@"files"];
    list.lines = files.count > 500 ? [files subarrayWithRange:NSMakeRange(0, 500)] : files;
    list.title = T(@"Files", @"ファイル");
    [self.navigationController pushViewController:list animated:YES];
}
@end

@interface SKProfiles : UITableViewController @end
@implementation SKProfiles
- (void)viewDidLoad {
    [super viewDidLoad]; self.title = T(@"Profiles", @"プロファイル");
    self.tableView.semanticContentAttribute = SKCurrentUILanguage() == SKUIArabic ?
        UISemanticContentAttributeForceRightToLeft : UISemanticContentAttributeForceLeftToRight;
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemAdd target:self action:@selector(add)];
}
- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)s { (void)t; (void)s; return (NSInteger)Profiles().count; }
- (NSString *)tableView:(UITableView *)t titleForHeaderInSection:(NSInteger)s {
    (void)t; (void)s;
    return T(@"Profile for next launch", @"次回起動のプロファイル");
}
- (NSString *)tableView:(UITableView *)t titleForFooterInSection:(NSInteger)s {
    (void)t; (void)s;
    return T(@"The checked profile is used from the next launch. Each profile has its own MODs, plugin order, settings files and saves. Swipe to rename or delete.",
             @"チェックしたプロファイルが次回起動から使われます。プロファイルごとにMOD・プラグインの並び・設定ファイル・セーブが別々です。左にスワイプで名前変更・削除。");
}
- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)p {
    NSDictionary *profile = Profiles()[p.row];
    UITableViewCell *c = [t dequeueReusableCellWithIdentifier:@"profile"];
    if (!c) c = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"profile"];
    UIListContentConfiguration *content = ModListContent();
    content.text = ProfileName(profile);
    content.secondaryText = [EnabledModCount(profile) stringByAppendingString:
        [profile[@"id"] isEqual:activeProfile] ? T(@" · running now", @" · 現在使用中") : @""];
    c.contentConfiguration = content;
    c.accessoryType = [profile[@"id"] isEqual:SelectedProfile()[@"id"]] ? UITableViewCellAccessoryCheckmark : UITableViewCellAccessoryNone;
    return c;
}
- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)p {
    [t deselectRowAtIndexPath:p animated:YES];
    state[@"next"] = Profiles()[p.row][@"id"]; SaveState(); [t reloadData];
    [NSNotificationCenter.defaultCenter postNotificationName:@"SKModsChanged" object:nil];
    skyrim_mobile_show_notice(T(@"Profile saved. Save your game, then fully close and reopen the app.", @"プロファイルを保存しました。ゲーム内で保存し、アプリを完全終了して開き直すと切り替わります。"));
}
- (void)askName:(NSString *)title initial:(NSString *)initial done:(void (^)(NSString *))done {
    UIAlertController *a = [UIAlertController alertControllerWithTitle:title message:nil preferredStyle:UIAlertControllerStyleAlert];
    [a addTextFieldWithConfigurationHandler:^(UITextField *f) { f.text = initial; }];
    [a addAction:[UIAlertAction actionWithTitle:T(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [a addAction:[UIAlertAction actionWithTitle:T(@"OK", @"OK") style:UIAlertActionStyleDefault handler:^(UIAlertAction *x) {
        (void)x; NSString *name = [a.textFields.firstObject.text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        if (name.length) done(name);
    }]];
    [self presentViewController:a animated:YES completion:nil];
}
- (void)add {
    [self askName:T(@"New profile", @"新しいプロファイル") initial:@"MOD" done:^(NSString *name) {
        NSMutableDictionary *profile = CreateProfileFrom(SelectedProfile(), name);
        if (profile) {
            [Profiles() addObject:profile];
            if (!SaveState()) {
                [Profiles() removeObjectIdenticalTo:profile];
                [NSFileManager.defaultManager removeItemAtPath:ProfileDir(profile) error:NULL];
                profile = nil;
            }
        }
        if (!profile) {
            skyrim_mobile_show_notice(T(@"Could not create the profile.", @"プロファイルを作成できませんでした。"));
            return;
        }
        [self.tableView reloadData];
        skyrim_mobile_show_notice(T(@"Profile created. Select it and restart the app to save to this profile.",
            @"新しいプロファイルを作りました。選んでからアプリを起動し直すと、そのプロファイルにセーブできます。"));
    }];
}
- (UISwipeActionsConfiguration *)tableView:(UITableView *)t trailingSwipeActionsConfigurationForRowAtIndexPath:(NSIndexPath *)p {
    NSMutableDictionary *profile = Profiles()[p.row];
    NSMutableArray *actions = [NSMutableArray array];
    if (!IsBenchmarkProfile(profile[@"id"])) [actions addObject:[UIContextualAction contextualActionWithStyle:UIContextualActionStyleNormal title:T(@"Rename", @"名前変更")
        handler:^(UIContextualAction *a, UIView *v, void (^done)(BOOL)) {
        (void)a; (void)v;
        [self askName:T(@"Rename", @"名前変更") initial:profile[@"name"] done:^(NSString *name) { profile[@"name"] = name; SaveState(); [t reloadData]; }];
        done(YES);
    }]];
    if (![profile[@"id"] isEqual:@"default"] && ![profile[@"id"] isEqual:activeProfile] &&
        ![profile[@"id"] isEqual:saveCopyTargetID]) {
        [actions addObject:[UIContextualAction contextualActionWithStyle:UIContextualActionStyleDestructive title:T(@"Delete", @"削除")
            handler:^(UIContextualAction *a, UIView *v, void (^done)(BOOL)) {
            (void)a; (void)v;
            UIAlertController *c = [UIAlertController alertControllerWithTitle:T(@"Delete this profile and its saves?", @"このプロファイルとセーブを削除しますか？")
                message:T(@"Saves in this profile are deleted permanently. MOD files stay installed.", @"このプロファイルのセーブは完全に削除され、元に戻せません。MOD自体は残ります。") preferredStyle:UIAlertControllerStyleAlert];
            [c addAction:[UIAlertAction actionWithTitle:T(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
            [c addAction:[UIAlertAction actionWithTitle:T(@"Delete", @"削除") style:UIAlertActionStyleDestructive handler:^(UIAlertAction *x) {
                (void)x;
                if ([profile[@"id"] isEqual:saveCopyTargetID]) {
                    skyrim_mobile_show_notice(T(@"This profile is receiving a save copy.", @"このプロファイルへセーブをコピー中です。"));
                    return;
                }
                skyrim_remove_tree(ProfileDir(profile).fileSystemRepresentation);
                skyrim_remove_tree([[Base() stringByAppendingPathComponent:@"Views"] stringByAppendingPathComponent:profile[@"id"]].fileSystemRepresentation);
                if ([state[@"next"] isEqual:profile[@"id"]]) state[@"next"] = @"default";
                if (IsBenchmarkProfile(profile[@"id"])) [state removeObjectForKey:@"benchmarkProfile"];
                [Profiles() removeObject:profile]; SaveState(); [t reloadData];
            }]];
            [self presentViewController:c animated:YES completion:nil];
            done(YES);
        }]];
    }
    return actions.count ? [UISwipeActionsConfiguration configurationWithActions:actions] : nil;
}
@end

#ifdef SKYRIM_IOS_ENB
static NSString *SelectedEnbColorFile(NSString *packageId, NSString *profileId) {
    NSDictionary *saved = ProfileById(profileId)[@"enbColorLut"];
    if (![saved isKindOfClass:NSDictionary.class] || ![saved[@"package"] isEqual:packageId]) return nil;
    NSString *file = saved[@"file"];
    return [file isKindOfClass:NSString.class] && file.length ? file : nil;
}

static UIBarButtonItem *EnbColorButton(NSString *packageId, NSString *profileId, void (^selectionChanged)(void)) {
    NSString *root = [PackageDir(packageId) stringByAppendingPathComponent:@"EnbPreset"];
    UIDeferredMenuElement *choices = [UIDeferredMenuElement elementWithUncachedProvider:^(void (^completion)(NSArray<UIMenuElement *> *)) {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            NSMutableArray<NSString *> *files = [NSMutableArray array];
            NSDirectoryEnumerator *walk = [NSFileManager.defaultManager enumeratorAtPath:root];
            for (NSString *relative in walk) {
                if ([walk.fileAttributes[NSFileType] isEqual:NSFileTypeSymbolicLink]) { [walk skipDescendants]; continue; }
                if (![relative.pathExtension.lowercaseString isEqual:@"png"]) continue;
                unsigned edge;
                if (skyrim_enb_read_lut(root.fileSystemRepresentation, relative.UTF8String, &edge, NULL))
                    [files addObject:relative];
            }
            [files sortUsingSelector:@selector(localizedStandardCompare:)];
            dispatch_async(dispatch_get_main_queue(), ^{
                NSMutableArray<UIMenuElement *> *actions = [NSMutableArray array];
                NSString *active = SelectedEnbColorFile(packageId, profileId);
                void (^choose)(NSString *) = ^(NSString *file) {
                    NSMutableDictionary *profile = SelectedProfile();
                    if (![profile[@"id"] isEqual:profileId]) return;
                    id old = profile[@"enbColorLut"];
                    if (file) profile[@"enbColorLut"] = @{@"package":packageId, @"file":file};
                    else [profile removeObjectForKey:@"enbColorLut"];
                    if (!SaveState()) {
                        if (old) profile[@"enbColorLut"] = old; else [profile removeObjectForKey:@"enbColorLut"];
                        Notice(T(@"Could not save this profile.", @"プロファイルを保存できませんでした。"));
                        return;
                    }
                    selectionChanged();
                    Notice(T(@"Color selection saved. Enable the MOD and fully restart the app to apply.",
                             @"色調の選択を保存しました。MODを有効にしてアプリを完全終了し、起動し直すと反映します。"));
                };
                if (active) {
                    UIAction *clear = [UIAction actionWithTitle:T(@"Use display settings", @"画面の色調設定に戻す")
                        image:nil identifier:nil handler:^(__unused UIAction *action) { choose(nil); }];
                    [actions addObject:clear];
                }
                for (NSString *file in files) {
                    UIAction *a = [UIAction actionWithTitle:file image:nil identifier:nil handler:^(__unused UIAction *action) { choose(file); }];
                    a.state = [active isEqual:file] ? UIMenuElementStateOn : UIMenuElementStateOff;
                    [actions addObject:a];
                }
                if (!files.count) {
                    UIAction *empty = [UIAction actionWithTitle:T(@"No compatible horizontal RGB LUT PNG in this preset.",
                        @"このプリセットには対応する横一列のRGB LUT PNGがありません。") image:nil identifier:nil handler:^(__unused UIAction *action) {}];
                    empty.attributes = UIMenuElementAttributesDisabled;
                    [actions addObject:empty];
                }
                completion(actions);
            });
        });
    }];
    return [[UIBarButtonItem alloc] initWithTitle:T(@"Color LUT", @"色調LUT") menu:[UIMenu menuWithChildren:@[choices]]];
}
#endif

/* A published package UUID identifies immutable Data across profiles. Never
 * update package.json: the mesh and deployment paths use its original identity. */
static NSCache<NSString *, NSDictionary *> *UpdatedFileReports(void) {
    static NSCache *cache;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ cache = [NSCache new]; cache.countLimit = 256; });
    return cache;
}

static NSDictionary *CurrentFileReport(NSDictionary *package) {
    NSDictionary *saved = package[@"report"];
    if (![saved isKindOfClass:NSDictionary.class]) saved = nil;
    id version = saved[@"scanVersion"];
    if (IsEnbPresetPackage(package) || IsMeshPackage(package) ||
        ([version isKindOfClass:NSNumber.class] && [version integerValue] >= PackageFileCheckVersion)) return saved;
    return ValidId(package[@"id"]) ? [UpdatedFileReports() objectForKey:package[@"id"]] : nil;
}

static NSString *const FileReportUpdated = @"SKModFileReportUpdated";

/* Only opening the details of an older package requests a scan. A serial
 * utility queue also lets a second opening reuse the first successful scan. */
static void UpdateInstalledFileReport(NSString *pid, void (^completion)(NSDictionary *)) {
    static dispatch_queue_t queue;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ queue = dispatch_queue_create("SkyrimIOS.mod-file-check",
        dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0)); });
    dispatch_async(queue, ^{
        NSDictionary *report = [UpdatedFileReports() objectForKey:pid];
        if (!report) {
            NSString *data = CanonicalSupportPath([PackageDir(pid) stringByAppendingPathComponent:@"Data"]);
            char resolved[PATH_MAX];
            // Resolve the system container alias only. Reject links from the installed copy.
            if (data && realpath(data.fileSystemRepresentation, resolved) && !strcmp(data.fileSystemRepresentation, resolved))
                report = ScanPackageFiles(data);
            if (report && ![report[@"incomplete"] boolValue]) [UpdatedFileReports() setObject:report forKey:pid];
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            if (report && ![report[@"incomplete"] boolValue])
                [NSNotificationCenter.defaultCenter postNotificationName:FileReportUpdated object:pid];
            completion(report);
        });
    });
}

/* The first finding also appears in the MOD list. */
static NSArray<NSString *> *ReportLines(NSDictionary *package, NSDictionary *r) {
    if (IsEnbPresetPackage(package)) return @[EnbPresetGuidance()];
    NSDictionary *o = package[@"optimized"];
    if (!r) return IsMeshPackage(package) ? @[] :
        @[T(@"Open this MOD to update its file check.", @"このMODの詳細を開くと、導入済みのファイルを再検査します。")];
    NSMutableArray *bad = [NSMutableArray array], *warn = [NSMutableArray array], *info = [NSMutableArray array];
    unsigned (^n)(NSString *) = ^unsigned(NSString *k) { return [r[k] unsignedIntValue]; };
    if (n(@"sePlugins")) [bad addObject:[NSString stringWithFormat:T(@"%u plugins have a Special Edition header. Use the Skyrim LE release.", @"SE形式のプラグインが%u件あります。Skyrim LE用を選んでください。"), n(@"sePlugins")]];
    if (n(@"esl")) [bad addObject:T(@"⛔ ESL files are not supported by the 2011 engine", @"⛔ ESLは2011年版のエンジンでは使えません")];
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
    if (n(@"skseDlls")) [warn addObject:[NSString stringWithFormat:T(@"%u SKSE DLLs can be checked in this MOD's details",
        @"このMODのSKSE用DLL %u個は詳細画面から診断できます"), n(@"skseDlls")]];
#else
    if (n(@"skseDlls")) [warn addObject:[NSString stringWithFormat:T(@"%u SKSE DLLs detected. This build cannot check their game functions.", @"SKSE DLLが%u件あります。このビルドではゲーム内の機能を検査できません。"), n(@"skseDlls")]];
#endif
    if (n(@"seMeshes")) [warn addObject:[NSString stringWithFormat:T(@"⚠️ %u Special Edition mesh(es): may look broken or crash", @"⚠️ SE用のメッシュ %u個：表示崩れや落ちる可能性"), n(@"seMeshes")]];
    if (n(@"hkx64")) [warn addObject:[NSString stringWithFormat:T(@"⚠️ Incompatible 64-bit HKX detected (%u). Use Skyrim LE files.",
        @"⚠️ LE非対応の64ビットHKXが%u件あります。LE用のファイルを使ってください。"), n(@"hkx64")]];
    if (n(@"skseScripts")) [warn addObject:[NSString stringWithFormat:T(@"%u scripts contain SKSE references. The file check cannot confirm which functions run.",
        @"%u件のスクリプトにSKSEの記載があります。実際に使われる関数はファイル検査だけでは分かりません。"), n(@"skseScripts")]];
    if (n(@"mcm")) [warn addObject:T(@"Scripts reference SkyUI's configuration menu. Check SkyUI and its support scripts in the active profile.", @"SkyUIの設定メニューを参照しています。使用するプロファイルでSkyUIと前提スクリプトを確認してください。")];
    if (n(@"foreignBsas") || n(@"foreignMeshes")) [warn addObject:T(@"⚠️ Files from another game version", @"⚠️ 別のゲーム用のファイルが含まれています")];
    if (n(@"seBsas") || n(@"dx10")) [warn addObject:T(@"Special Edition archives or DX10 textures remain after import. Check the LE download or conversion results.", @"取り込み後もSE用BSAまたはDX10テクスチャが残っています。LE用の配布物と変換結果を確認してください。")];
    if (n(@"incomplete") || n(@"unknownTextures")) [warn addObject:T(@"File check incomplete. Some entries could not be read or identified.", @"一部のファイルは読み取りまたは形式の判定ができませんでした。")];
    if (n(@"textures")) {
        unsigned long long bytes=r[@"textureBytes"] ? [r[@"textureBytes"] unsignedLongLongValue] : ((unsigned long long)n(@"textureMB") << 20);
        if (bytes) [info addObject:[NSString stringWithFormat:T(@"Loose texture data inspected: about %@. Actual memory use varies.", @"確認した展開済みテクスチャは約%@です。実際の使用メモリは場面によって変わります。"),
            [NSByteCountFormatter stringFromByteCount:(long long)bytes countStyle:NSByteCountFormatterCountStyleMemory]]];
    }
    if ([o isKindOfClass:NSDictionary.class]) {
        unsigned changed = [o[@"trimmed"] unsignedIntValue] + [o[@"transcoded"] unsignedIntValue] + [o[@"reheadered"] unsignedIntValue];
        if (changed || [o[@"seArchives"] unsignedIntValue])
            [info addObject:[NSString stringWithFormat:T(@"Auto-optimized: %u texture(s) (limit %@), %u SE archive(s) unpacked", @"自動最適化：テクスチャ %u個（上限 %@）、SE用BSA %u個を展開"),
                changed, [o[@"limit"] unsignedIntValue] ? [o[@"limit"] stringValue] : T(@"none", @"なし"), [o[@"seArchives"] unsignedIntValue]]];
        if ([o[@"unsupported"] unsignedIntValue] || [o[@"failed"] unsignedIntValue])
            [warn addObject:[NSString stringWithFormat:T(@"⚠️ %u texture(s) could not be converted", @"⚠️ 変換できなかったテクスチャ %u個"),
                [o[@"unsupported"] unsignedIntValue] + [o[@"failed"] unsignedIntValue]]];
    }
    if (!bad.count && !warn.count) [info insertObject:n(@"scanVersion") >= PackageFileCheckVersion ?
        T(@"No known format issue found in the files checked.", @"検査したファイルに既知の形式の問題はありません。") :
        T(@"Earlier file check recorded no format warning.", @"以前のファイル検査に形式の警告は記録されていません。") atIndex:0];
    [bad addObjectsFromArray:warn]; [bad addObjectsFromArray:info];
    return bad;
}

static NSString *PackageSummary(NSDictionary *package, BOOL inGameFiles) {
    NSString *size = [NSByteCountFormatter stringFromByteCount:[package[@"bytes"] longLongValue] countStyle:NSByteCountFormatterCountStyleFile];
    NSString *count = [NSString stringWithFormat:T(@"%@ · %@ files", @"%@ · %@ファイル"), size, package[@"files"] ?: @0];
    if (!IsEnbPresetPackage(package)) {
        NSString *status = inGameFiles ? T(@"Files included at startup", @"起動時にファイルを配置済み")
                                      : T(@"Inactive this launch", @"今回は未使用");
        count = [NSString stringWithFormat:@"%@ · %@", status, count];
    }
    NSString *finding = ReportLines(package, CurrentFileReport(package)).firstObject;
    return finding ? [NSString stringWithFormat:@"%@\n%@", count, finding] : count;
}

#ifdef SKYRIM_IOS_CLASSIC_SKSE
/* First-wave MOD features found in the selected profile. Off by default; each
 * switch applies at the next launch. Detection is by file name only. */
static NSString *FeatureName(unsigned feature) {
    switch (feature) {
    case SKYRIM_FEATURE_FUZ: return T(@"Fuz Ro D-oh 6.1 (subtitles and lip sync for unvoiced lines)", @"Fuz Ro D-oh 6.1（無音声の台詞に字幕と口の動き）");
    case SKYRIM_FEATURE_PAPYRUSUTIL:
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
        return T(@"PapyrusUtil 3.3 (partial)", @"PapyrusUtil 3.3（一部対応）");
#else
        return T(@"PapyrusUtil (JsonUtil settings)", @"PapyrusUtil（JsonUtilの設定）");
#endif
    case SKYRIM_FEATURE_PRECACHE_KILLER: return @"ShowRaceMenu Precache Killer 1.3";
    case SKYRIM_FEATURE_RACEMENU: return @"RaceMenu";
    case SKYRIM_FEATURE_NIOVERRIDE: return @"NetImmerse Override";
    case SKYRIM_FEATURE_ECE: return @"Enhanced Character Edit";
    case SKYRIM_FEATURE_ENB: return T(@"ENB preset (the ENB DLL itself is never loaded)", @"ENBプリセット（ENB本体のDLLは読み込みません）");
    case SKYRIM_FEATURE_ENHANCED_CAMERA: return @"Enhanced Camera";
    case SKYRIM_FEATURE_SAFETY_LOAD: return T(@"Safety Load 1.2 (loading screens, trial)", @"Safety Load 1.2（ロード中・試験）");
    case SKYRIM_FEATURE_HDT_PHYSICS: return @"HDT Physics Extensions";
    case SKYRIM_FEATURE_HDT_HIGHHEELS: return @"HDT High Heels";
    }
    return @"";
}

static BOOL SaveProfileToggle(UISwitch *toggle, NSString *key) {
    NSMutableDictionary *profile = SelectedProfile();
    const BOOL previous = [profile[key] isEqual:@YES];
    profile[key] = toggle.on ? @YES : nil;
    if (SaveState()) return YES;
    profile[key] = previous ? @YES : nil;
    toggle.on = previous;
    return NO;
}

#if defined(SKYRIM_IOS_MOD_HOOKS) && defined(SKYRIM_IOS_CLASSIC_PAPYRUSUTIL)
static NSString *HighHeelLaunchReason(void) {
    switch (heelLaunchStatus) {
    case HeelLaunchOff: return T(@"Off at startup.", @"起動時の設定はオフでした。");
    case HeelLaunchSafeMode: return T(@"Disabled by safe mode.", @"セーフモードで無効になりました。");
    case HeelLaunchPluginList: return T(@"The startup plugin list could not be verified.", @"起動時のプラグイン一覧を確認できませんでした。");
    case HeelLaunchSkyUI: return T(@"The SkyUI trial was inactive at startup.", @"起動時にSkyUI試験が無効でした。");
    case HeelLaunchHooks: return T(@"The game build lacks the required High Heels hooks.", @"ゲーム部分に必要なHigh Heelsフックがありません。");
    case HeelLaunchPluginMissing: return T(@"hdtHighHeel.esm was inactive at startup.", @"起動時にhdtHighHeel.esmが無効でした。");
    case HeelLaunchAssets: return T(@"The required original High Heels files could not be verified.", @"必要なHigh Heelsの元ファイルを確認できませんでした。");
    case HeelLaunchSettings: return T(@"The original High Heels INI is required.", @"High Heelsの初期INIが必要です。");
    case HeelLaunchSetupFailed: return T(@"High Heels could not be initialized.", @"High Heelsを初期化できませんでした。");
    default: return nil;
    }
}

static NSString *HighHeelLaunchText(NSString *profileID) {
    if (![profileID isEqualToString:heelLaunchProfile]) return nil;
    if (heelLaunchStatus == HeelLaunchEnabled)
        return T(@"Enabled for this launch.", @"今回の起動では有効です。");
    NSString *reason = HighHeelLaunchReason();
    return reason ? [@[T(@"Disabled for this launch.", @"今回の起動では無効です。"), reason]
        componentsJoinedByString:@" "] : nil;
}
#endif

@interface SKFeatures : UITableViewController
@property(nonatomic) SkyrimFeatureScan scan;
@property(nonatomic, strong) NSArray<NSNumber *> *found;
@property(nonatomic, copy) NSString *nioverrideDetails;
@property(nonatomic, copy) NSString *shownProfileID;
@end

/* Read one bounded snapshot at a time on explicit request. No slot byte,
 * visible coefficient or diagnostic observation can arm a guest write. */
typedef struct {
    uint64_t slots;
    int error;
    SkyrimEceSlotStatus status[40];
    float value[40];
    uint8_t digest[40][32];
    SkyrimEceSlotStatus face_status[40];
    SkyrimEceStockFace face[40];
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    uint32_t stock_source[40];
    bool vertex_source[40];
#endif
} EcePreviews;

/* The selected profile can differ from the one actually deployed. Never
 * fall back to an old Views directory or a shadowed package on disk. */
static NSString *LaunchedEceView(NSString *pid) {
    if (![pid isEqual:activeProfile] || !launchPackageIds.count || launchWithoutMods || launchPluginListFailed ||
        (![pid isEqual:@"default"] && !ValidId(pid))) return nil;
    return CanonicalSupportPath([[Base() stringByAppendingPathComponent:@"Views"] stringByAppendingPathComponent:pid]);
}

static NSString *EceDataDirectory(NSString *view) {
    char data[PATH_MAX];
    if (!view || skyrim_plugin_lookup_child_path(view.fileSystemRepresentation, "Data", data, sizeof data) != 1) return nil;
    return [NSFileManager.defaultManager stringWithFileSystemRepresentation:data length:strlen(data)];
}

static EcePreviews InspectEcePresets(NSString *directory, BOOL bundled, BOOL values) {
    _Static_assert(SKYRIM_ECE_BUNDLED_COUNT <= 40, "preview array capacity");
    EcePreviews result = {0};
    if (bundled) {
        if (!directory) return result;  // No deployed view for the selected profile.
        char data[PATH_MAX];
        int found = skyrim_plugin_lookup_child_path(directory.fileSystemRepresentation, "Data", data, sizeof data);
        if (found != 1) { result.error = found < 0 ? errno : ENOENT; return result; }
        directory = [NSFileManager.defaultManager stringWithFileSystemRepresentation:data length:strlen(data)];
    }
    int fd = OpenEceProfileDirectory(directory);
    if (fd < 0) { result.error = errno; return result; }
    result.error = bundled ? skyrim_mod_list_ece_bundled(fd, &result.slots) : skyrim_mod_list_ece_slots(fd, &result.slots);
    if (result.error == ENOENT) result.error = 0;  // Optional preset folder.
    const unsigned count = bundled ? SKYRIM_ECE_BUNDLED_COUNT : 40;
    for (unsigned i = 0; values && !result.error && i < count; ++i) {
        if (!(result.slots & (UINT64_C(1) << i))) continue;
        uint8_t *bytes = NULL;
        size_t length = 0;
        int error = bundled ? skyrim_mod_read_ece_bundled(fd, i, &bytes, &length)
                            : skyrim_mod_read_ece_slot(fd, i + 1, &bytes, &length);
        result.status[i] = error ? SKYRIM_ECE_SLOT_MALFORMED :
            skyrim_ece_slot_stock_nose_height((const char *)bytes, length, &result.value[i]);
        bool hashed = !error && EceDigest(bytes,length,result.digest[i]);
        result.face_status[i] = hashed ? skyrim_ece_slot_face_preview((const char *)bytes, length, &result.face[i])
                                       : SKYRIM_ECE_SLOT_MALFORMED;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
        if (hashed) {
            EceSlotVertices vertices;
            bool parsed = ece_slot_vertices((const char *)bytes, length, &vertices) == ECE_VERTEX_OK;
            SkyrimEceReference reference = skyrim_ece_reference((const char *)bytes, length, parsed ? vertices.vertex_num : 0);
            result.stock_source[i] = reference.stock_head;
            result.vertex_source[i] = parsed && reference.stock_head && vertices.version_two &&
                vertices.vertex_num == reference.vertices &&
                result.face_status[i] == SKYRIM_ECE_SLOT_OK && result.face[i].present;
        }
#endif
        if (!hashed && result.status[i]==SKYRIM_ECE_SLOT_OK) result.status[i]=SKYRIM_ECE_SLOT_MALFORMED;
        free(bytes);
    }
    close(fd);
    return result;
}

static unsigned EceFieldCount(const SkyrimEceStockFace *face) {
    return (unsigned)__builtin_popcount(face->present);
}

static NSString *EceValueText(const EcePreviews *rows, unsigned i, BOOL stockFace) {
    SkyrimEceSlotStatus status = stockFace ? rows->face_status[i] : rows->status[i];
    if (stockFace && status == SKYRIM_ECE_SLOT_OK) {
        if (!rows->face[i].present)
            return T(@"No standard face values in this file.", @"このファイルには標準の顔の値が含まれていません。");
        return [NSString stringWithFormat:T(@"Standard face settings · %u/18", @"顔の標準項目 · %u/18"),
                                          EceFieldCount(&rows->face[i])];
    }
    if (status == SKYRIM_ECE_SLOT_OK)
        return [NSString stringWithFormat:T(@"Nose Height %.6f", @"鼻の高さ %.6f"), (double)rows->value[i]];
    if (status == SKYRIM_ECE_SLOT_NO_NOSE_HEIGHT)
        return T(@"No Nose Height value", @"鼻の高さの値がありません");
    if (status == SKYRIM_ECE_SLOT_UNSUPPORTED_VERSION)
        return T(@"Unsupported preset version", @"このバージョンのプリセットには未対応です");
    return T(@"Could not verify this preset", @"このプリセットを確認できませんでした");
}

#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
static BOOL EceFaceAwaitingGame(const SkyrimEceView *v) {
    return v->status == SKYRIM_ECE_VERTEX_SAVING || (v->choice.face.present && v->status >= SKYRIM_ECE_CONFIRMED && v->status <= SKYRIM_ECE_GEOMETRY_VERIFIED);
}

static NSString *EceStatusText(SkyrimEceView v) {
    if (v.quarantined || ece_nose_edit_must_discard())
        return T(@"The trial could not verify the edit. Restart and use your original profile.",
                 @"編集結果を確認できませんでした。再起動して元のプロファイルを使ってください。");
    if (v.status == SKYRIM_ECE_VERTEX_SAVING)
        return T(@"Keep character creation open while ECE records the vertex edits.", @"頂点の変更を記録しています。キャラクター作成画面を開いたままお待ちください。");
    if (v.status == SKYRIM_ECE_VERTEX_SAVED)
        return T(@"ECE recorded the vertex edits. Finish character creation and make a new game save.", @"ECEに頂点の変更を記録しました。キャラクター作成を終え、新しいスロットにゲームをセーブしてください。");
    if (v.status==SKYRIM_ECE_VERTEX_PREVIEWED)
        return T(@"Preview applied. You can try another preset or choose Apply and record vertices to keep these edits.",
                 @"プレビューを反映しました。別のプリセットを試せます。この変更を残すには「頂点を反映して記録」を選んでください。");
    if (v.status==SKYRIM_ECE_APPLIED) {
        if (v.choice.face.present)
            return [NSString stringWithFormat:T(@"Standard face settings applied (%u/18). Check the face in the game.",
                                                @"顔の標準項目（%u/18）を反映しました。ゲーム画面で顔を確認してください。"),
                                              EceFieldCount(&v.choice.face)];
        return T(@"Nose Height was applied. Check the face in the game.", @"鼻の高さを反映しました。ゲーム画面で顔を確認してください。");
    }
    if (v.status==SKYRIM_ECE_UNCHANGED) {
        if (v.choice.face.present)
            return [NSString stringWithFormat:T(@"All selected face settings already match (%u/18).",
                                                @"選んだ顔の標準項目（%u/18）はすでに同じ値です。"),
                                              EceFieldCount(&v.choice.face)];
        return T(@"This Nose Height already matches.", @"鼻の高さはすでに同じ値です。");
    }
    if (v.status==SKYRIM_ECE_REFUSED || v.status==SKYRIM_ECE_DROPPED || v.status==SKYRIM_ECE_EXPIRED)
        return T(@"The preset was not applied. Reopen character creation and try again.", @"プリセットを反映できませんでした。キャラクター作成画面を開き直してください。");
    if (EceFaceAwaitingGame(&v))
        return T(@"Close Settings to apply. Return here to see the result.", @"設定を閉じると反映します。結果はこの画面で確認できます。");
    if (!v.menu_open)
        return T(@"Open character creation with a supported character, then return here.", @"対応するキャラクターの作成画面を開き、ここに戻ってください。");
    if (v.stock_face)
        return T(@"Choose a preset to apply its standard face settings.", @"プリセットを選ぶと、含まれる顔の標準項目を反映できます。");
    return T(@"Choose a preset to apply only its Nose Height.", @"プリセットを選ぶと、その鼻の高さだけを反映できます。");
}
#endif
static void PublishEditedEceSlot(NSString *pid, NSData *bytes, void (^completion)(int, unsigned)) {
    NSDictionary *profile = ProfileById(pid);
    if (!profile || ![pid isEqual:SelectedProfile()[@"id"]]) { completion(ESTALE,0); return; }
    int fd = OpenEceProfileDirectory(CanonicalSupportPath(ProfileDir(profile)));
    if (fd < 0) { completion(errno,0); return; }
    dispatch_async(ImportQueue(), ^{
        NSString *stage = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
        unsigned slot = 0;
        NSError *writeError = nil;
        int error;
        if ([bytes writeToFile:stage options:NSDataWritingWithoutOverwriting error:&writeError]) {
            error = skyrim_mod_publish_ece_copy(fd, stage.fileSystemRepresentation, &slot);
            unlink(stage.fileSystemRepresentation);
        } else {
            error = [writeError.domain isEqualToString:NSCocoaErrorDomain] &&
                writeError.code == NSFileWriteOutOfSpaceError ? ENOSPC : EIO;
        }
        close(fd);
        dispatch_async(dispatch_get_main_queue(), ^{ completion(error,slot); });
    });
}
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
static void EceConfirmChoice(UIViewController *presenter, NSString *pid, NSString *name, SkyrimEceChoice choice,
                             SkyrimEceView seen);
#endif
#if defined(SKYRIM_IOS_ECE_PRESET_EDIT) && (defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI))
static void CopyRaceMenuStock(SKListController *screen, NSDictionary *profile, NSDictionary *package,
                              NSString *file, NSData *data, const SkyrimRaceMenuPreset *preset) {
    if (screen.raceMenuCopyPending || screen.presentedViewController) return;
    NSString *pid = profile[@"id"];
    SkyrimEceView seen = skyrim_ece_request_snapshot();
    NSUUID *identity = [[NSUUID alloc] initWithUUIDString:pid];
    uuid_t uuid = {0};
    [identity getUUIDBytes:uuid];
    if (!identity || memcmp(uuid, seen.scope.profile, sizeof uuid) || ![pid isEqual:activeProfile] || ![pid isEqual:SelectedProfile()[@"id"]] || !EceTrialUsable(profile) ||
        !(pc_guest_mod_hooks_selected() & PC_GUEST_MOD_HOOK_ECE_NOSE_COMMIT) ||
        !seen.enabled || !seen.stock_face || !seen.menu_open || seen.quarantined || EceFaceAwaitingGame(&seen) ||
        !skyrim_racemenu_recipient_edid(seen.player_race)) {
        Notice(T(@"Open character creation in the ECE test profile with a base-game human, elf or orc.",
                 @"起動中のECE試験用プロファイルで、本編の人間・エルフ・オークのキャラクター作成画面を開いてください。"));
        return;
    }
    if (![RaceMenuWinningPreset(package, launchPackageIds, file, NULL) isEqual:data] ||
        ![RaceMenuDeployedPreset(profile, file) isEqual:data]) {
        Notice(T(@"Restart to load this preset in the ECE test profile.", @"再起動して、このプリセットをECE試験用プロファイルに読み込んでください。"));
        return;
    }
    char bytes[SKYRIM_ECE_NORD_SLOT_CAPACITY];
    size_t size;
    _Static_assert(SKYRIM_ECE_STOCK_FIELDS + 1 == SKYRIM_RACEMENU_MORPHS, "stock face orders");
    if (skyrim_ece_slot_from_stock(seen.player_race, seen.player_female, preset->morphs, SKYRIM_ECE_STOCK_FIELDS, bytes, sizeof bytes, &size)
            != SKYRIM_ECE_SLOT_OK) {
        Notice(T(@"This preset's 18 standard sliders cannot all be copied exactly.", @"このプリセットの標準スライダー18項目をすべて正確にコピーできません。"));
        return;
    }
    SkyrimEceChoice choice = {.kind = SKYRIM_ECE_IMPORTED};
    if (!EceDigest(bytes, size, choice.digest) ||
        skyrim_ece_slot_face_preview(bytes, size, &choice.face) != SKYRIM_ECE_SLOT_OK) {
        Notice(T(@"Could not create a new ECE slot in this profile.", @"このプロファイルに新しいECEスロットを作れませんでした。"));
        return;
    }
    screen.raceMenuCopyPending = YES;
    __weak SKListController *weak = screen;
    PublishEditedEceSlot(pid, [NSData dataWithBytes:bytes length:size], ^(int error, unsigned slot) {
        weak.raceMenuCopyPending = NO;
        if (error) {
            Notice(T(@"Could not create a new ECE slot in this profile.", @"このプロファイルに新しいECEスロットを作れませんでした。"));
            return;
        }
        SKListController *current = weak;
        if (current && current.navigationController.topViewController == current &&
            [pid isEqual:SelectedProfile()[@"id"]]) {
            SkyrimEceChoice saved = choice;
            saved.index = slot;
            NSString *label = [NSString stringWithFormat:@"%@ · #%u", file.lastPathComponent, slot];
            EceConfirmChoice(current, pid, label, saved, seen);
        }
    });
}
#endif
static void EceDetails(NSMutableDictionary *details, NSUInteger row, SKListController *screen, NSString *pid,
                       NSString *name, const EcePreviews *rows, unsigned i, BOOL bundled) {
    if (rows->face_status[i] != SKYRIM_ECE_SLOT_OK) return;
    NSData *expected = [NSData dataWithBytes:rows->digest[i] length:sizeof rows->digest[i]];
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    uint32_t stockSource = rows->stock_source[i];
#endif
    __weak SKListController *weak = screen;
    details[@(row)] = [^{
        SKListController *current = weak;
        if (!current || current.navigationController.topViewController != current || ![pid isEqual:SelectedProfile()[@"id"]]) return;
        NSString *view = LaunchedEceView(pid);
        NSString *profile = CanonicalSupportPath(ProfileDir(ProfileById(pid)));
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
            NSString *data = EceDataDirectory(view);
            int fd = OpenEceProfileDirectory(bundled ? data : profile);
            uint8_t *bytes = NULL, hash[32];
            size_t length = 0;
            int error = fd < 0 ? errno : (bundled ? skyrim_mod_read_ece_bundled(fd,i,&bytes,&length)
                                                  : skyrim_mod_read_ece_slot(fd,i+1,&bytes,&length));
            if (fd >= 0) close(fd);
            NSData *source = nil;
            SkyrimEceStockFace face = {0};
            if (!error && EceDigest(bytes,length,hash) && !memcmp(hash,expected.bytes,sizeof hash) &&
                skyrim_ece_slot_face_preview((const char *)bytes,length,&face)==SKYRIM_ECE_SLOT_OK)
                source = [NSData dataWithBytesNoCopy:bytes length:length freeWhenDone:YES];
            else free(bytes);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (current.navigationController.topViewController != current || ![pid isEqual:SelectedProfile()[@"id"]]) return;
                if (!source || (view && ![view isEqual:LaunchedEceView(pid)])) {
                    Notice(T(@"Could not check the presets in this profile.", @"このプロファイルのプリセットを確認できませんでした。"));
                    if (current.eceShown) current.eceShown(current);
                    return;
                }
                void (^applyDraft)(NSData *) = nil;
                void (^applyVertices)(NSData *) = nil;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
                __block __weak UIViewController *weakEditor = nil;
                SkyrimEceView seen = skyrim_ece_request_snapshot();
                if (stockSource && stockSource == skyrim_ece_preset_head(seen.player_race,seen.player_female) &&
                    seen.enabled && seen.menu_open && seen.stock_face && !seen.quarantined &&
                    [pid isEqual:activeProfile] && EceTrialProfile(ProfileById(pid))) {
                    applyDraft = ^(NSData *draft) {
                        UIViewController *presenter = weakEditor;
                        if (!presenter || presenter.navigationController.topViewController != presenter) return;
                        SkyrimEceChoice choice = {.kind = bundled ? SKYRIM_ECE_BUNDLED : SKYRIM_ECE_IMPORTED,
                                                  .index = bundled ? i : i + 1};
                        if (skyrim_ece_slot_face_preview(draft.bytes, draft.length, &choice.face) != SKYRIM_ECE_SLOT_OK ||
                            choice.face.present != face.present || choice.face.other_rows != face.other_rows) return;
                        memcpy(choice.digest, expected.bytes, sizeof choice.digest);
                        for (unsigned j = 0; j < SKYRIM_ECE_STOCK_FIELDS; ++j)
                            if ((face.present & (1u << j)) && memcmp(&choice.face.value[j], &face.value[j], sizeof(float)))
                                choice.draft_fields |= 1u << j;
                        EceConfirmChoice(presenter, pid, name, choice, seen);
                    };
                    if (seen.vertex_preview) {
                        applyVertices = ^(NSData *draft) {
                            UIViewController *presenter = weakEditor;
                            if (!presenter || presenter.navigationController.topViewController != presenter) return;
                            SkyrimEceView now = skyrim_ece_request_snapshot();
                            SkyrimEceChoice choice = {.kind = SKYRIM_ECE_VERTEX_DRAFT, .preview_vertices = true, .save_vertices = true};
                            if (![pid isEqual:activeProfile] || ![pid isEqual:SelectedProfile()[@"id"]] ||
                                now.scope.profile_generation != seen.scope.profile_generation ||
                                now.scope.menu_generation != seen.scope.menu_generation || EceFaceAwaitingGame(&now) ||
                                skyrim_ece_slot_face_preview(draft.bytes,draft.length,&choice.face) != SKYRIM_ECE_SLOT_OK ||
                                !EceDigest(draft.bytes,draft.length,choice.digest) ||
                                !skyrim_ece_request_apply_vertex_draft(&now,&choice,draft.bytes,draft.length)) {
                                Notice(T(@"The preset was not applied. Reopen character creation and try again.",
                                         @"プリセットを反映できませんでした。キャラクター作成画面を開き直してください。"));
                                return;
                            }
                            if (current.eceReturnToCharacterMenu) {
                                current.eceReturnToCharacterMenu();
                            } else {
                                [presenter.navigationController popViewControllerAnimated:YES];
                                Notice(T(@"Close Settings to apply. Return here to see the result.",
                                         @"設定を閉じると反映します。結果はこの画面で確認できます。"));
                            }
                        };
                    }
                }
#endif
                UIViewController *editor = skyrim_ece_editor_with_actions(name, source, face, data, ^(NSData *copy, void (^completion)(int,unsigned)) {
                    PublishEditedEceSlot(pid,copy,completion);
                }, applyDraft, applyVertices);
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
                weakEditor = editor;
#endif
                editor.view.semanticContentAttribute = current.tableView.semanticContentAttribute;
                [current.navigationController pushViewController:editor animated:YES];
            });
        });
    } copy];
}
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
static void EceConfirmChoice(UIViewController *screen, NSString *pid, NSString *name, SkyrimEceChoice choice,
                             SkyrimEceView seen) {
    if (!screen || screen.navigationController.topViewController!=screen || screen.presentedViewController ||
        ![pid isEqual:activeProfile] || ![pid isEqual:SelectedProfile()[@"id"]] || !EceTrialProfile(ProfileById(pid))) return;
    SkyrimEceView v=skyrim_ece_request_snapshot(), selected={0};
    uuid_t uuid; NSUUID *identity=[[NSUUID alloc] initWithUUIDString:pid];
    if (!identity) return;
    [identity getUUIDBytes:uuid];
    if (v.scope.profile_generation != seen.scope.profile_generation || v.scope.menu_generation != seen.scope.menu_generation ||
        !v.enabled || memcmp(uuid,v.scope.profile,16) || !v.menu_open || EceFaceAwaitingGame(&v) ||
        v.player_race != seen.player_race || v.player_female != seen.player_female ||
        v.stock_face != (choice.face.present != 0) || (choice.preview_vertices && !v.vertex_preview) ||
        !skyrim_ece_request_select(&v,SKYRIM_ECE_LIVE_MENU,&choice,&selected)) {
        if ([screen isKindOfClass:SKListController.class]) {
            SKListController *list = (SKListController *)screen;
            if (list.eceShown) list.eceShown(list);
        }
        skyrim_mobile_show_notice(EceStatusText(skyrim_ece_request_snapshot())); return;
    }
    NSString *question;
    NSString *apply;
    if (choice.save_vertices) {
        question = T(@"Apply these vertex edits to the player and record them in ECE? Close Settings and keep character creation open until the edit is recorded.", @"この頂点編集をプレイヤーに反映し、ECEに記録しますか？ 設定を閉じ、記録が終わるまでキャラクター作成画面を開いたままにしてください。");
        apply = T(@"Apply and record vertices", @"頂点を反映して記録");
    } else if (choice.preview_vertices) {
        question = T(@"Preview these vertex edits? Close Settings to see the result. Each preview replaces the previous one and may clear when the head is rebuilt. To keep it, choose Apply and record vertices.",
                     @"頂点の変更をプレビューしますか？ 設定を閉じると結果が見えます。次のプレビューで表示は置き換わり、頭部の再生成で消えることがあります。残すには「頂点を反映して記録」を選んでください。");
        apply = T(@"Preview vertices", @"頂点をプレビュー");
    } else if (v.player_race != 0x13746 || !v.player_female) {
        question = T(@"Apply this preset’s standard settings to your current character?", @"このプリセットの標準設定を現在のキャラクターに反映しますか？");
        apply = choice.face.present ? T(@"Apply face settings", @"顔の標準項目を反映") : T(@"Apply Nose Height", @"鼻の高さを反映");
    } else if (choice.face.present) {
        question = [NSString stringWithFormat:T(@"Apply this preset to the female Nord in the ECE test profile? It contains %u of the 18 standard face settings.",
                                                @"このプリセットの顔の標準項目（18項目中%u項目）を、ECE試験用プロファイルのノルド女性に反映しますか？"),
                                              EceFieldCount(&choice.face)];
        apply = T(@"Apply face settings", @"顔の標準項目を反映");
    } else {
        question = [NSString stringWithFormat:T(@"Apply Nose Height %.6f to this female Nord in the ECE test profile?",
                                                @"ECE試験用プロファイルのこのノルド女性に、鼻の高さ %.6f を反映しますか？"), (double)choice.nose_height];
        apply = T(@"Apply Nose Height", @"鼻の高さを反映");
    }
    UIAlertController *a=[UIAlertController alertControllerWithTitle:name
        message:question preferredStyle:UIAlertControllerStyleAlert];
    [a addAction:[UIAlertAction actionWithTitle:T(@"Cancel",@"キャンセル") style:UIAlertActionStyleCancel
        handler:^(__unused UIAlertAction *action){ skyrim_ece_request_cancel(selected.serial); }]];
    [a addAction:[UIAlertAction actionWithTitle:apply style:UIAlertActionStyleDefault
        handler:^(__unused UIAlertAction *action){
            if (![pid isEqual:activeProfile] || ![pid isEqual:SelectedProfile()[@"id"]] ||
                !skyrim_ece_request_confirm(&selected)) {
                skyrim_ece_request_cancel(selected.serial);
                skyrim_mobile_show_notice(EceStatusText(skyrim_ece_request_snapshot())); return;
            }
            if (![screen isKindOfClass:SKListController.class])
                [screen.navigationController popViewControllerAnimated:YES];
            skyrim_mobile_show_notice(T(@"Close Settings to apply. Return here to see the result.",
                                        @"設定を閉じると反映します。結果はこの画面で確認できます。"));
        }]];
    [screen presentViewController:a animated:YES completion:nil];
}
static void EceAction(NSMutableDictionary *actions,NSUInteger row, SKListController *screen,NSString *pid,
                      NSString *name,const EcePreviews *rows,unsigned i,bool bundled,BOOL stockFace) {
    SkyrimEceView seen = skyrim_ece_request_snapshot();
    if (!rows->stock_source[i] || rows->stock_source[i] != skyrim_ece_preset_head(seen.player_race,seen.player_female)) return;
    SkyrimEceChoice choice={.kind=bundled?SKYRIM_ECE_BUNDLED:SKYRIM_ECE_IMPORTED,.index=bundled?i:i+1,
        .nose_height=rows->value[i]};
    if (stockFace) {
        if (rows->face_status[i] != SKYRIM_ECE_SLOT_OK || !rows->face[i].present) return;
        choice.face = rows->face[i];
    } else if (rows->status[i] != SKYRIM_ECE_SLOT_OK) return;
    memcpy(choice.digest,rows->digest[i],sizeof choice.digest);
    __weak SKListController *weak=screen;
    actions[@(row)]=[^{ EceConfirmChoice(weak,pid,name,choice,seen); } copy];
}
static void EceVertexAction(NSMutableArray *lines, NSMutableDictionary *actions, SKListController *screen,
                            NSString *pid, NSString *name, const EcePreviews *rows, unsigned i,
                            BOOL bundled, SkyrimEceView seen) {
    if (!seen.enabled || !seen.menu_open || !seen.vertex_preview || seen.quarantined ||
        EceFaceAwaitingGame(&seen) || !rows->vertex_source[i] ||
        rows->stock_source[i] != skyrim_ece_preset_head(seen.player_race,seen.player_female)) return;
    SkyrimEceChoice choice = {.kind = bundled ? SKYRIM_ECE_BUNDLED : SKYRIM_ECE_IMPORTED,
        .index = bundled ? i : i + 1, .face = rows->face[i], .preview_vertices = true};
    memcpy(choice.digest, rows->digest[i], sizeof choice.digest);
    __weak SKListController *weak = screen;
    actions[@(lines.count)] = [^{ EceConfirmChoice(weak, pid, name, choice, seen); } copy];
    [lines addObject:[NSString stringWithFormat:T(@"Preview vertices in game · %@", @"ゲームで頂点をプレビュー · %@"), name]];
    SkyrimEceChoice persistent = choice;
    persistent.save_vertices = true;
    actions[@(lines.count)] = [^{ EceConfirmChoice(weak, pid, name, persistent, seen); } copy];
    [lines addObject:[NSString stringWithFormat:T(@"Apply and record vertices · %@", @"頂点を反映して記録 · %@"), name]];
}
static void EceCreateAlert(SKListController *screen,NSString *pid) {
    if (!screen || screen.navigationController.topViewController!=screen || screen.presentedViewController) return;
    NSDictionary *existing=ExistingEceTrial(pid);
    NSString *message=existing ? [NSString stringWithFormat:
        T(@"Use your existing profile “%@” after restart. You can choose a save to copy there.",
          @"再起動すると、作成済みの「%@」に切り替わります。そこで使うセーブを選んでコピーできます。"),ProfileName(existing)] :
        T(@"Copies the current MOD setup into a new profile named ECE. Saves are kept separate. Restart to switch.",
          @"現在のMOD構成を「ECE」という新しいプロファイルにコピーします。セーブは別管理です。再起動で切り替わります。");
    UIAlertController *a=[UIAlertController alertControllerWithTitle:T(@"Create ECE test profile",@"ECE試験用プロファイルを作成")
        message:message preferredStyle:UIAlertControllerStyleAlert];
    [a addAction:[UIAlertAction actionWithTitle:T(@"Cancel",@"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [a addAction:[UIAlertAction actionWithTitle:existing ? T(@"OK",@"OK") : T(@"Create",@"作成") style:UIAlertActionStyleDefault handler:^(__unused UIAlertAction *action) {
        skyrim_mobile_show_notice(CreateEceTrial(pid)?
            T(@"Saved for the next launch.",@"次回起動から反映するよう保存しました。"):
            T(@"Could not save the setting.",@"設定を保存できませんでした。"));
    }]];
    [screen presentViewController:a animated:YES completion:nil];
}
#endif
@implementation SKFeatures
- (void)viewDidLoad {
    [super viewDidLoad]; self.title = T(@"MOD features", @"MODの機能");
    self.tableView.semanticContentAttribute = SKCurrentUILanguage() == SKUIArabic ?
        UISemanticContentAttributeForceRightToLeft : UISemanticContentAttributeForceLeftToRight;
    [self reload];
}
- (void)reload {
    EnsureState();
    NSMutableArray<NSString *> *labels = [NSMutableArray array];
    BOOL firstIsOriginal;
    NSDictionary *profile = SelectedProfile();
    self.shownProfileID = profile[@"id"];
    NSArray<NSString *> *roots = DataRootsFor(EnabledPackageIds(profile), labels, &firstIsOriginal);
    SkyrimFeatureScan scan = FeatureScanRoots(roots, firstIsOriginal);
    self.scan = scan;
    self.nioverrideDetails = nil;
    SkyrimFeatureState nioverride = scan.features[SKYRIM_FEATURE_NIOVERRIDE];
    if (nioverride.winner >= 0 && (NSUInteger)nioverride.winner < roots.count) {
        NSUInteger winner = (NSUInteger)nioverride.winner;
        NSMutableString *details = [NSMutableString string];
        if (nioverride.providers > 1)
            [details appendFormat:T(@" Duplicate copies in %u sources.", @" %uか所に重複しています。"),
                                  nioverride.providers];
        [details appendFormat:scan.unreadable_roots
             ? T(@" Highest priority among checked sources: %@.", @" 確認できた中で最優先の提供元：%@。")
             : T(@" Selected source: %@.", @" 選ばれる提供元：%@。"), labels[winner]];
        uint16_t version[4];
        if (skyrim_nioverride_file_version(roots[winner].fileSystemRepresentation, version))
            [details appendFormat:T(@" DLL file version %u.%u.%u.%u.", @" DLLのファイルバージョン %u.%u.%u.%u。"),
                                  (unsigned)version[0], (unsigned)version[1], (unsigned)version[2], (unsigned)version[3]];
        else
            [details appendString:T(@" DLL file version unavailable.", @" DLLのファイルバージョンは不明です。")];
        self.nioverrideDetails = details;
    }
    NSMutableArray *found = [NSMutableArray array];
    for (unsigned f = 0; f < SKYRIM_FEATURE_COUNT; ++f) if (self.scan.features[f].providers) [found addObject:@(f)];
#if defined(SKYRIM_IOS_MOD_HOOKS) && defined(SKYRIM_IOS_CLASSIC_PAPYRUSUTIL)
    if (!self.scan.features[SKYRIM_FEATURE_PAPYRUSUTIL].providers &&
        (FeatureSelected(profile, SKYRIM_FEATURE_PAPYRUSUTIL) ||
         (settingsRequested && [self.shownProfileID isEqual:activeProfile])))
        [found addObject:@(SKYRIM_FEATURE_PAPYRUSUTIL)];
    if (!self.scan.features[SKYRIM_FEATURE_HDT_HIGHHEELS].providers &&
        ([profile[@"highHeelPlayerTrial"] isEqual:@YES] ||
         ([self.shownProfileID isEqualToString:heelLaunchProfile] &&
          heelLaunchStatus != HeelLaunchOff && heelLaunchStatus != HeelLaunchUnknown)))
        [found addObject:@(SKYRIM_FEATURE_HDT_HIGHHEELS)];
#endif
    self.found = found;
    [self.tableView reloadData];
    // A profile or a loose preset package may have no ESP or DLL.
    if (![found containsObject:@(SKYRIM_FEATURE_ECE)]) {
        NSString *path = CanonicalSupportPath(ProfileDir(profile));
        NSString *pid = self.shownProfileID;
        NSString *view = LaunchedEceView(pid);
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            EcePreviews names = InspectEcePresets(path, NO, NO);
            BOOL numbered = names.slots && !names.error;
            if (!numbered) {
                names = InspectEcePresets(view, YES, NO);
                if (!names.slots || names.error) return;
            }
            dispatch_async(dispatch_get_main_queue(), ^{
                if (self.found != found || ![SelectedProfile()[@"id"] isEqual:pid] ||
                    (!numbered && ![view isEqual:LaunchedEceView(pid)])) return;
                self.found = [found arrayByAddingObject:@(SKYRIM_FEATURE_ECE)];
                [self.tableView reloadData];
            });
        });
    }
}
- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)s { (void)t; (void)s; return self.found.count ? (NSInteger)self.found.count : 1; }
- (NSString *)tableView:(UITableView *)t titleForFooterInSection:(NSInteger)s {
    (void)t; (void)s;
    if (!self.found.count) return T(@"Enable a supported MOD in this profile, then reopen MOD features.",
        @"このプロファイルで対応するMODを有効にしてから、もう一度「MODの機能」を開いてください。");
    if (self.found.count == 1 && self.found[0].unsignedIntValue == SKYRIM_FEATURE_ECE) return nil;
    return T(@"Detected by file name. File versions appear when available. Switches start off and apply at the next full restart. Enable the MOD's own plugin and files in this profile first.",
             @"ファイル名で検出し、確認できたファイルバージョンを表示します。スイッチは初期状態ではオフで、次回の完全な再起動から反映します。先にこのプロファイルでMODのプラグインとファイルを有効にしてください。");
}
- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)p {
    (void)t;
    UITableViewCell *c = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:nil];
    c.textLabel.font = [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
    c.detailTextLabel.font = [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
    c.textLabel.adjustsFontForContentSizeCategory = YES;
    c.detailTextLabel.adjustsFontForContentSizeCategory = YES;
    c.textLabel.numberOfLines = 0; c.detailTextLabel.numberOfLines = 0; c.selectionStyle = UITableViewCellSelectionStyleNone;
    if (!self.found.count) {
        c.textLabel.text = T(@"No supported MOD features found in this profile", @"このプロファイルに対応する機能のMODは見つかりません");
        return c;
    }
    unsigned f = self.found[p.row].unsignedIntValue;
    c.textLabel.text = FeatureName(f);
    if (f == SKYRIM_FEATURE_HDT_PHYSICS) {
        c.detailTextLabel.text=T(@"Inspect the default physics XML for this profile. HDT simulation is unavailable.",
                                 @"このプロファイルで優先される標準物理XMLを確認できます。HDT物理演算は未対応です。");
        c.selectionStyle=UITableViewCellSelectionStyleDefault;
        c.accessoryType=UITableViewCellAccessoryDisclosureIndicator;
        c.accessibilityIdentifier=@"mod-hdt-physics-xml";
        return c;
    }
    if (f == SKYRIM_FEATURE_ECE) {
        c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        c.accessibilityIdentifier = @"mod-ece-preview";
        c.selectionStyle = UITableViewCellSelectionStyleDefault;
        c.detailTextLabel.text = T(@"Open your saved slots and bundled presets. Available actions are shown for the selected profile.",
                                   @"保存したスロットや同梱プリセットを確認できます。選択中のプロファイルで使える操作は詳細画面に表示されます。");
        return c;
    }
#if defined(SKYRIM_IOS_MOD_HOOKS) && defined(SKYRIM_IOS_CLASSIC_PAPYRUSUTIL)
    if (f == SKYRIM_FEATURE_HDT_HIGHHEELS) {
        c.textLabel.text = T(@"HDT High Heels (player third-person trial)", @"HDT High Heels（プレイヤー三人称の試験）");
        NSString *current = HighHeelLaunchText(self.shownProfileID);
        if (HighHeelPlayerTrialGroups() & ~pc_guest_mod_hooks_compiled()) {
            c.detailTextLabel.text = current ?: T(@"The game build lacks the required High Heels hooks.",
                                                   @"ゲーム部分に必要なHigh Heelsフックがありません。");
            return c;
        }
        NSString *next = T(@"Switch applies on the next full restart.", @"スイッチは次回の完全再起動から反映されます。");
        if (!current)
            current = T(@"Requires the SkyUI trial, supported High Heels files, and the original High Heels settings. Applies to the player in third person after a full restart.",
                        @"SkyUI試験、対応するHigh Heelsのファイル、High Heelsの初期設定が必要です。アプリを完全に再起動すると、プレイヤーの三人称視点で反映されます。");
        c.detailTextLabel.text = [@[next, current] componentsJoinedByString:@"\n"];
        UISwitch *toggle = [UISwitch new];
        toggle.on = [SelectedProfile()[@"highHeelPlayerTrial"] isEqual:@YES];
        toggle.accessibilityLabel = c.textLabel.text;
        toggle.accessibilityIdentifier = @"mod-highheels-player-trial";
        [toggle addTarget:self action:@selector(highHeelTrialToggled:) forControlEvents:UIControlEventValueChanged];
        c.accessoryView = toggle;
        return c;
    }
#endif
    BOOL implemented = FeatureImplementedInApp(f);
    NSString *status = implemented ? T(@"Found by file name (version not checked).", @"ファイル名で検出しました（版は未確認）。")
                                   : T(@"Detected in this profile. No switch for running this DLL in the game.", @"このプロファイルで検出しました。このDLLを本編で起動するスイッチはありません。");
#if defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI)
    if (f==SKYRIM_FEATURE_RACEMENU && RaceMenuSliderAvailable())
        status=T(@"Open the package details to inspect compatible .jslot face presets. Only the listed face controls can be applied.", @"対応する.jslotの顔プリセットはパッケージ詳細で確認できます。反映できる項目はその画面に表示されます。");
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
    /* The opened guest must carry the hook groups the feature needs. */
    const uint32_t needed = skyrim_mod_hook_requirements(f);
    if (implemented && (needed & ~pc_guest_mod_hooks_compiled())) {
        status = T(@"Found. The game build in this app lacks the needed hooks; rebuild the guest with them.",
                   @"検出しました。このアプリのゲーム部分に必要なフックがありません。ゲストの再ビルドが必要です。");
        implemented = NO;
    }
#endif
    unsigned providers = self.scan.features[f].providers;
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    if (f == SKYRIM_FEATURE_PAPYRUSUTIL && implemented) {
        status = T(@"Requires a named profile and matching StorageUtil.dll and JsonUtil.pex in one enabled mod. SkyUI is optional.",
                   @"追加したプロファイルを使用し、対応するStorageUtil.dllとJsonUtil.pexを同じMODで有効にしてください。SkyUIは不要です。");
        implemented = ValidId(self.shownProfileID);
        if (implemented) status = [status stringByAppendingFormat:@"\n%@", T(
            @"JsonUtil.Save stores new settings per profile. A matching PapyrusUtil.pex adds GetVersion and numeric helpers.",
            @"JsonUtil.Saveで新しい設定をプロファイル別に保存します。対応するPapyrusUtil.pexがあればGetVersionと一部の数値関数も使えます。")];
        if (settingsRequested && [self.shownProfileID isEqual:activeProfile]) {
            NSString *current = papyrusLaunch.settings_ready ? T(@"Settings functions prepared at startup.", @"起動時に設定用の関数を準備しました。")
                : PapyrusCallStatusText(papyrusLaunch.common);
            status = [status stringByAppendingFormat:@"\n%@", current];
            if (papyrusLaunch.settings_ready) {
                NSString *storage;
                if (skyrim_save_app_globals_prepared()) {
                    storage = T(@"StorageUtil is ready for per-save numbers, text and lists of these values. Targets are global (None) or the player.",
                                @"StorageUtilでセーブごとに数値・文字列とそのリストを扱う準備ができました。対象は全体（None）とプレイヤーです。");
                    const SkyrimStorageActivity totals = skyrim_papyrusutil_storage_activity();
                    if (totals.stopped) {
                        status = T(@"PapyrusUtil stopped after an error. New StorageUtil data cannot be saved this session. Keep your earlier saves and restart the app.",
                                   @"エラーのためPapyrusUtilを停止しました。今回はStorageUtilの追加データを保存できません。以前のセーブを上書きせず、アプリを再起動してください。");
                        storage = nil;
                    }
                    NSString *activity = [NSString stringWithFormat:T(
                        @"StorageUtil calls since launch · Global %llu · Player %llu · Lists included %llu · Unverified targets refused %llu",
                        @"起動後のStorageUtil呼び出し · 全体 %llu回 · プレイヤー %llu回 · うちリスト %llu回 · 対象を確認できず中止 %llu回"),
                        totals.global, totals.player, totals.lists, totals.unverified];
                    storage = storage ? [storage stringByAppendingFormat:@"\n%@", activity] : activity;
                } else {
                    storage = PapyrusCallStatusText(papyrusLaunch.storage == PAPYRUS_UNEXPLAINED
                                                   ? PAPYRUS_STORAGE_SAVE : papyrusLaunch.storage);
                }
                status = [status stringByAppendingFormat:@"\n%@", storage];
            }
        }
    } else
#endif
    if (f == SKYRIM_FEATURE_NIOVERRIDE && self.nioverrideDetails)
        status = [status stringByAppendingString:self.nioverrideDetails];
    else if (providers > 1)
        status = [status stringByAppendingFormat:T(@" %u packages provide it; the later one in the list is used.", @" %u個のパッケージが含みます。一覧で後のものが使われます。"), providers];
    c.detailTextLabel.text = status;
    if (implemented) {
        UISwitch *toggle = [UISwitch new]; toggle.on = FeatureSelected(SelectedProfile(), f); toggle.tag = f;
        toggle.accessibilityLabel = FeatureName(f);
        toggle.accessibilityIdentifier = [@"mod-feature-" stringByAppendingString:@(skyrim_feature_key(f))];
        [toggle addTarget:self action:@selector(toggled:) forControlEvents:UIControlEventValueChanged];
        c.accessoryView = toggle;
    }
    return c;
}
#if defined(SKYRIM_IOS_MOD_HOOKS) && defined(SKYRIM_IOS_CLASSIC_PAPYRUSUTIL)
- (void)highHeelTrialToggled:(UISwitch *)toggle {
    if (![self.shownProfileID isEqualToString:SelectedProfile()[@"id"]]) {
        [self reload];
        return;
    }
    if (!SaveProfileToggle(toggle, @"highHeelPlayerTrial")) {
        skyrim_mobile_show_notice(T(@"Could not save the setting.", @"設定を保存できませんでした。"));
        return;
    }
    skyrim_mobile_show_notice(T(@"Saved for the next launch.", @"次回起動から反映するよう保存しました。"));
}
#endif
- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)p {
    [t deselectRowAtIndexPath:p animated:YES];
    if ((NSUInteger)p.row >= self.found.count) return;
    NSString *pid = self.shownProfileID;
    if (![SelectedProfile()[@"id"] isEqual:pid]) { [self reload]; return; }
    unsigned feature=self.found[p.row].unsignedIntValue;
    if (feature==SKYRIM_FEATURE_HDT_PHYSICS) [self inspectHdtXml:pid];
    else if (feature==SKYRIM_FEATURE_ECE)
        [self.navigationController pushViewController:[SKFeatures presetsForProfile:pid] animated:YES];
}
- (void)inspectHdtXml:(NSString *)pid {
    NSMutableArray<NSString *> *labels=[NSMutableArray array];
    BOOL firstIsOriginal=NO;
    NSArray<NSString *> *roots=DataRootsFor(EnabledPackageIds(SelectedProfile()),labels,&firstIsOriginal);
    SKListController *result=[[SKListController alloc] initWithStyle:UITableViewStyleInsetGrouped];
    result.title=@"HDT Physics Extensions";
    result.footer=@"SKSE/Plugins/hdtPhysicsExtensionsDefaultBBP.xml";
    result.lines=@[T(@"Reading configuration…", @"設定ファイルを読み込み中…")];
    [self.navigationController pushViewController:result animated:YES];
    __weak SKListController *weak=result;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY,0), ^{
        const char **paths=calloc(roots.count+1,sizeof *paths);
        size_t provider=SIZE_MAX, size=0;
        unsigned char *bytes=NULL;
        int found=-1;
        if (paths) {
            for (NSUInteger i=0;i<roots.count;++i) paths[i]=roots[i].fileSystemRepresentation;
            found=skyrim_hdt_default_xml_read(paths,roots.count,&provider,&bytes,&size);
        }
        SkyrimHdtSystem system={0};
        SkyrimHdtMassCenters centers={0};
        SkyrimHdtXmlStatus status=found==1 ? skyrim_hdt_xml_mass_centers(bytes,size,&system,&centers) : HDT_XML_INVALID;
        free(bytes);
        NSMutableArray<NSString *> *details=[NSMutableArray array];
        SkyrimHdtSkeleton skeletons[2];
        if (system.bindings_known)
            skyrim_hdt_inspect_skeletons(&system,paths,roots.count,firstIsOriginal,&centers,skeletons);
        skyrim_hdt_log_inspection(found,status,&system,skeletons);
        if (system.bindings_known) {
            for (unsigned sex=0;sex<2;++sex) {
                SkyrimHdtSkeleton *record=&skeletons[sex];
                NSString *title=sex ? T(@"Female skeleton", @"女性の骨格") : T(@"Male skeleton", @"男性の骨格");
                NSString *source=nil;
                if (record->source==HDT_SOURCE_VANILLA_BSA)
                    source=T(@"Skyrim - Meshes.bsa (original reference)", @"Skyrim - Meshes.bsa（原版との比較）");
                else if (record->source==HDT_SOURCE_LOOSE && record->provider<labels.count)
                    source=labels[record->provider];
                [details addObject:source ? [NSString stringWithFormat:@"%@ · %@",title,source] : title];
                if (!record->inspected) {
                    [details addObject:T(@"Default skeleton could not be verified.", @"標準の骨格ファイルを確認できませんでした。")];
                } else [details addObject:[NSString stringWithFormat:
                    T(@"Unique bone matches: %u/%u · Matched constraint pairs: %u/%u", @"骨が一意に一致：%u/%u · 両端が一致した拘束：%u/%u"),
                    record->matched_bodies,system.bodies,record->matched_pairs,system.constraints]];
                [details addObject:record->starts_known
                    ? T(@"Initial body placement calculated from the skeleton file.", @"骨格ファイルから剛体の初期配置を計算できました。")
                    : T(@"Initial body placement could not be verified from these files.", @"今回のファイルからは剛体の初期配置を確認できませんでした。")];
                if (!record->inspected) continue;
                NSMutableArray *missing=[NSMutableArray array], *ambiguous=[NSMutableArray array];
                for (unsigned i=0;i<system.bodies;++i) {
                    if (!record->hits[i]) [missing addObject:@(system.names[i])];
                    else if (record->hits[i]>1) [ambiguous addObject:@(system.names[i])];
                }
                if (missing.count) [details addObject:[NSString stringWithFormat:T(@"Missing bones: %@", @"見つからない骨：%@"),[missing componentsJoinedByString:@", "]]];
                if (ambiguous.count) [details addObject:[NSString stringWithFormat:T(@"Duplicate bone names: %@", @"重複する骨名：%@"),[ambiguous componentsJoinedByString:@", "]]];
            }
            if (system.constraints) [details addObject:T(@"Constraint endpoints in the XML", @"XMLで拘束が結ぶ骨")];
            for (unsigned j=0;j<system.constraints;++j) {
                unsigned *e=system.endpoints[j];
                [details addObject:[NSString stringWithFormat:@"%@ ↔ %@",@(system.names[e[0]]),@(system.names[e[1]])]];
            }
            [details addObject:T(@"This compares loose skeletons or the original archive. In-game skeleton selection and physics still need verification.", @"個別に配置した骨格、または原版アーカイブとの比較です。ゲーム内で選択される骨格と物理動作は別途確認が必要です。")];
        } else if (status==HDT_XML_SYSTEM) {
            [details addObject:T(@"The bone names or constraint endpoints could not be verified.", @"骨名または拘束の接続先を確認できませんでした。")];
        }
        const unsigned bodyCount=system.bodies, constraintCount=system.constraints;
        free(paths);
        dispatch_async(dispatch_get_main_queue(), ^{
            SKListController *list=weak;
            if (!list || ![list.navigationController.viewControllers containsObject:list] || ![SelectedProfile()[@"id"] isEqual:pid]) return;
            NSMutableArray *lines=[NSMutableArray array];
            if (provider<labels.count) [lines addObject:[NSString stringWithFormat:
                T(@"Configuration source: %@", @"設定ファイルの提供元：%@"),labels[provider]]];
            NSString *summary;
            if (!found) summary=T(@"No default HDT physics XML was found in this profile.", @"このプロファイルにHDTの標準物理XMLがありません。");
            else if (found<0) summary=T(@"Could not read the selected XML. Check conflicting names and the 1 MiB limit.", @"XMLを読み取れません。ファイル名の競合と1 MiBの上限を確認してください。");
            else if (status==HDT_XML_SYSTEM) summary=[NSString stringWithFormat:T(@"Rigid bodies: %u · Constraints: %u", @"剛体：%u · 拘束：%u"),bodyCount,constraintCount];
            else if (status==HDT_XML_UNRECOGNIZED) summary=T(@"This XML format is outside the HDT PE 14.28 default-system check.", @"このXML形式はHDT PE 14.28の標準物理設定の検査対象外です。");
            else summary=T(@"The XML or its physics object references could not be verified.", @"XMLの構造または物理オブジェクトの参照を確認できません。");
            [lines addObject:summary];
            [lines addObjectsFromArray:details];
            list.lines=lines;
            [list.tableView reloadData];
        });
    });
}
+ (SKListController *)presetsForProfile:(NSString *)pid {
    SKListController *preview = [[SKListController alloc] initWithStyle:UITableViewStyleInsetGrouped];
    preview.title = @"Enhanced Character Edit";
    preview.lines = @[T(@"Reading presets…", @"プリセットを読み込み中…")];
    if (SKCurrentUILanguage() == SKUIArabic)
        preview.tableView.semanticContentAttribute = UISemanticContentAttributeForceRightToLeft;
    preview.eceShown = ^(SKListController *list) { [SKFeatures reloadEceList:list profile:pid]; };
    return preview;
}
+ (void)reloadEceList:(SKListController *)preview profile:(NSString *)pid {
    NSDictionary *profile = ProfileById(pid);
    NSString *path = CanonicalSupportPath(ProfileDir(profile));
    NSString *view = LaunchedEceView(pid);
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    NSString *trialSaves = [pid isEqual:activeProfile] && EceTrialProfile(profile) ? ProfileSavesDir(profile) : nil;
#endif
    NSUInteger generation = ++preview.eceLoadGeneration;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        EcePreviews result = InspectEcePresets(path, NO, YES);
        EcePreviews bundled = InspectEcePresets(view, YES, YES);
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
        BOOL hasTrialSave = NO;
        if (trialSaves) {
            for (NSString *name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:trialSaves error:NULL]) {
                if ([name.pathExtension.lowercaseString isEqual:@"ess"]) { hasTrialSave = YES; break; }
            }
        }
#endif
        dispatch_async(dispatch_get_main_queue(), ^{
            if (preview.navigationController.topViewController != preview || preview.eceLoadGeneration != generation) return;
            NSMutableArray<NSString *> *lines = [NSMutableArray array];
            NSMutableDictionary *details = [NSMutableDictionary dictionary];
            NSMutableDictionary *actions = [NSMutableDictionary dictionary];
            BOOL stockFace = NO;
            NSString *footer = T(@"Nose Height uses the standard range from −1 to +1. Viewing a preset leaves your character and saves unchanged.",
                                 @"鼻の高さを標準の範囲（−1〜+1）で表示します。キャラクターの外見やセーブは変更しません。");
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
            bool edit=false;
            SkyrimEceView vertexView = {0};
#endif
            if (![SelectedProfile()[@"id"] isEqual:pid] || !ProfileById(pid)) {
                [lines addObject:T(@"Could not check the presets in this profile.", @"このプロファイルのプリセットを確認できませんでした。")];
            } else {
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
                if (preview.eceReturnToCharacterMenu) {
                    actions[@(lines.count)] = preview.eceReturnToCharacterMenu;
                    [lines addObject:T(@"Hair, skin tone, and body weight", @"髪型・髪色・肌色・体重を編集")];
                }
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
                if ([pid isEqual:activeProfile] && (pc_guest_mod_hooks_selected() & PC_GUEST_MOD_HOOK_ECE_NOSE_OBSERVE)) {
                    [lines addObject:skyrim_ece_nose_app_observed()
                        ? T(@"A female Nord nose adjustment matched the ECE head and shape data during play.",
                            @"プレイ中、ノルド女性の鼻を調整した際に、頭部とECEの形状データの一致を確認しました。")
                        : T(@"No matching female Nord nose adjustment has been observed.",
                            @"ノルド女性の鼻を調整した際の形状データはまだ確認できていません。")];
                }
#endif
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
                if ([pid isEqual:activeProfile] && (pc_guest_mod_hooks_compiled() & PC_GUEST_MOD_HOOK_ECE_NOSE_COMMIT)) {
                    if (EceTrialProfile(ProfileById(pid))) {
                        SkyrimEceView current=skyrim_ece_request_snapshot();
                        edit=current.enabled && !current.quarantined && !ece_nose_edit_must_discard();
                        stockFace = edit && current.stock_face;
                        if (stockFace) vertexView = current;
                        [lines addObject:current.enabled ? EceStatusText(current) :
                            T(@"ECE editing is unavailable with the currently loaded MOD files.",
                              @"現在読み込まれているMODファイルではECEの編集を使用できません。")];
                        if (edit) {
                            __weak SKListController *weak=preview;
                            actions[@(lines.count)]=[^{
                                SKListController *screen=weak;
                                if (!screen || screen.navigationController.topViewController!=screen ||
                                    ![pid isEqual:SelectedProfile()[@"id"]]) return;
                                [screen.navigationController pushViewController:skyrim_ece_named_editor(skyrim_ece_request_snapshot()) animated:YES];
                            } copy];
                            [lines addObject:T(@"ECE face details", @"ECEの顔の微調整")];
#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
                            char headFile[SKYRIM_ECE_HEAD_NAME_CAP];
                            int exportStatus=skyrim_ece_head_export_result(&current,headFile);
                            NSUInteger exportRow=lines.count;
                            [lines addObject:T(@"Export current head as NIF", @"現在の頭部をNIFに書き出す")];
                            if(exportStatus==EINPROGRESS)
                                [lines addObject:T(@"Head export is waiting for the player model.", @"プレイヤーの頭部モデルの読み込みを待っています。")];
                            else {
                                if(exportStatus && exportStatus!=ENOENT)
                                    [lines addObject:T(@"This head could not be exported. Its model or material may be unsupported.", @"頭部を書き出せませんでした。モデルまたは材質が未対応の場合があります。")];
                                actions[@(exportRow)]=[^{
                                    if(![pid isEqual:SelectedProfile()[@"id"]] || ![pid isEqual:activeProfile])return;
                                    int err=skyrim_ece_head_export_request(&current);
                                    if(!err || err==EINPROGRESS)
                                        Notice(T(@"Return to the game briefly, then reopen this page to share the head.", @"いったんゲームに戻り、この画面を開き直すと頭部ファイルを共有できます。"));
                                    [SKFeatures reloadEceList:weak profile:pid];
                                } copy];
                            }
                            if(!exportStatus) {
                                actions[@(lines.count)]=[^{
                                    SKListController *screen=weak;
                                    char leaf[SKYRIM_ECE_HEAD_NAME_CAP];
                                    if(!screen || screen.navigationController.topViewController!=screen ||
                                       ![pid isEqual:SelectedProfile()[@"id"]] || ![pid isEqual:activeProfile] ||
                                       skyrim_ece_head_export_result(&current,leaf))return;
                                    NSString *folder=[path stringByAppendingPathComponent:@SKYRIM_ECE_HEAD_FOLDER];
                                    NSURL *url=[NSURL fileURLWithPath:[folder stringByAppendingPathComponent:[NSString stringWithUTF8String:leaf]]];
                                    UIActivityViewController *sheet=[[UIActivityViewController alloc] initWithActivityItems:@[url] applicationActivities:nil];
                                    sheet.popoverPresentationController.sourceView=screen.view;
                                    sheet.popoverPresentationController.sourceRect=CGRectMake(CGRectGetMidX(screen.view.bounds),CGRectGetMidY(screen.view.bounds),1,1);
                                    [screen presentViewController:sheet animated:YES completion:nil];
                                } copy];
                                [lines addObject:T(@"Share exported head", @"書き出した頭部を共有")];
                            }
#endif
                        }
                        if (edit && current.menu_open) {
                            footer = stockFace ? T(@"This trial applies up to 18 standard face settings to a female Nord, including the nose, eyes, cheeks and jaw.",
                                                   @"この試験ではノルド女性に、鼻・目・頬・顎など標準の顔設定を最大18項目反映できます。")
                                               : T(@"Only Nose Height changes. Other sliders, hair, and custom races stay as they are.",
                                                   @"変更するのは鼻の高さだけです。他のスライダー、髪、カスタム種族は変更しません。");
                            if (current.player_race != 0x13746 || !current.player_female)
                                footer = T(@"Choose a preset for the current character’s race to apply its standard face settings.",
                                           @"現在のキャラクターと同じ種族のプリセットを選ぶと、顔の標準項目を反映できます。");
                            if (preview.eceReturnToCharacterMenu) {
                                footer = [footer stringByAppendingFormat:@"\n%@", T(
                                    @"Adjust hair style, hair color, skin tone, and weight in the game's character creation menu.",
                                    @"髪型・髪色・肌色・体重は、ゲームのキャラクター作成画面で調整できます。")];
                            }
                        } else if (edit && hasTrialSave) {
                            footer = T(@"After loading your copied save, open the system menu (START) and tap Edit appearance. When the console shows only showracemenu, confirm to run it. You can also enter showracemenu manually with the keyboard.",
                                       @"コピーしたセーブをロードし、STARTでシステムメニューを開いて「外見を編集」をタップします。コンソールの入力が showracemenu だけなら実行します。キーボードから手動で入力することもできます。");
                        }
                    } else if (!IsBenchmarkProfile(pid) && view) {
                        __weak SKListController *weak=preview;
                        actions[@(lines.count)]=[^{ EceCreateAlert(weak,pid); } copy];
                        [lines addObject:T(@"Create ECE test profile",@"ECE試験用プロファイルを作成")];
                    }
                }
#endif
                if (result.error)
                    [lines addObject:T(@"Could not check the presets in this profile.", @"このプロファイルのプリセットを確認できませんでした。")];
                for (unsigned i = 0; !result.error && i < 40; ++i) {
                    if (!(result.slots & (UINT64_C(1) << i))) continue;
                    NSString *value = EceValueText(&result, i, stockFace);
                    EceDetails(details,lines.count,preview,pid,[NSString stringWithFormat:@"#%u",i+1],&result,i,NO);
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
                    if (edit && !stockFace) EceAction(actions,lines.count,preview,pid,[NSString stringWithFormat:@"#%u",i+1],&result,i,false,stockFace);
#endif
                    [lines addObject:[NSString stringWithFormat:T(@"Slot %u · %@", @"スロット%u · %@"), i + 1, value]];
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
                    EceVertexAction(lines, actions, preview, pid, [NSString stringWithFormat:@"#%u", i+1], &result, i, NO, vertexView);
#endif
                }
                if (bundled.error || (view && ![view isEqual:LaunchedEceView(pid)])) {
                    [lines addObject:T(@"Could not check the bundled ECE presets.", @"ECEの同梱プリセットを確認できませんでした。")];
                } else if (bundled.slots) {
                    [lines addObject:T(@"Bundled ECE presets · current launch", @"ECE同梱プリセット · 今回の起動で使用中のファイル")];
                    for (unsigned i = 0; i < SKYRIM_ECE_BUNDLED_COUNT; ++i) {
                        if (!(bundled.slots & (UINT64_C(1) << i))) continue;
                        NSString *name = @(skyrim_mod_ece_bundled_name(i));
                        if (SKCurrentUILanguage() == SKUIArabic)
                            name = [NSString stringWithFormat:@"\u2066%@\u2069", name];
                        EceDetails(details,lines.count,preview,pid,name,&bundled,i,YES);
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
                        if (edit && !stockFace) EceAction(actions,lines.count,preview,pid,name,&bundled,i,true,stockFace);
#endif
                        [lines addObject:[NSString stringWithFormat:@"%@ · %@", name, EceValueText(&bundled, i, stockFace)]];
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
                        EceVertexAction(lines, actions, preview, pid, name, &bundled, i, YES, vertexView);
#endif
                    }
                } else if (!result.error && !result.slots) {
                    [lines addObject:T(@"Enable ECE 1.59 in this profile and restart to see its bundled presets. You can also import a numbered .slot file (1–40).",
                        @"このプロファイルでECE 1.59を有効にして再起動すると、同梱プリセットを確認できます。番号付きの .slot ファイル（1〜40番）も追加できます。")];
                }
                if ([pid isEqual:activeProfile]) {
                    __weak SKListController *weakList = preview;
                    actions[@(lines.count)] = [^{
                        SKListController *list = weakList;
                        if (list.navigationController.topViewController != list || ![pid isEqual:SelectedProfile()[@"id"]]) return;
                        SKSaves *saves = [[SKSaves alloc] initWithStyle:UITableViewStyleInsetGrouped];
                        saves.chooseEceSave = YES;
                        [list.navigationController pushViewController:saves animated:YES];
                    } copy];
                    [lines addObject:T(@"Create preset from a save", @"セーブからプリセットを作成")];
                }
            }
            preview.eceDetails=details;
            preview.eceActions=actions;
            preview.footer = footer;
            preview.lines = lines;
            [preview.tableView reloadData];
        });
    });
}
- (void)toggled:(UISwitch *)toggle {
    NSMutableDictionary *profile = SelectedProfile();
    NSString *key = @(skyrim_feature_key((unsigned)toggle.tag) ?: "");
    NSDictionary *previous = [profile[@"features"] isKindOfClass:NSDictionary.class] ? profile[@"features"] : nil;
    NSMutableDictionary *next = [previous mutableCopy] ?: [NSMutableDictionary dictionary];
    if (toggle.on) next[key] = @YES; else [next removeObjectForKey:key];
    profile[@"features"] = next.count ? next : nil;
    if (!SaveState()) {
        profile[@"features"] = previous;
        toggle.on = !toggle.on;
        skyrim_mobile_show_notice(T(@"Could not save the setting.", @"設定を保存できませんでした。"));
        return;
    }
    skyrim_mobile_show_notice(T(@"Saved for the next launch.", @"次回起動から反映するよう保存しました。"));
}
@end
#endif

#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
BOOL skyrim_mod_ece_shortcut_available(void) {
    NSDictionary *profile = SelectedProfile();
    SkyrimEceView state = skyrim_ece_request_snapshot();
    return [profile[@"id"] isEqual:activeProfile] && EceTrialProfile(profile) &&
        state.enabled && !state.quarantined && !ece_nose_edit_must_discard();
}
UIViewController *skyrim_mod_ece_presets_controller(void (^returnToCharacterMenu)(void)) {
    if (!skyrim_mod_ece_shortcut_available()) return nil;
    SKListController *presets = [SKFeatures presetsForProfile:activeProfile];
    presets.eceReturnToCharacterMenu = returnToCharacterMenu;
    return presets;
}

UIViewController *skyrim_mod_ece_current_editor(void (^returnToCharacterMenu)(void)) {
    if (!skyrim_mod_ece_shortcut_available()) return nil;
    SkyrimEceView seen = skyrim_ece_request_snapshot();
    if (!seen.menu_open || !seen.stock_face) return nil;
    UIViewController *editor = skyrim_ece_named_editor_returning(seen,returnToCharacterMenu);
    [editor loadViewIfNeeded];
    __weak UIViewController *weak = editor;
    UIAction *open = [UIAction actionWithTitle:T(@"ECE preset", @"ECEプリセット") image:nil identifier:nil
        handler:^(__unused UIAction *action) {
            UIViewController *current = weak;
            if (!current || current.navigationController.topViewController != current) return;
            UIViewController *presets = skyrim_mod_ece_presets_controller(returnToCharacterMenu);
            if (presets) [current.navigationController pushViewController:presets animated:YES];
        }];
    UIBarButtonItem *presets = [[UIBarButtonItem alloc] initWithPrimaryAction:open menu:nil];
    presets.accessibilityIdentifier = @"ece-open-presets";
    UIBarButtonItem *refresh = editor.navigationItem.rightBarButtonItem;
    editor.navigationItem.rightBarButtonItems = refresh ? @[presets,refresh] : @[presets];
    return editor;
}
#endif

static NSURL *ModInboxURL(void) {
    NSURL *documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory
        inDomains:NSUserDomainMask].firstObject;
    NSURL *inbox = [documents URLByAppendingPathComponent:@"MOD Inbox" isDirectory:YES];
    if (!inbox || ![NSFileManager.defaultManager createDirectoryAtURL:inbox
        withIntermediateDirectories:YES attributes:nil error:NULL]) return nil;
    struct stat st;
    return !lstat(inbox.fileSystemRepresentation, &st) && S_ISDIR(st.st_mode) ? inbox : nil;
}

static BOOL ModInboxArchive(NSURL *url) {
    NSString *ext = url.pathExtension.lowercaseString;
    if (![@[@"zip", @"rar", @"7z"] containsObject:ext]) return NO;
    struct stat st;
    return !lstat(url.fileSystemRepresentation, &st) && S_ISREG(st.st_mode);
}

@interface SKModInbox : UITableViewController
@property(nonatomic, copy) NSArray<NSURL *> *archives;
@end

@implementation SKModInbox
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = @"MOD Inbox";
}
- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    NSURL *inbox = ModInboxURL();
    NSArray *entries = inbox ? [NSFileManager.defaultManager contentsOfDirectoryAtURL:inbox
        includingPropertiesForKeys:nil options:NSDirectoryEnumerationSkipsHiddenFiles error:NULL] : nil;
    NSMutableArray *archives = [NSMutableArray array];
    for (NSURL *url in entries) if (ModInboxArchive(url)) [archives addObject:url];
    [archives sortUsingComparator:^NSComparisonResult(NSURL *a, NSURL *b) {
        return [a.lastPathComponent localizedStandardCompare:b.lastPathComponent];
    }];
    self.archives = archives;
    [self.tableView reloadData];
}
- (NSInteger)tableView:(UITableView *)table numberOfRowsInSection:(NSInteger)section {
    (void)table; (void)section;
    return MAX((NSInteger)self.archives.count, 1);
}
- (UITableViewCell *)tableView:(UITableView *)table cellForRowAtIndexPath:(NSIndexPath *)path {
    (void)table;
    UITableViewCell *cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
    cell.textLabel.numberOfLines = 0;
    if (self.archives.count) {
        cell.textLabel.text = self.archives[path.row].lastPathComponent;
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
    } else {
        cell.textLabel.text = T(@"Copy a ZIP, RAR or 7z to Files → On My iPhone → SkyrimIOS → MOD Inbox, then reopen this list.",
                               @"「ファイル」→「このiPhone内」→「SkyrimIOS」→「MOD Inbox」にZIP・RAR・7zをコピーし、この一覧を開き直してください。");
        cell.selectionStyle = UITableViewCellSelectionStyleNone;
    }
    return cell;
}
- (void)tableView:(UITableView *)table didSelectRowAtIndexPath:(NSIndexPath *)path {
    [table deselectRowAtIndexPath:path animated:YES];
    if (!self.archives.count) return;
    NSURL *url = self.archives[path.row];
    [self.navigationController popViewControllerAnimated:YES];
    if (ModInboxArchive(url)) skyrim_mods_import_url(url, YES);
    else Notice(T(@"The selected archive is no longer in MOD Inbox.", @"選んだファイルがMOD Inboxから移動または削除されました。"));
}
@end

@interface SKModHub : UITableViewController <UIDocumentPickerDelegate>
- (void)setMeshEnabled:(BOOL)enabled packageID:(NSString *)pid profileID:(NSString *)targetProfileID;
@property(nonatomic, strong) NSMutableArray<NSMutableDictionary *> *rows;   /* selected choices and available packages */
@property(nonatomic, strong) NSDictionary<NSString *, NSDictionary *> *packages;
@property(nonatomic, strong) NSMutableDictionary<NSString *, NSString *> *summaries;
@property(nonatomic) BOOL pickingGenerated;
@property(nonatomic) BOOL showsOptimization;
@property(nonatomic) BOOL showsTrials;
@property(nonatomic, copy) NSIndexPath *initialFocus;
@property(nonatomic) BOOL openEceSetupOnAppearance;
@end
/* ---- mesh optimization (an app-generated package built from the player's own game files) ---------- */
/* The player's own BSA archives are read (never changed) and an optimized copy of the meshes is written as a MOD
 * package. It draws the same picture: only the order of triangles / vertices changes (and, in the "all" level,
 * white vertex colours and duplicate vertices go). Every file is checked by an independent verifier before it is
 * kept; a file that fails or does not improve is simply left out, so the game keeps using the original. */
static const unsigned kMeshOptVersion = 2;
static NSString *const kMeshStagingPrefix = @".staging-meshopt-";
static atomic_int meshPhase;                      /* 0 idle, 1 running, 2 paused, 3 failed */
static atomic_int meshCancel;
static atomic_ulong meshDone, meshTotal;
static NSString *meshFailure, *meshTargetProfileID; /* main thread */
static NSString *meshVerificationProfile;          /* main thread, while checking an installed package */

enum MeshArchiveStatus {
    MeshArchiveUnchecked,
    MeshArchiveMissing,
    MeshArchiveFound,
    MeshArchiveError,
};

static enum MeshArchiveStatus MeshResolvePath(NSString *parent, const char *name, BOOL directory, NSString **resolved) {
    if (!parent) return MeshArchiveError;
    char path[PATH_MAX];
    int found = skyrim_plugin_lookup_child_path(parent.fileSystemRepresentation, name, path, sizeof path);
    if (found == 0) return MeshArchiveMissing;
    if (found < 0) return MeshArchiveError;
    struct stat st;
    if (lstat(path, &st) || !(directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode))) return MeshArchiveError;
    *resolved = [NSString stringWithUTF8String:path];
    return *resolved ? MeshArchiveFound : MeshArchiveError;
}

static enum MeshArchiveStatus MeshFindArchive(NSString *data, const char *name,
                                              NSString **path, NSDictionary **attributes) {
    enum MeshArchiveStatus result = MeshResolvePath(data, name, NO, path);
    if (result != MeshArchiveFound) return result;
    NSDictionary *metadata = [NSFileManager.defaultManager attributesOfItemAtPath:*path error:NULL];
    if (![metadata[NSFileType] isEqual:NSFileTypeRegular] ||
        ![metadata[NSFileSize] isKindOfClass:NSNumber.class] ||
        ![metadata[NSFileModificationDate] isKindOfClass:NSDate.class] ||
        ![metadata[NSFileSystemFileNumber] isKindOfClass:NSNumber.class]) return MeshArchiveError;
    *attributes = metadata;
    return MeshArchiveFound;
}

/* Preserve the v2 identity exactly so unchanged packages and interrupted jobs
 * can be reused. An incomplete scan must never produce an identity. */
static NSString *MeshInputs(NSArray<NSString *> **archives, enum MeshArchiveStatus *dataStatus,
                            enum MeshArchiveStatus *baseStatus, enum MeshArchiveStatus *updateStatus) {
    NSString *data = nil, *base = nil, *update = nil;
    NSDictionary *baseAttributes = nil, *updateAttributes = nil;
    enum MeshArchiveStatus dataResult = MeshResolvePath(originalGameDirectory, "Data", YES, &data);
    enum MeshArchiveStatus baseResult = MeshArchiveUnchecked, updateResult = MeshArchiveUnchecked;
    if (dataResult == MeshArchiveFound) {
        baseResult = MeshFindArchive(data, "Skyrim - Meshes.bsa", &base, &baseAttributes);
        updateResult = MeshFindArchive(data, "Update.bsa", &update, &updateAttributes);
    }
    if (dataStatus) *dataStatus = dataResult;
    if (baseStatus) *baseStatus = baseResult;
    if (updateStatus) *updateStatus = updateResult;
    if (archives) *archives = nil;
    if (baseResult != MeshArchiveFound ||
        (updateResult != MeshArchiveFound && updateResult != MeshArchiveMissing)) return nil;
    NSArray<NSString *> *paths = update ? @[base, update] : @[base];
    NSArray<NSDictionary *> *metadata = update ? @[baseAttributes, updateAttributes] : @[baseAttributes];
    NSMutableString *s = [NSMutableString stringWithFormat:@"meshopt|v%u", kMeshOptVersion];
    for (NSUInteger i = 0; i < paths.count; ++i) {
        NSDictionary *at = metadata[i];
        [s appendFormat:@"|%@|%llu|%.6f|%@", paths[i].lastPathComponent.lowercaseString,
            (unsigned long long)at.fileSize, at.fileModificationDate.timeIntervalSince1970, at[NSFileSystemFileNumber]];
    }
    if (archives) *archives = paths;
    return HexDigest([s dataUsingEncoding:NSUTF8StringEncoding]);
}

enum MeshInputStatus {
    MeshInputsMatch = 0,
    MeshInputsUnavailable = 1,
    MeshFormatChanged = 2,
    MeshSourceChanged = 4,
};

static enum MeshInputStatus MeshCheckInputs(NSDictionary *package, NSString *inputs) {
    if (!inputs) return MeshInputsUnavailable;
    if (![package[@"meshoptVersion"] isEqual:@(kMeshOptVersion)]) return MeshFormatChanged;
    if ([inputs isEqual:package[@"meshoptInputs"]] || [inputs isEqual:package[@"meshoptVerifiedInputs"]])
        return MeshInputsMatch;
    return MeshSourceChanged;
}

/* Preserve the original v2 key. Only a completed comparison of the saved
 * outputs to the winning source meshes can authorize a second source key. */
static NSDictionary *MeshRecordVerifiedInputs(NSDictionary *snapshot, NSDictionary *current,
                                             NSString *startInputs, NSString *endInputs, int verified) {
    if (verified != 1 || ![snapshot isEqual:current] || ![startInputs isEqual:endInputs] ||
        MeshCheckInputs(current, endInputs) != MeshSourceChanged) return nil;
    NSMutableDictionary *updated = [current mutableCopy];
    updated[@"meshoptVerifiedInputs"] = endInputs;
    return updated;
}

static enum MeshArchiveStatus MeshRecordedUpdate(NSDictionary *package) {
    if ([package[@"meshoptUpdate"] isEqual:@(MeshArchiveFound)]) return MeshArchiveFound;
    if ([package[@"meshoptUpdate"] isEqual:@(MeshArchiveMissing)]) return MeshArchiveMissing;
    return MeshArchiveUnchecked;
}

static void MeshReportSources(const char *stage, enum MeshArchiveStatus data,
                              enum MeshArchiveStatus base, enum MeshArchiveStatus update,
                              enum MeshArchiveStatus priorUpdate) {
    fprintf(stderr, "IOS_MESHOPT sources stage=%s data=%u base=%u update=%u saved_update=%u\n",
            stage, (unsigned)data, (unsigned)base, (unsigned)update, (unsigned)priorUpdate);
}

static unsigned MeshTargets(int level, BOOL merge) {
    unsigned t = SKYRIM_MESHOPT_PARTITIONS | SKYRIM_MESHOPT_SKINNED_SHAPES | SKYRIM_MESHOPT_PARTITION_VERTICES;
    if (level >= 2) t |= SKYRIM_MESHOPT_SHAPES | SKYRIM_MESHOPT_STATIC_VERTICES | SKYRIM_MESHOPT_WHITE_COLORS | SKYRIM_MESHOPT_WELD;
    if (level >= 2 && merge) t |= SKYRIM_MESHOPT_MERGE;
    return t;
}
static NSString *MeshStatePath(void) { return [Base() stringByAppendingPathComponent:@"meshopt-work.json"]; }
static NSDictionary *MeshState(void) {
    id s = MutableJSON([NSData dataWithContentsOfFile:MeshStatePath()]);
    return [s isKindOfClass:NSDictionary.class] ? s : nil;
}
static BOOL MeshSetState(NSDictionary *s) {
    NSString *path = MeshStatePath();
    if (s) return WriteJSON(s, path);
    return !unlink(path.fileSystemRepresentation) || errno == ENOENT;
}
static void MeshChanged(void) {
    dispatch_async(dispatch_get_main_queue(), ^{ [NSNotificationCenter.defaultCenter postNotificationName:@"SKMeshOptChanged" object:nil]; });
}
static NSString *MeshStagingPath(NSDictionary *record) {
    id raw = record[@"staging"];
    if (![raw isKindOfClass:NSString.class]) return nil;
    NSString *path = raw, *folder = path.lastPathComponent;
    if (![folder hasPrefix:kMeshStagingPrefix] || !ValidId([folder substringFromIndex:kMeshStagingPrefix.length]) ||
        ![path isEqual:[ModsDir() stringByAppendingPathComponent:folder]]) return nil;
    struct stat st;
    if (lstat(ModsDir().fileSystemRepresentation, &st) || !S_ISDIR(st.st_mode) ||
        lstat(path.fileSystemRepresentation, &st) || !S_ISDIR(st.st_mode) ||
        lstat([path stringByAppendingPathComponent:@"Data"].fileSystemRepresentation, &st) || !S_ISDIR(st.st_mode)) return nil;
    return path;
}

static BOOL MeshCanResume(NSDictionary *saved) {
    return atomic_load(&meshPhase) != 1 && MeshStagingPath(saved) &&
        ([saved[@"phase"] isEqual:@"paused"] || [saved[@"phase"] isEqual:@"running"]) &&
        ([saved[@"level"] isEqual:@1] || [saved[@"level"] isEqual:@2]) &&
        [saved[@"buildKey"] isKindOfClass:NSString.class] &&
        [saved[@"profile"] isKindOfClass:NSString.class] && ProfileById(saved[@"profile"]);
}

static NSDictionary *MeshPackageForProfile(NSDictionary *profile, BOOL enabledOnly) {
    for (NSDictionary *row in profile[@"packages"]) {
        if (enabledOnly && ![row[@"on"] boolValue]) continue;
        NSDictionary *p = LoadPackage(row[@"id"]);
        if (IsMeshPackage(p)) return p;
    }
    return nil;
}

static BOOL MeshMergeForProfile(NSDictionary *profile) {
    id saved = profile[@"meshoptMerge"];
    if ([saved isKindOfClass:NSNumber.class]) return [saved boolValue];
    NSDictionary *p = MeshPackageForProfile(profile, NO);
    if (p) return [p[@"meshoptMerge"] boolValue];
    return [profile[@"id"] isEqual:@"default"] &&
        [NSUserDefaults.standardUserDefaults boolForKey:@"meshopt-merge"];
}

/* Freeze the requested values with the running profile at startup. The
 * separate deployment record says whether the package could actually be used. */
void skyrim_mods_mesh_startup_settings(int *level, int *merge) {
    NSDictionary *p = launchWithoutMods ? nil : MeshPackageForProfile(RunningProfile(), YES);
    int value = [p[@"meshoptLevel"] intValue];
    *level = value >= 1 && value <= 2 ? value : 0;
    *merge = *level == 2 && [p[@"meshoptMerge"] boolValue];
}

static NSString *MeshStatusText(void) {
    NSDictionary *profile = SelectedProfile();
    NSString *profileID = profile[@"id"];
    if ([meshVerificationProfile isEqual:profileID])
        return [NSString stringWithFormat:@"%@ %lu / %lu", T(@"Checking existing meshes…", @"作成済みメッシュを確認中…"),
                atomic_load(&meshDone), atomic_load(&meshTotal)];
    int phase = atomic_load(&meshPhase);
    unsigned long done = atomic_load(&meshDone), total = atomic_load(&meshTotal);
    if ([meshTargetProfileID isEqual:profileID]) {
        if (phase == 1) return [NSString stringWithFormat:T(@"Building %lu / %lu", @"作成中 %lu / %lu"), done, total];
        if (phase == 3) return meshFailure ?: T(@"Failed", @"失敗しました");
    }
    NSDictionary *st = MeshState();
    if (MeshCanResume(st) && [st[@"profile"] isEqual:profileID]) {
        if ([st[@"phase"] isEqual:@"running"])
            return T(@"Build interrupted. Tap to resume.", @"作成が途中で止まりました。タップして再開できます。");
        return [NSString stringWithFormat:T(@"Paused %lu / %lu — tap to continue", @"一時停止 %lu / %lu — タップで続きから"),
            [st[@"done"] unsignedLongValue], [st[@"total"] unsignedLongValue]];
    }
    NSDictionary *pkg = MeshPackageForProfile(profile, YES);
    if (!pkg) return T(@"Off", @"オフ");
    enum MeshArchiveStatus dataStatus, baseStatus, updateStatus;
    NSString *inputs = MeshInputs(NULL, &dataStatus, &baseStatus, &updateStatus);
    enum MeshInputStatus status = MeshCheckInputs(pkg, inputs);
    BOOL sameProfile = [profileID isEqual:activeProfile];
    BOOL applied = sameProfile && [launchPackageIds containsObject:pkg[@"id"]];
    if (originalGameDirectory) {
        static NSString *lastSelection;
        NSString *selection = [NSString stringWithFormat:
            @"IOS_MESHOPT selection data=%u base=%u update=%u saved_update=%u check=%u same_profile=%d applied=%d",
            (unsigned)dataStatus, (unsigned)baseStatus, (unsigned)updateStatus, (unsigned)MeshRecordedUpdate(pkg),
            (unsigned)status, sameProfile, applied];
        if (![lastSelection isEqual:selection]) {
            lastSelection = selection;
            fprintf(stderr, "%s\n", selection.UTF8String);
        }
    }
    NSString *kind = [pkg[@"meshoptLevel"] intValue] >= 2 ? T(@"All", @"すべて") : T(@"Standard", @"標準");
    if (status == MeshInputsUnavailable)
        return T(@"Could not verify the original mesh archives.", @"元のメッシュ用アーカイブを確認できませんでした。");
    if (status == MeshSourceChanged)
        return T(@"Verify existing meshes", @"作成済みメッシュを確認");
    if (status != MeshInputsMatch)
        return [NSString stringWithFormat:T(@"%@ — rebuild needed", @"%@ — 作り直しが必要"), kind];
    NSString *built = [NSString stringWithFormat:T(@"%@ — built (%@ files)", @"%@ — 作成済み（%@ファイル）"), kind, pkg[@"files"] ?: @0];
    if (sameProfile && !applied)
        return [NSString stringWithFormat:T(@"%@ — not applied at launch", @"%@ — 今回の起動では未適用"), built];
    return built;
}

static int MeshProgress(void *ctx, size_t done, size_t total, const char *path) {
    (void)ctx; (void)path;
    atomic_store(&meshDone, done);
    atomic_store(&meshTotal, total);
    if (done % 50 == 0 || done == total) MeshChanged();
    return atomic_load(&meshCancel);
}
static dispatch_queue_t MeshQueue(void) {
    static dispatch_queue_t q;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ q = dispatch_queue_create("SkyrimIOS.mesh-optimize", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0)); });
    return q;
}
static void MeshFail(NSString *message) {
    dispatch_async(dispatch_get_main_queue(), ^{
        meshFailure = message;
        atomic_store(&meshPhase, 3);
        [UIApplication.sharedApplication setIdleTimerDisabled:NO];
        [NSNotificationCenter.defaultCenter postNotificationName:@"SKMeshOptChanged" object:nil];
        skyrim_mobile_show_notice(message);
    });
}
static NSSet<NSString *> *MeshProfilePackageIDs(NSDictionary *profile) {
    NSMutableSet<NSString *> *ids = [NSMutableSet set];
    for (NSDictionary *row in profile[@"packages"])
        if (IsMeshPackage(LoadPackage(row[@"id"]))) [ids addObject:row[@"id"]];
    return ids;
}

/* Save only the target profile before removing any unreferenced files.
 * Rebuilding preserves the existing on/off choice in that profile. */
static BOOL MeshCommitProfiles(NSSet<NSString *> *retired, NSString *newID, NSString *targetProfileID) {
    NSMutableDictionary *profile = ProfileById(targetProfileID);
    if (!profile) return NO;
    NSArray *previous = profile[@"packages"];
    NSMutableArray *kept = [NSMutableArray arrayWithCapacity:previous.count + 1];
    NSNumber *choice = nil;
    for (NSDictionary *row in previous) {
        if ([retired containsObject:row[@"id"]] || [row[@"id"] isEqual:newID]) {
            if (!choice || [row[@"on"] boolValue]) choice = @([row[@"on"] boolValue]);
        } else [kept addObject:row];
    }
    if (newID) [kept insertObject:[@{@"id":newID, @"on":choice ?: @YES} mutableCopy] atIndex:0];
    profile[@"packages"] = kept;
    if (SaveState()) return YES;
    profile[@"packages"] = previous;
    return NO;
}

static BOOL MeshRetirePackages(NSSet<NSString *> *ids) {
    NSMutableSet<NSString *> *unused = [ids mutableCopy];
    void (^protect)(NSDictionary *) = ^(NSDictionary *setup) {
        if (![setup isKindOfClass:NSDictionary.class] || ![setup[@"packages"] isKindOfClass:NSArray.class]) return;
        for (id row in setup[@"packages"])
            if ([row isKindOfClass:NSDictionary.class] && row[@"id"]) [unused removeObject:row[@"id"]];
    };
    for (NSDictionary *profile in Profiles()) {
        protect(profile);
        protect(profile[@"lastGood"]);
    }
    protect(launchSetup);
    BOOL removed = YES;
    for (NSString *pid in unused)
        if (skyrim_remove_tree(PackageDir(pid).fileSystemRepresentation)) removed = NO;
    InvalidatePackages();
    return removed;
}

static NSString *ReusableMeshPackage(NSString *inputs, int level, BOOL merge) {
    for (NSDictionary *p in InstalledPackages()) {
        if (!IsMeshPackage(p) || MeshCheckInputs(p, inputs) != MeshInputsMatch ||
            [p[@"meshoptLevel"] intValue] != level || [p[@"meshoptMerge"] boolValue] != merge) continue;
        NSString *data = [PackageDir(p[@"id"]) stringByAppendingPathComponent:@"Data"];
        struct stat st;
        if (!lstat(data.fileSystemRepresentation, &st) && S_ISDIR(st.st_mode)) return p[@"id"];
    }
    return nil;
}

static void MeshBuildCompleted(NSString *profileID, unsigned long long files) {
    MeshSetState(nil);
    atomic_store(&meshPhase, 0);
    [UIApplication.sharedApplication setIdleTimerDisabled:NO];
    [NSNotificationCenter.defaultCenter postNotificationName:@"SKModsChanged" object:nil];
    [NSNotificationCenter.defaultCenter postNotificationName:@"SKMeshOptChanged" object:nil];
    if (!MeshPackageForProfile(ProfileById(profileID), YES)) {
        skyrim_mobile_show_notice(T(@"The optimized meshes are ready. Enable them in this profile to use them.",
            @"最適化したメッシュができました。このプロファイルでオンにすると使えます。"));
        return;
    }
    skyrim_mobile_show_notice([NSString stringWithFormat:T(@"Optimized meshes are ready (%llu files). Fully close and reopen the app to use them.",
        @"最適化したメッシュができました（%llu ファイル）。アプリを完全終了して開き直すと使われます。"), files]);
}

static BOOL MeshHasWorkForAnotherProfile(NSDictionary *saved, NSString *profileID) {
    return (atomic_load(&meshPhase) == 1 && ![meshTargetProfileID isEqual:profileID]) ||
        (MeshCanResume(saved) && ![saved[@"profile"] isEqual:profileID]);
}

static BOOL MeshEstimateMatches(NSArray<NSString *> *archives, NSData *generation) {
    const char *paths[2];
    SkyrimFileGeneration stamps[2];
    if (!archives.count || archives.count > 2 || generation.length != archives.count * sizeof *stamps) return NO;
    [generation getBytes:stamps length:generation.length];
    for (NSUInteger i = 0; i < archives.count; ++i) paths[i] = archives[i].fileSystemRepresentation;
    return skyrim_meshpack_sources_match(paths, archives.count, stamps);
}

static uint64_t MeshRequiredSpace(uint64_t estimate, int level) {
    return (uint64_t)((level >= 2 ? 1.1 : 0.6) * (double)estimate) + (500ull << 20);
}

static NSString *MeshEstimateChanged(void) {
    return T(@"The mesh archives changed. Choose the build again.", @"メッシュのアーカイブが変更されました。作成方法を選び直してください。");
}

/* Called by the main-thread confirmation, with an immutable target profile. */
static void MeshStart(int level, BOOL merge, BOOL resume, NSString *targetProfileID, NSString *confirmedInputs,
                      NSData *estimatedGeneration, uint64_t estimate) {
    if (meshVerificationProfile || atomic_load(&meshPhase) == 1) return;
    NSDictionary *profile = ProfileById(targetProfileID);
    if (!profile) {
        skyrim_mobile_show_notice(T(@"The selected profile is unavailable.", @"選んだプロファイルを開けませんでした。"));
        return;
    }
    NSDictionary *old = MeshState();
    if (MeshHasWorkForAnotherProfile(old, targetProfileID)) {
        skyrim_mobile_show_notice(T(@"A mesh build belongs to another profile. Open that profile to manage it.",
            @"別のプロファイルにメッシュの作成作業があります。そのプロファイルで操作してください。"));
        return;
    }
    NSArray<NSString *> *archives;
    enum MeshArchiveStatus dataStatus, baseStatus, updateStatus;
    NSString *inputs = MeshInputs(&archives, &dataStatus, &baseStatus, &updateStatus);
    if (!inputs) {
        MeshReportSources("build", dataStatus, baseStatus, updateStatus, MeshArchiveUnchecked);
        BOOL missingBase = dataStatus == MeshArchiveMissing || baseStatus == MeshArchiveMissing;
        skyrim_mobile_show_notice(missingBase
            ? T(@"The game's mesh archive (Skyrim - Meshes.bsa) was not found.", @"ゲームのメッシュ用アーカイブ（Skyrim - Meshes.bsa）が見つかりません。")
            : T(@"The game's mesh archives could not be read.", @"ゲームのメッシュ用アーカイブを読めませんでした。"));
        return;
    }
    NSString *buildKey = [NSString stringWithFormat:@"%@|%d|%d", inputs, level, merge ? 1 : 0];
    NSString *reuse = resume ? nil : ReusableMeshPackage(inputs, level, merge);
    if (![inputs isEqual:confirmedInputs] ||
        (!resume && !reuse && (!estimate || !MeshEstimateMatches(archives, estimatedGeneration)))) {
        skyrim_mobile_show_notice(MeshEstimateChanged());
        return;
    }
    NSString *previousStaging = MeshStagingPath(old);
    if (resume && (!MeshCanResume(old) || ![old[@"buildKey"] isEqual:buildKey])) {
        skyrim_mobile_show_notice(T(@"This mesh build cannot resume. Choose Standard or All to rebuild.",
            @"このメッシュ作成は再開できません。「標準」か「すべて」を選んで作り直してください。"));
        return;
    }
    if (!resume && previousStaging && skyrim_remove_tree(previousStaging.fileSystemRepresentation)) {
        skyrim_mobile_show_notice(T(@"Could not clear the previous mesh build.", @"前回のメッシュの作業フォルダを削除できませんでした。"));
        return;
    }
    if (!resume) MeshSetState(nil);
    if (reuse) {
        NSSet<NSString *> *retired = MeshProfilePackageIDs(profile);
        if (!MeshCommitProfiles(retired, reuse, targetProfileID)) {
            skyrim_mobile_show_notice(T(@"Could not save the optimized meshes.", @"最適化したメッシュを保存できませんでした。"));
            return;
        }
        MeshRetirePackages(retired);
        MeshReportSources("reuse", dataStatus, baseStatus, updateStatus, MeshRecordedUpdate(LoadPackage(reuse)));
        MeshBuildCompleted(targetProfileID, [LoadPackage(reuse)[@"files"] unsignedLongLongValue]);
        return;
    }
    MeshReportSources("build", dataStatus, baseStatus, updateStatus, MeshArchiveUnchecked);

    meshFailure = nil;
    meshTargetProfileID = targetProfileID;
    atomic_store(&meshCancel, 0);
    atomic_store(&meshPhase, 1);
    atomic_store(&meshDone, 0);
    atomic_store(&meshTotal, 0);
    [UIApplication.sharedApplication setIdleTimerDisabled:YES];
    MeshChanged();
    dispatch_async(MeshQueue(), ^{
        NSString *dir = resume ? previousStaging : nil;
        if (dir) {
            uint64_t signature;
            if (skyrim_tree_signature(dir.fileSystemRepresentation, &signature)) {
                MeshFail(T(@"This mesh build cannot resume. Choose Standard or All to rebuild.",
                           @"このメッシュ作成は再開できません。「標準」か「すべて」を選んで作り直してください。"));
                return;
            }
        } else {
            if (!MeshEstimateMatches(archives, estimatedGeneration)) {
                MeshFail(MeshEstimateChanged());
                return;
            }
            uint64_t need = MeshRequiredSpace(estimate, level);
            NSNumber *capacity = AvailableVolumeCapacity();
            if (!capacity) {
                MeshFail(T(@"Could not check the free space for this MOD.", @"このMODの追加に必要な空き容量を確認できませんでした。"));
                return;
            }
            if (need > capacity.unsignedLongLongValue) {
                MeshFail([NSString stringWithFormat:T(@"Not enough free space: about %@ is needed.", @"空き容量が足りません。約%@必要です。"),
                          [NSByteCountFormatter stringFromByteCount:(long long)need countStyle:NSByteCountFormatterCountStyleFile]]);
                return;
            }
            dir = NewStagingWithPrefix(kMeshStagingPrefix);
            if (!dir) { MeshFail(T(@"Could not create the work folder.", @"作業用のフォルダを作れませんでした。")); return; }
        }
        NSString *out = [dir stringByAppendingPathComponent:@"Data"], *progress = [dir stringByAppendingPathComponent:@"progress.tsv"];
        NSDictionary *record = @{@"phase":@"running", @"buildKey":buildKey, @"staging":dir, @"level":@(level),
                                 @"merge":@(merge), @"profile":targetProfileID};
        if (!MeshSetState(record)) {
            if (!resume) skyrim_remove_tree(dir.fileSystemRepresentation);
            MeshFail(T(@"Could not save mesh settings.", @"メッシュの設定を保存できませんでした。"));
            return;
        }
        const char **paths = calloc(archives.count, sizeof *paths);
        if (!paths) { MeshFail(T(@"Not enough memory.", @"メモリが足りません。")); return; }
        for (NSUInteger i = 0; i < archives.count; ++i) paths[i] = archives[i].fileSystemRepresentation;
        SkyrimMeshPack job;
        memset(&job, 0, sizeof job);
        job.archives = paths; job.narchives = archives.count;
        job.out_dir = out.fileSystemRepresentation; job.state_path = progress.fileSystemRepresentation;
        job.nif_targets = MeshTargets(level, merge); job.bto_targets = SKYRIM_MESHOPT_SHAPES;
        job.threads = 2; job.progress = MeshProgress;
        SkyrimMeshPackResult result;
        NSTimeInterval started = NSDate.date.timeIntervalSince1970;
        int rc = skyrim_meshpack_run(&job, &result);
        free(paths);
        double seconds = NSDate.date.timeIntervalSince1970 - started;
        uint64_t free_mb = AvailableVolumeCapacity().unsignedLongLongValue >> 20;
        fprintf(stderr, "IOS_MESHOPT summary level=%d merge=%d files=%zu changed=%zu kept=%zu rejected=%zu unreadable=%zu skipped_bsa=%lu seconds=%.0f free_mb=%llu\n",
                level, merge ? 1 : 0, result.files, result.written, result.unchanged, result.rejected, result.unreadable,
                (unsigned long)(2 - archives.count), seconds, (unsigned long long)free_mb);
        if (rc) {
            MeshFail(rc == SKYRIM_MESHPACK_WRITE_FAILED
                ? T(@"Could not save the optimized meshes.", @"最適化したメッシュを保存できませんでした。")
                : T(@"The mesh archives could not be processed.", @"メッシュ用アーカイブを処理できませんでした。"));
            return;
        }
        if (result.cancelled) {
            dispatch_async(dispatch_get_main_queue(), ^{
                atomic_store(&meshPhase, 2);
                MeshSetState(@{@"phase":@"paused", @"buildKey":buildKey, @"staging":dir, @"level":@(level), @"merge":@(merge),
                               @"profile":targetProfileID, @"done":@(result.done), @"total":@(result.files)});
                [UIApplication.sharedApplication setIdleTimerDisabled:NO];
                [NSNotificationCenter.defaultCenter postNotificationName:@"SKMeshOptChanged" object:nil];
            });
            return;
        }
        unsigned long long files = 0, bytes = 0;
        NSDirectoryEnumerator *en = [NSFileManager.defaultManager enumeratorAtPath:out];
        for (NSString *rel in en) {
            if (![en.fileAttributes[NSFileType] isEqual:NSFileTypeRegular]) continue;
            NSString *ext = rel.pathExtension.lowercaseString;
            if ([ext isEqual:@"nif"] || [ext isEqual:@"bto"]) {
                ++files; bytes += en.fileAttributes.fileSize;
            } else {
                NSString *file = [out stringByAppendingPathComponent:rel];
                NSString *originalExt = rel.stringByDeletingPathExtension.pathExtension.lowercaseString;
                if (![ext isEqual:@"part"] || (![originalExt isEqual:@"nif"] && ![originalExt isEqual:@"bto"]) ||
                    unlink(file.fileSystemRepresentation)) {
                    MeshFail(T(@"Could not save the optimized meshes.", @"最適化したメッシュを保存できませんでした。"));
                    return;
                }
            }
        }
        if (!files) {
            MeshFail(T(@"Nothing could be improved.", @"改善できるファイルがありませんでした。"));
            return;
        }
        NSString *pid = NSUUID.UUID.UUIDString;
        NSDictionary *package = @{@"id":pid, @"name":T(@"Vanilla mesh optimization (generated)", @"バニラのメッシュの最適化（自動生成）"),
            @"archive":@"generated", @"sha256":@"", @"imported":@(NSDate.date.timeIntervalSince1970), @"generated":@"meshopt",
            @"meshoptInputs":inputs, @"meshoptLevel":@(level), @"meshoptMerge":@(merge), @"meshoptVersion":@(kMeshOptVersion),
            @"meshoptUpdate":@(updateStatus),
            @"files":@(files), @"bytes":@(bytes), @"dataPrefix":@"", @"plugins":@[],
            @"meshopt":@{@"rejected":@(result.rejected), @"unreadable":@(result.unreadable), @"unchanged":@(result.unchanged), @"seconds":@(seconds)}};
        dispatch_async(dispatch_get_main_queue(), ^{
            EnsureState();
            NSDictionary *profile = ProfileById(targetProfileID);
            enum MeshArchiveStatus nowData, nowBase, nowUpdate;
            NSString *currentInputs = MeshInputs(NULL, &nowData, &nowBase, &nowUpdate);
            if (!currentInputs) {
                MeshReportSources("publish", nowData, nowBase, nowUpdate, updateStatus);
                MeshFail(T(@"Could not verify the original mesh archives.", @"元のメッシュ用アーカイブを確認できませんでした。"));
                return;
            }
            if (!profile || ![currentInputs isEqual:inputs] ||
                (estimatedGeneration && !MeshEstimateMatches(archives, estimatedGeneration))) {
                MeshReportSources("publish", nowData, nowBase, nowUpdate, updateStatus);
                MeshFail(T(@"The mesh build is out of date. Rebuild it for this profile.",
                           @"メッシュの作成元が変わりました。このプロファイル用に作り直してください。"));
                return;
            }
            NSSet<NSString *> *retired = MeshProfilePackageIDs(profile);
            NSString *destination = PackageDir(pid);
            if (!WriteJSON(package, [dir stringByAppendingPathComponent:@"package.json"]) ||
                rename(dir.fileSystemRepresentation, destination.fileSystemRepresentation)) {
                MeshFail(T(@"Could not save the optimized meshes.", @"最適化したメッシュを保存できませんでした。"));
                return;
            }
            if (!MeshCommitProfiles(retired, pid, targetProfileID)) {
                (void)rename(destination.fileSystemRepresentation, dir.fileSystemRepresentation);
                MeshFail(T(@"Could not save the optimized meshes.", @"最適化したメッシュを保存できませんでした。"));
                return;
            }
            unlink([destination stringByAppendingPathComponent:@"progress.tsv"].fileSystemRepresentation);
            MeshRetirePackages(retired);
            MeshReportSources("publish", nowData, nowBase, nowUpdate, updateStatus);
            MeshBuildCompleted(targetProfileID, files);
        });
    });
}
/* Pause when the app leaves the foreground (iOS stops background work); it resumes from where it was. */
static void MeshObserveLifecycle(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        [NSNotificationCenter.defaultCenter addObserverForName:UIApplicationDidEnterBackgroundNotification object:nil queue:NSOperationQueue.mainQueue
            usingBlock:^(NSNotification *n) { (void)n; if (meshVerificationProfile || atomic_load(&meshPhase) == 1) atomic_store(&meshCancel, 1); }];
    });
}

static BOOL MeshCollectArchivePaths(NSString *path, NSMutableSet<NSString *> *taken) {
    struct stat st;
    SkyrimBsa *bsa = NULL;
    if (lstat(path.fileSystemRepresentation, &st) || !S_ISREG(st.st_mode) ||
        skyrim_bsa_open(path.fileSystemRepresentation, &bsa) != 0) return NO;
    BOOL readable = YES;
    for (size_t i = 0; i < skyrim_bsa_count(bsa); ++i) {
        const char *n = skyrim_bsa_name(bsa, i);
        size_t len = n ? strlen(n) : 0;
        if (len <= 4 || (strcmp(n + len - 4, ".nif") && strcmp(n + len - 4, ".bto"))) continue;
        NSString *entry = [NSString stringWithUTF8String:n];
        if (!entry) { readable = NO; break; }
        [taken addObject:entry];
    }
    skyrim_bsa_close(bsa);
    return readable;
}

static NSData *MeshExclusionLedger(NSArray<NSString *> *ids, NSUInteger *filtered) {
    NSMutableSet<NSString *> *taken = [NSMutableSet set];
    NSString *originalData = nil;
    if (MeshResolvePath(originalGameDirectory, "Data", YES, &originalData) != MeshArchiveFound) return nil;
    for (NSString *name in @[@"Dawnguard.bsa", @"HearthFires.bsa", @"Dragonborn.bsa"]) {
        char path[PATH_MAX];
        int found = skyrim_plugin_lookup_child_path(originalData.fileSystemRepresentation, name.UTF8String, path, sizeof path);
        if (found < 0 || (found == 1 && !MeshCollectArchivePaths([NSString stringWithUTF8String:path], taken))) return nil;
    }
    for (NSString *pid in ids) {
        NSString *data = [PackageDir(pid) stringByAppendingPathComponent:@"Data"];
        NSArray<NSString *> *names = [NSFileManager.defaultManager contentsOfDirectoryAtPath:data error:NULL];
        if (!names) return nil;
        for (NSString *name in names)
            if ([name.pathExtension.lowercaseString isEqualToString:@"bsa"] &&
                !MeshCollectArchivePaths([data stringByAppendingPathComponent:name], taken)) return nil;
    }
    NSString *text = [[taken.allObjects sortedArrayUsingSelector:@selector(compare:)] componentsJoinedByString:@"\n"];
    *filtered = taken.count;
    return [[text stringByAppendingString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding];
}

/* Generated meshes go first, but loose generated meshes must also yield to
 * assets in the other packages' archives. Skip generation for this launch
 * if there is no complete, committed exclusion ledger. */
static NSString *MeshPrepareLaunch(NSMutableArray<NSString *> *ids) {
    NSMutableArray<NSString *> *generated = [NSMutableArray array], *others = [NSMutableArray array];
    for (NSString *pid in ids) {
        if (IsMeshPackage(LoadPackage(pid))) [generated addObject:pid]; else [others addObject:pid];
    }
    if (!generated.count) return nil;
    NSString *notice = nil;
    enum MeshArchiveStatus dataStatus, baseStatus, updateStatus;
    NSString *inputs = MeshInputs(NULL, &dataStatus, &baseStatus, &updateStatus);
    NSMutableArray<NSString *> *usable = [NSMutableArray array];
    unsigned rejected = 0;
    for (NSString *pid in generated) {
        NSDictionary *package = LoadPackage(pid);
        enum MeshInputStatus status = MeshCheckInputs(package, inputs);
        MeshReportSources("launch", dataStatus, baseStatus, updateStatus, MeshRecordedUpdate(package));
        if (status == MeshInputsMatch) [usable addObject:pid];
        else rejected |= status;
    }
    const BOOL stale = (rejected & (MeshFormatChanged | MeshSourceChanged)) != 0;
    if (!usable.count) {
        if (rejected & MeshInputsUnavailable)
            notice = T(@"Could not verify the original mesh archives at launch. The optimized meshes were skipped.",
                       @"起動時に元のメッシュ用アーカイブを確認できなかったため、最適化したメッシュは今回使いませんでした。");
        else if (rejected & MeshFormatChanged)
            notice = T(@"The optimized meshes are out of date. Rebuild them in Settings > MOD.",
                       @"最適化したメッシュが古いため、今回は使いませんでした。設定のMODから作り直してください。");
        else if (rejected & MeshSourceChanged)
            notice = T(@"The archive details changed. Choose Verify existing meshes in Settings > MOD to check this copy.",
                       @"元アーカイブの情報が変わりました。設定 → MOD → メッシュの最適化で「作成済みメッシュを確認」を選んでください。");
    }
    NSUInteger filtered = 0;
    if (usable.count) {
        NSData *ledger = MeshExclusionLedger(others, &filtered);
        BOOL ready = ledger.length && ledger.length <= (16u << 20);
        for (NSString *pid in usable) {
            if (!ready) break;
            NSString *path = [PackageDir(pid) stringByAppendingPathComponent:@"exclude.txt"];
            if (![ledger isEqualToData:[NSData dataWithContentsOfFile:path]])
                ready = [ledger writeToFile:path options:NSDataWritingAtomic error:NULL];
        }
        if (!ready) {
            [usable removeAllObjects];
            notice = T(@"Could not verify the MOD archives or save the exclusion list. The optimized meshes were not used.",
                       @"MODのアーカイブの確認または除外リストの保存ができなかったため、最適化したメッシュは今回使いませんでした。");
        }
    }
    fprintf(stderr, "IOS_MESHOPT deploy package=1 active=%d stale=%d filtered=%lu\n",
            usable.count ? 1 : 0, stale ? 1 : 0, (unsigned long)filtered);
    if (rejected)
        fprintf(stderr, "IOS_MESHOPT input_check unavailable=%d format_changed=%d source_changed=%d\n",
                !!(rejected & MeshInputsUnavailable), !!(rejected & MeshFormatChanged), !!(rejected & MeshSourceChanged));
    [ids removeAllObjects];
    [ids addObjectsFromArray:usable];
    [ids addObjectsFromArray:others];
    return notice;
}

enum { HubProfile, HubMods, HubTools, HubCompatibility, HubAdd, HubTrialOptions, HubTrials, HubFileOptions,
       HubOptimize, HubMesh, HubSafety, HubShare, HubCount };
enum { HubSelectProfile, HubArchive, HubFolder };
enum { HubOrderRow, HubConflictRow, HubSavesRow };
enum { HubInbox, HubNexus, HubGenerated };
enum {
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    HubFeaturesRow,
#endif
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
    HubDllProbeRow,
#endif
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    HubEceSetupRow,
#endif
    HubCompatibilityCount
};
enum {
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    HubSkyUITrialRow,
#endif
#ifdef SKYRIM_IOS_SKYUI_DENSITY
    HubSkyUIDensityRow,
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
    HubInventoryFitRow,
#endif
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
    HubDllTrialRow,
#endif
    HubTrialCount
};

/* Search and accessibility address the same rows, including optional build features. */
static NSArray<NSString *> *HubIdentifiers(NSInteger section) {
    static NSDictionary<NSNumber *, NSArray<NSString *> *> *sections;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        sections = @{
            @(HubProfile): @[@"mod-hub-profile", @"mod-hub-import-archive", @"mod-hub-import-folder"],
            @(HubMods): @[@"mod-hub-packages"],
            @(HubTools): @[@"mod-hub-plugin-order", @"mod-hub-conflicts", @"mod-hub-saves"],
            @(HubCompatibility): @[
#ifdef SKYRIM_IOS_CLASSIC_SKSE
                @"mod-hub-features",
#endif
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
                @"mod-hub-dll",
#endif
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
                @"mod-ece-setup",
#endif
            ],
            @(HubAdd): @[@"mod-hub-inbox", @"mod-hub-nexus", @"mod-hub-generated"],
            @(HubTrialOptions): HubTrialCount ? @[@"mod-compatibility-trials"] : @[],
            @(HubTrials): @[
#ifdef SKYRIM_IOS_CLASSIC_SKSE
                @"mod-hub-skyui-trial",
#endif
#ifdef SKYRIM_IOS_SKYUI_DENSITY
                @"mod-hub-skyui-layout",
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
                @"mod-hub-menu-fit",
#endif
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
                @"mod-hub-le-dll-trial",
#endif
            ],
            @(HubFileOptions): @[@"mod-optimization-options"],
            @(HubOptimize): @[@"mod-hub-optimize-imports", @"mod-hub-texture-limit"],
            @(HubMesh): @[@"mod-mesh-optimize", @"mod-hub-mesh-merge"],
            @(HubSafety): @[@"mod-hub-safe-launch"],
            @(HubShare): @[@"mod-hub-export-list", @"mod-hub-import-list"]
        };
    });
    return sections[@(section)];
}
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
static BOOL PackageProvidesEce(NSDictionary *package) {
    for (NSString *plugin in package[@"plugins"])
        if ([plugin isKindOfClass:NSString.class] &&
            ([plugin caseInsensitiveCompare:@"EnhancedCharacterEdit.esp"]==NSOrderedSame ||
             [plugin caseInsensitiveCompare:@"CharacterMakingExtender.esp"]==NSOrderedSame)) return YES;
    return NO;
}
#endif
@implementation SKModHub
- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (self.initialFocus) {
        NSIndexPath *path = self.initialFocus;
        self.initialFocus = nil;
        [self.tableView scrollToRowAtIndexPath:path atScrollPosition:UITableViewScrollPositionMiddle animated:NO];
        if (UIAccessibilityIsVoiceOverRunning())
            UIAccessibilityPostNotification(UIAccessibilityLayoutChangedNotification, [self.tableView cellForRowAtIndexPath:path]);
    }
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    if (self.openEceSetupOnAppearance) {
        self.openEceSetupOnAppearance=NO;
        [self openEceSetup];
    }
#endif
}
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
- (BOOL)hasEceSetupSource {
    NSDictionary *source=ProfileById(activeProfile), *selected=SelectedProfile();
    if (!(pc_guest_mod_hooks_compiled() & PC_GUEST_MOD_HOOK_ECE_NOSE_COMMIT) ||
        !source || EceTrialProfile(source) || IsBenchmarkProfile(activeProfile) ||
        (![selected[@"id"] isEqual:activeProfile] && !EceTrialFrom(selected,activeProfile))) return NO;
    for (NSDictionary *row in source[@"packages"])
        if ([row[@"on"] boolValue] && PackageProvidesEce(self.packages[row[@"id"]])) return YES;
    return NO;
}
- (void)openEceSetup {
    if (self.presentedViewController) return;
    NSString *source=activeProfile;
    if (![self hasEceSetupSource]) {
        NSDictionary *profile=SelectedProfile();
        NSString *message;
        NSIndexPath *location=nil;
        if (!(pc_guest_mod_hooks_compiled() & PC_GUEST_MOD_HOOK_ECE_NOSE_COMMIT))
            message=T(@"This build cannot edit ECE characters. Install an ECE-enabled build.", @"このビルドではECEによる外見編集を使えません。ECE対応版に更新してください。");
        else if (![profile[@"id"] isEqual:source])
            message=T(@"Another profile is selected for the next launch. Restart to use it, or select the running profile to set up ECE there.",
                @"次回起動用に別のプロファイルが選ばれています。再起動して切り替えるか、使用中のプロファイルを選んでからECEを設定してください。");
        else if (IsBenchmarkProfile(source))
            message=T(@"Select your gameplay profile and restart to set up ECE.", @"プレイ用のプロファイルを選んで再起動してから、ECEを設定してください。");
        else if (!EceTrialProfile(profile)) {
            NSUInteger index=[self.rows indexOfObjectPassingTest:^BOOL(NSDictionary *row, __unused NSUInteger idx, __unused BOOL *stop) {
                return PackageProvidesEce(self.packages[row[@"id"]]);
            }];
            if (index!=NSNotFound) {
                location=[NSIndexPath indexPathForRow:index inSection:HubMods];
                message=[NSString stringWithFormat:T(@"Enable “%@” in the MOD list, then tap Set up Enhanced Character Edit again.",
                    @"MOD一覧で「%@」を有効にして、もう一度「Enhanced Character Editの初期設定」を開いてください。"),self.packages[self.rows[index][@"id"]][@"name"]];
            } else {
                location=[NSIndexPath indexPathForRow:HubArchive inSection:HubProfile];
                message=T(@"Import Enhanced Character Edit 1.59 for Skyrim LE, enable its package, then tap Set up Enhanced Character Edit again.",
                    @"Skyrim LE用のEnhanced Character Edit 1.59を取り込んで有効にし、もう一度「Enhanced Character Editの初期設定」を開いてください。");
            }
        } else if (skyrim_mod_ece_shortcut_available())
            message=T(@"Load your copied save and open the journal with START. Tap Edit appearance. The same button opens the editor during character creation.",
                @"コピーしたセーブをロードし、STARTでジャーナルを開いて「外見を編集」をタップしてください。キャラクター作成中も同じボタンで編集できます。");
        else if (skyrim_ece_request_snapshot().quarantined || ece_nose_edit_must_discard())
            message=EceStatusText(skyrim_ece_request_snapshot());
        else if (launchWithoutMods)
            message=T(@"Restart with MODs enabled to use ECE in this profile.", @"このプロファイルでECEを使うには、MODを有効にして再起動してください。");
        else if (launchPluginListFailed)
            message=T(@"The startup plugin list could not be verified.", @"起動時のプラグイン一覧を確認できませんでした。");
        else
            message=T(@"ECE could not start in this profile. Check that the LE 1.59 package and its plugins are enabled in MOD and Plugin order, then fully restart the app.",
                @"このプロファイルでECEを起動できませんでした。「MOD」と「プラグインの並び」でLE版1.59のパッケージとプラグインを有効にして、アプリを完全終了してから起動してください。");
        UIAlertController *info=[UIAlertController alertControllerWithTitle:T(@"Set up Enhanced Character Edit", @"Enhanced Character Editの初期設定")
            message:message preferredStyle:UIAlertControllerStyleAlert];
        [info addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:^(__unused UIAlertAction *action) {
            if (location && [self.tableView numberOfRowsInSection:location.section]>location.row)
                [self.tableView scrollToRowAtIndexPath:location atScrollPosition:UITableViewScrollPositionMiddle animated:YES];
        }]];
        [self presentViewController:info animated:YES completion:nil];
        return;
    }
    NSDictionary *existing=ExistingEceTrial(source);
    NSString *message=existing ? [NSString stringWithFormat:
        T(@"Use your existing profile “%@” after restart. You can choose a save to copy there.",
          @"再起動すると、作成済みの「%@」に切り替わります。そこで使うセーブを選んでコピーできます。"),ProfileName(existing)] :
        T(@"Copies the current MOD setup into a new profile named ECE. Saves are kept separate. Restart to switch.",
          @"現在のMOD構成を「ECE」という新しいプロファイルにコピーします。セーブは別管理です。再起動で切り替わります。");
    UIAlertController *alert=[UIAlertController alertControllerWithTitle:
        T(@"Set up Enhanced Character Edit", @"Enhanced Character Editの初期設定") message:message preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:T(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [alert addAction:[UIAlertAction actionWithTitle:T(@"Choose a save for ECE", @"ECEで使うセーブを選択")
        style:UIAlertActionStyleDefault handler:^(__unused UIAlertAction *action) {
        if (![source isEqual:activeProfile] || ![self hasEceSetupSource] || !CreateEceTrial(source)) {
            skyrim_mobile_show_notice(T(@"Could not save the setting.", @"設定を保存できませんでした。"));
            return;
        }
        SKSaves *saves=[[SKSaves alloc] initWithStyle:UITableViewStyleInsetGrouped];
        saves.eceCopyTargetID=SelectedProfile()[@"id"];
        [self.navigationController pushViewController:saves animated:YES];
    }]];
    [self presentViewController:alert animated:YES completion:nil];
}
#endif
- (void)viewDidLoad {
    [super viewDidLoad]; self.title = T(@"MOD", @"MOD");
    self.tableView.accessibilityIdentifier = @"mod-hub";
    (void)ModInboxURL();
    self.tableView.estimatedRowHeight = 60; self.tableView.rowHeight = UITableViewAutomaticDimension;
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(modsChanged:) name:@"SKModsChanged" object:nil];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(fileReportUpdated:) name:FileReportUpdated object:nil];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(importNoticeChanged:) name:ImportNoticeChanged object:nil];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(meshChanged) name:@"SKMeshOptChanged" object:nil];
}
- (void)dealloc { [NSNotificationCenter.defaultCenter removeObserver:self]; }
- (void)modsChanged:(NSNotification *)notification {
    (void)notification;
    [self reload];
}
- (void)fileReportUpdated:(NSNotification *)notification {
    NSString *pid = notification.object;
    NSDictionary *package = self.packages[pid];
    if (!package) return;
    self.summaries[pid] = PackageSummary(package, [launchPackageIds containsObject:pid]);
    for (NSIndexPath *path in self.tableView.indexPathsForVisibleRows) {
        if (path.section == HubMods && path.row < self.rows.count && [self.rows[path.row][@"id"] isEqual:pid]) {
            if (!self.tableView.hasUncommittedUpdates)
                [self.tableView reloadRowsAtIndexPaths:@[path] withRowAnimation:UITableViewRowAnimationNone];
            break;
        }
    }
}
- (void)importNoticeChanged:(NSNotification *)notification {
    (void)notification;
    if (self.tableView.window && !self.tableView.hasUncommittedUpdates)
        [self.tableView reloadRowsAtIndexPaths:@[[NSIndexPath indexPathForRow:HubArchive inSection:HubProfile]]
                             withRowAnimation:UITableViewRowAnimationNone];
}
- (void)reload {
    EnsureState();
    self.rows = [SelectedProfile()[@"packages"] mutableCopy];
    NSMutableDictionary *byId = [NSMutableDictionary dictionary];
    NSMutableDictionary *summaries = [NSMutableDictionary dictionary];
    NSSet *inGameFiles = [NSSet setWithArray:launchPackageIds ?: @[]];
    for (NSDictionary *p in InstalledPackages()) {
        byId[p[@"id"]] = p;
        summaries[p[@"id"]] = PackageSummary(p, [inGameFiles containsObject:p[@"id"]]);
    }
    self.packages = byId; self.summaries = summaries;
    /* Available packages are displayed off before the user chooses them. */
    NSDictionary *profile = SelectedProfile();
    for (NSString *pid in byId)
        if (!IsMeshPackage(byId[pid]) && !ProfileHasPackage(profile, pid))
            [self.rows addObject:[@{@"id":pid, @"on":@NO} mutableCopy]];
    [self.rows sortWithOptions:NSSortStable usingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) {
        BOOL first = IsMeshPackage(byId[a[@"id"]]), second = IsMeshPackage(byId[b[@"id"]]);
        return first == second ? NSOrderedSame : first ? NSOrderedAscending : NSOrderedDescending;
    }];
    [self updateReorderTitle];
    [self.tableView reloadData];
}
- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    SKRefreshUILanguage();
    self.tableView.semanticContentAttribute = SKCurrentUILanguage() == SKUIArabic ?
        UISemanticContentAttributeForceRightToLeft : UISemanticContentAttributeForceLeftToRight;
    [self reload];
}
- (void)toggleReorder {
    [self setEditing:!self.editing animated:YES];
    [self updateReorderTitle];
}
- (void)updateReorderTitle {
    NSUInteger movable = 0;
    for (NSDictionary *row in self.rows)
        if (!IsMeshPackage(self.packages[row[@"id"]]) && ++movable == 2) break;
    if (movable < 2) {
        if (self.editing) [self setEditing:NO animated:NO];
        self.navigationItem.rightBarButtonItem = nil;
        return;
    }
    if (!self.navigationItem.rightBarButtonItem)
        self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:nil style:UIBarButtonItemStylePlain target:self action:@selector(toggleReorder)];
    self.navigationItem.rightBarButtonItem.title = self.editing ? T(@"Done", @"完了") : T(@"Reorder", @"並べ替え");
}
- (void)changed:(NSString *)message { SaveState(); skyrim_mobile_show_notice(message ?: T(@"Saved. Save your game, then fully close and reopen the app.", @"保存しました。ゲーム内で保存し、アプリを完全終了して開き直すと反映します。")); }
- (NSInteger)numberOfSectionsInTableView:(UITableView *)t { (void)t; return HubCount; }
- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)s {
    (void)t;
    switch (s) {
    case HubMods: return MAX((NSInteger)self.rows.count, 1);
    case HubTrials: return self.showsTrials ? HubTrialCount : 0;
    case HubOptimize: case HubMesh: return self.showsOptimization ? 2 : 0;
    default: return (NSInteger)HubIdentifiers(s).count;
    }
}
- (NSString *)tableView:(UITableView *)t titleForHeaderInSection:(NSInteger)s {
    if (![self tableView:t numberOfRowsInSection:s]) return nil;
    switch (s) {
    case HubProfile: return T(@"Profile for next launch", @"次回起動のプロファイル");
    case HubMods: return T(@"Installed MODs", @"導入済みのMOD");
    case HubTools: return T(@"Load order & saves", @"読み込み順とセーブ");
    case HubCompatibility: return T(@"Features & diagnostics", @"MODの機能と診断");
    case HubAdd: return T(@"More import sources", @"ほかの取り込み方法");
    case HubTrialOptions: return T(@"Advanced", @"詳細設定");
    case HubFileOptions: return HubTrialCount ? nil : T(@"Advanced", @"詳細設定");
    case HubOptimize: return T(@"Automatic optimization", @"自動最適化");
    case HubMesh: return T(@"Mesh optimization (same picture)", @"メッシュの最適化（画質はそのまま）");
    case HubSafety: return T(@"Safety", @"安全");
    case HubShare: return T(@"Share", @"共有");
    default: return nil;
    }
}
- (NSString *)tableView:(UITableView *)t titleForFooterInSection:(NSInteger)s {
    (void)t;
    if (s == HubMods && self.rows.count)
        return T(@"Switches apply after a full restart. If two MODs supply the same file, the lower one takes priority.",
            @"スイッチの変更はアプリを完全終了して開き直すと反映されます。同じファイルがあるときは、一覧で下にあるMODが優先されます。");
    if (s == HubOptimize && self.showsOptimization)
        return T(@"New imports only. Reduces oversized textures, converts SE textures and archives, and rebuilds missing mipmaps.",
            @"これから追加するMODが対象です。大きなテクスチャを縮小し、SE用のテクスチャとアーカイブを変換し、不足するミップマップを作成します。");
    if (s == HubMesh && self.showsOptimization)
        return T(@"Keep the app open while it builds and checks a mesh copy. Allow about 1.3 GB for Standard or 2.6 GB for All.",
            @"メッシュのコピーを作成・検査する間は、アプリを開いたままにしてください。空き容量の目安は「標準」で1.3 GB、「すべて」で2.6 GBです。");
    if (s == HubSafety) return T(@"If a launch with MODs ends unexpectedly, the app asks what to do at the next launch.", @"MODありの起動が途中で終了した場合、次回起動時に対応を選べます。");
    if (s == HubShare) return T(@"The MOD list file contains names and checksums only, not MOD files or saves.", @"構成ファイルにはMODの名前と識別情報だけが入り、MOD本体やセーブは含まれません。");
    return nil;
}
- (CGFloat)tableView:(UITableView *)table heightForHeaderInSection:(NSInteger)section {
    return [self tableView:table numberOfRowsInSection:section] ? UITableViewAutomaticDimension : CGFLOAT_MIN;
}
- (CGFloat)tableView:(UITableView *)table heightForFooterInSection:(NSInteger)section {
    return [self tableView:table numberOfRowsInSection:section] ? UITableViewAutomaticDimension : CGFLOAT_MIN;
}
- (NSString *)profileSummary {
    NSString *next = EnabledModCount(SelectedProfile());
    if ([state[@"safeNext"] boolValue])
        next = [NSString stringWithFormat:T(@"%@ · Next launch skips MODs", @"%@ · 次回はMODなしで起動"), next];
    NSDictionary *running = ProfileById(activeProfile);
    if (!running) return next;
    NSString *current = launchWithoutMods ? [NSString stringWithFormat:T(@"Running now · %@ (MODs off)", @"現在使用中 · %@（MODなし）"), ProfileName(running)]
        : [NSString stringWithFormat:T(@"Running now · %@", @"現在使用中 · %@"), ProfileName(running)];
    return [NSString stringWithFormat:@"%@\n%@", next, current];
}
- (void)refreshProfileSummary {
    NSIndexPath *path = [NSIndexPath indexPathForRow:HubSelectProfile inSection:HubProfile];
    if (![self.tableView cellForRowAtIndexPath:path] || self.tableView.hasUncommittedUpdates) return;
    [self.tableView reloadRowsAtIndexPaths:@[path] withRowAnimation:UITableViewRowAnimationNone];
}
- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)p {
    UITableViewCell *c = [t dequeueReusableCellWithIdentifier:@"mod-hub-row"];
    if (!c) c = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"mod-hub-row"];
    NSArray<NSString *> *identifiers = HubIdentifiers(p.section);
    c.accessibilityIdentifier = p.row < (NSInteger)identifiers.count ? identifiers[p.row] : nil;
    c.accessibilityValue = nil;
    c.accessoryView = nil;
    c.accessoryType = UITableViewCellAccessoryNone;
    c.selectionStyle = UITableViewCellSelectionStyleDefault;
    UIListContentConfiguration *content = ModListContent();
    switch (p.section) {
    case HubProfile:
        c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        if (p.row == HubSelectProfile) {
            content.text = ProfileName(SelectedProfile());
            content.secondaryText = [self profileSummary];
            content.image = [UIImage systemImageNamed:@"person.crop.square"];
        } else if (p.row == HubArchive) {
            content.text = T(@"Add an archive or character preset", @"圧縮ファイル・キャラクタープリセットを追加");
            content.secondaryText = lastImportNotice ?: T(@"Skyrim 2011 / LE · ZIP, 7z, RAR, .jslot, .slot",
                @"Skyrim 2011年版／LE用 · ZIP、7z、RAR、.jslot、.slot");
            content.image = [UIImage systemImageNamed:@"doc.zipper"];
        } else {
            content.text = T(@"Add a folder", @"フォルダを選んで追加");
            content.image = [UIImage systemImageNamed:@"folder"];
        }
        break;
    case HubMods: {
        if (!self.rows.count) {
            content.text = T(@"No MODs yet", @"MODはまだありません");
            content.textProperties.color = UIColor.secondaryLabelColor;
            content.image = [UIImage systemImageNamed:@"shippingbox"];
            content.imageProperties.tintColor = UIColor.secondaryLabelColor;
            c.selectionStyle = UITableViewCellSelectionStyleNone;
            break;
        }
        NSDictionary *row = self.rows[p.row];
        content.text = self.packages[row[@"id"]][@"name"] ?: @"?";
        content.secondaryText = self.summaries[row[@"id"]];
        UISwitch *toggle = [UISwitch new];
        toggle.on = [row[@"on"] boolValue];
        toggle.tag = p.row;
        toggle.accessibilityLabel = content.text;
        toggle.accessibilityHint = T(@"Changes this MOD for the next launch.", @"次回起動用のMOD設定を切り替えます。");
        [toggle addTarget:self action:@selector(toggled:) forControlEvents:UIControlEventValueChanged];
        c.accessoryView = toggle;
        break;
    }
    case HubTools:
        content.text = @[T(@"Plugin order", @"プラグインの並び"), T(@"Conflicts", @"競合"), T(@"Save check", @"セーブの確認")][p.row];
        content.secondaryText = @[T(@"Choose ESP/ESM files for next launch and see this session’s startup list.", @"次回用のESP・ESMを選び、今回の起動時一覧も確認できます。"),
            T(@"See which MOD supplied each shared file at startup.", @"今回の起動で、重複するファイルがどのMODから読み込まれたかを確認します。"),
            T(@"Compare a save’s plugin list with the running game.", @"セーブが使用するプラグインと今回の起動内容を比較")][p.row];
        content.image = [UIImage systemImageNamed:@[@"list.number", @"arrow.triangle.merge", @"checkmark.shield"][p.row]];
        c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        break;
    case HubCompatibility:
        c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
#ifdef SKYRIM_IOS_CLASSIC_SKSE
        if (p.row == HubFeaturesRow) {
            content.text = T(@"MOD features", @"MODの機能");
            content.secondaryText = T(@"Open ECE presets or configure features detected in enabled MODs.", @"有効なMODで使える機能を設定します。ECEのプリセットもここで開けます。");
            content.image = [UIImage systemImageNamed:@"slider.horizontal.3"];
        }
#endif
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
        if (p.row == HubDllProbeRow) {
            content.text = T(@"DLL Compatibility", @"DLL互換性診断");
            content.secondaryText = T(@"Choose a DLL or MOD folder to test LE SKSE initialization in isolation.", @"LE用SKSEのDLLかMODフォルダを選び、専用環境でDLLの起動を確認します。");
            content.image = [UIImage systemImageNamed:@"doc.text.magnifyingglass"];
        }
#endif
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
        if (p.row == HubEceSetupRow) {
            content.text = T(@"Set up Enhanced Character Edit", @"Enhanced Character Editの初期設定");
            content.secondaryText = T(@"Prepare an ECE profile and choose a save to copy.", @"ECE用のプロファイルを準備して、コピーするセーブを選びます。");
            content.image = [UIImage systemImageNamed:@"person.crop.circle.badge.plus"];
        }
#endif
        break;
    case HubAdd:
        content.text = @[T(@"Add from MOD Inbox", @"MOD Inboxから追加"), T(@"Find on Nexus Mods", @"Nexus ModsでMODを探す"),
            T(@"Add BodySlide or FNIS output folder", @"BodySlide・FNISの出力フォルダを追加")][p.row];
        content.image = [UIImage systemImageNamed:@[@"tray.and.arrow.down", @"safari", @"folder.badge.plus"][p.row]];
        if (p.row == HubInbox) content.secondaryText = T(@"Copy an archive to the app’s MOD Inbox folder in Files.", @"「ファイル」アプリで圧縮ファイルをSkyrimIOSの「MOD Inbox」にコピーしてください。");
        c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        break;
    case HubTrialOptions:
    case HubFileOptions: {
        BOOL trials = p.section == HubTrialOptions;
        BOOL expanded = trials ? self.showsTrials : self.showsOptimization;
        content.text = trials ? T(@"Compatibility trials", @"互換性の試験機能") : T(@"Texture & mesh optimization", @"テクスチャとメッシュの最適化");
        content.secondaryText = trials ? T(@"SkyUI and optional runtime settings for this profile.", @"このプロファイルで使うSkyUIと試験機能を設定します。") :
            T(@"Choose how new textures are imported and build optimized meshes for this profile.", @"追加時のテクスチャ設定と、このプロファイルで使う最適化メッシュの作成");
        content.image = [UIImage systemImageNamed:trials ? @"switch.2" : @"square.3.layers.3d"];
        UIImageView *disclosure = [[UIImageView alloc] initWithImage:[UIImage systemImageNamed:expanded ? @"chevron.up" : @"chevron.down"]];
        disclosure.tintColor = UIColor.secondaryLabelColor;
        disclosure.isAccessibilityElement = NO;
        c.accessoryView = disclosure;
        c.accessibilityValue = expanded ? T(@"Expanded", @"展開中") : T(@"Collapsed", @"折りたたみ");
        break;
    }
    case HubTrials:
#ifdef SKYRIM_IOS_SKYUI_DENSITY
        if (p.row == HubSkyUIDensityRow) {
            content.text = T(@"SkyUI list layout", @"SkyUIの一覧表示");
            content.secondaryText = SkyUIDensityLabel(SkyUIDensityPreference(SelectedProfile()));
            c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
            break;
        }
#endif
#ifdef SKYRIM_IOS_CLASSIC_SKSE
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
        if (p.row == HubDllTrialRow) {
            content.text = T(@"LE DLL trial", @"LE用DLLの試験");
            content.secondaryText = T(@"Tries simple Papyrus functions in enabled mods after restart. Tap for this session’s results.",
                                       @"再起動後、有効なMODの単純なPapyrus関数を試します。タップすると今回の結果を確認できます。");
            UISwitch *toggle = [UISwitch new];
            toggle.on = [SelectedProfile()[@"scalarDllTrial"] isEqual:@YES];
            toggle.accessibilityLabel = content.text;
            toggle.accessibilityIdentifier = @"mod-le-dll-trial";
            [toggle addTarget:self action:@selector(dllTrialToggled:) forControlEvents:UIControlEventValueChanged];
            c.accessoryView = toggle;
            break;
        }
#endif
        if (p.row == HubSkyUITrialRow) {
            content.text = T(@"SkyUI 5.1 trial", @"SkyUI 5.1 の試験");
            content.secondaryText = SkyUIRequirementText(SkyUIRequirementsFor(EnabledPackageIds(SelectedProfile()))) ?:
                T(@"Enable SkyUI.esp in this profile, then restart.", @"このプロファイルでSkyUI.espを有効にし、アプリを起動し直してください。");
            UISwitch *toggle = [UISwitch new];
            toggle.on = SkyUITrialSelected(SelectedProfile());
            toggle.accessibilityLabel = content.text;
            toggle.accessibilityIdentifier = @"mod-skyui-trial";
            [toggle addTarget:self action:@selector(skyuiTrialToggled:) forControlEvents:UIControlEventValueChanged];
            c.accessoryView = toggle; c.selectionStyle = UITableViewCellSelectionStyleNone;
            break;
        }
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
        if (p.row == HubInventoryFitRow) {
            content.text = T(@"Fit menus to wide screens", @"横長画面にメニューを収める");
            BOOL supported = (pc_guest_mod_hooks_compiled() & PC_GUEST_MOD_HOOK_INVENTORY_FIT) != 0;
            content.secondaryText = supported
                ? T(@"Keeps the edges of inventory, magic and similar menus visible. Applies after restart.", @"持ち物や魔法などのメニューを上下が切れないように表示します。再起動後に反映します。")
                : T(@"Requires a compatible guest build.", @"対応するゲーム実行部分が必要です。");
            UISwitch *toggle = [UISwitch new];
            toggle.enabled = supported;
            toggle.on = ![SelectedProfile()[@"inventoryFit"] isEqual:@NO];
            toggle.accessibilityLabel = content.text;
            toggle.accessibilityIdentifier = @"mod-skyui-inventory-fit";
            [toggle addTarget:self action:@selector(inventoryFitToggled:) forControlEvents:UIControlEventValueChanged];
            c.accessoryView = toggle; c.selectionStyle = UITableViewCellSelectionStyleNone;
        }
#endif
        break;
    case HubOptimize:
        if (p.row == 0) {
            content.text = T(@"Optimize new MODs", @"追加するMODを最適化");
            UISwitch *toggle = [UISwitch new];
            toggle.on = ![NSUserDefaults.standardUserDefaults boolForKey:@"mods-optimize-off"];
            toggle.accessibilityLabel = content.text;
            [toggle addTarget:self action:@selector(optimizeToggled:) forControlEvents:UIControlEventValueChanged];
            c.accessoryView = toggle; c.selectionStyle = UITableViewCellSelectionStyleNone;
        } else {
            unsigned limit = TextureLimit();
            content.text = T(@"Texture size limit", @"テクスチャの上限");
            content.secondaryText = limit ? [NSString stringWithFormat:@"%u px", limit] : T(@"No limit", @"上限なし");
            c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        }
        break;
    case HubMesh:
        if (p.row == 0) {
            content.text = T(@"Optimize meshes", @"メッシュの最適化");
            content.secondaryText = MeshStatusText();
            c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        } else {
            content.text = T(@"Merge same-material shapes (experimental)", @"同じ材質の形をまとめる（試験）");
            content.secondaryText = T(@"Only with \"All\"", @"「すべて」のときだけ");
            UISwitch *toggle = [UISwitch new];
            toggle.on = MeshMergeForProfile(SelectedProfile());
            toggle.accessibilityLabel = content.text;
            [toggle addTarget:self action:@selector(meshMergeToggled:) forControlEvents:UIControlEventValueChanged];
            c.accessoryView = toggle; c.selectionStyle = UITableViewCellSelectionStyleNone;
        }
        break;
    case HubSafety: {
        content.text = T(@"Start without MODs next time", @"次回はMODなしで起動");
        UISwitch *toggle = [UISwitch new];
        toggle.on = [state[@"safeNext"] boolValue];
        toggle.accessibilityLabel = content.text;
        [toggle addTarget:self action:@selector(safeToggled:) forControlEvents:UIControlEventValueChanged];
        c.accessoryView = toggle; c.selectionStyle = UITableViewCellSelectionStyleNone;
        break;
    }
    case HubShare:
        content.text = p.row ? T(@"Load a MOD list", @"構成を読み込む") : T(@"Share this MOD list", @"この構成を書き出して共有");
        content.image = [UIImage systemImageNamed:p.row ? @"square.and.arrow.down" : @"square.and.arrow.up"];
        break;
    }
    c.contentConfiguration = content;
    return c;
}
- (void)rememberPackageOrderIncluding:(NSDictionary *)choice {
    NSMutableDictionary *profile = SelectedProfile();
    NSMutableSet *ids = [NSMutableSet setWithObject:choice[@"id"]];
    for (NSDictionary *configured in profile[@"packages"]) [ids addObject:configured[@"id"]];
    NSMutableArray *order = [NSMutableArray arrayWithCapacity:ids.count];
    for (NSDictionary *row in self.rows)
        if ([ids containsObject:row[@"id"]]) [order addObject:row];
    profile[@"packages"] = order;
}
- (void)toggled:(UISwitch *)toggle {
    if ((NSUInteger)toggle.tag >= self.rows.count) return;
    NSMutableDictionary *row = self.rows[toggle.tag];
    if (IsMeshPackage(self.packages[row[@"id"]])) {
        [self setMeshEnabled:toggle.on packageID:row[@"id"] profileID:SelectedProfile()[@"id"]];
        return;
    }
    row[@"on"] = @(toggle.on);
    [self rememberPackageOrderIncluding:row];
    /* Turning a package on also turns its plugins on in this profile. */
    if (toggle.on) {
        NSMutableArray *plugins = SelectedProfile()[@"plugins"];
        for (NSString *name in self.packages[row[@"id"]][@"plugins"]) {
            BOOL found = NO;
            for (NSMutableDictionary *r in plugins) if ([r[@"name"] caseInsensitiveCompare:name] == NSOrderedSame) { r[@"on"] = @YES; found = YES; }
            if (!found) [plugins addObject:[@{@"name":name, @"on":@YES} mutableCopy]];
        }
    }
    [self changed:nil];
    [self refreshProfileSummary];
}
- (void)meshChanged {
    if (self.showsOptimization)
        [self.tableView reloadSections:[NSIndexSet indexSetWithIndex:HubMesh] withRowAnimation:UITableViewRowAnimationNone];
}
- (void)meshMergeToggled:(UISwitch *)toggle {
    NSMutableDictionary *profile = SelectedProfile();
    id old = profile[@"meshoptMerge"];
    profile[@"meshoptMerge"] = @(toggle.on);
    if (SaveState()) return;
    profile[@"meshoptMerge"] = old;
    toggle.on = MeshMergeForProfile(profile);
    skyrim_mobile_show_notice(T(@"Could not save mesh settings.", @"メッシュの設定を保存できませんでした。"));
}
- (void)setMeshEnabled:(BOOL)enabled packageID:(NSString *)pid profileID:(NSString *)targetProfileID {
    if (!IsMeshPackage(LoadPackage(pid))) return;
    for (NSMutableDictionary *row in ProfileById(targetProfileID)[@"packages"]) {
        if (![row[@"id"] isEqual:pid]) continue;
        id previous = row[@"on"];
        row[@"on"] = @(enabled);
        if (!SaveState()) {
            row[@"on"] = previous;
            skyrim_mobile_show_notice(T(@"Could not save mesh settings.", @"メッシュの設定を保存できませんでした。"));
        } else {
            skyrim_mobile_show_notice(T(@"Saved. Applies after restart.", @"保存しました。次回起動から反映します。"));
        }
        [self reload];
        break;
    }
}
- (void)verifyMeshPackage:(NSString *)pid profileID:(NSString *)profileID {
    if (meshVerificationProfile || atomic_load(&meshPhase) == 1) return;
    NSDictionary *package = [MeshPackageForProfile(ProfileById(profileID), YES) copy];
    if (![package[@"id"] isEqual:pid]) return;
    NSArray<NSString *> *archives = nil;
    NSString *inputs = MeshInputs(&archives, NULL, NULL, NULL);
    if (MeshCheckInputs(package, inputs) != MeshSourceChanged) { [self meshChanged]; return; }
    int level = [package[@"meshoptLevel"] intValue];
    if ((level != 1 && level != 2) || ![package[@"files"] isKindOfClass:NSNumber.class] ||
        ![package[@"bytes"] isKindOfClass:NSNumber.class] || [package[@"files"] longLongValue] <= 0 ||
        [package[@"bytes"] longLongValue] <= 0) {
        skyrim_mobile_show_notice(T(@"This mesh package is incomplete. Rebuild it in Settings > MOD.",
                                    @"メッシュの作成データが不完全です。設定のMODから作り直してください。"));
        return;
    }
    meshVerificationProfile = profileID;
    MeshObserveLifecycle();
    atomic_store(&meshCancel, 0);
    atomic_store(&meshDone, 0);
    atomic_store(&meshTotal, [package[@"files"] unsignedLongValue]);
    BOOL previousIdleTimer = UIApplication.sharedApplication.idleTimerDisabled;
    UIApplication.sharedApplication.idleTimerDisabled = YES;
    meshFailure = nil;
    if (atomic_load(&meshPhase) == 3) atomic_store(&meshPhase, 0);
    NSString *dir = PackageDir(pid);
    NSString *data = [dir stringByAppendingPathComponent:@"Data"];
    NSString *manifest = [dir stringByAppendingPathComponent:@"package.json"];
    [self meshChanged];
    dispatch_async(MeshQueue(), ^{
        const char *paths[2] = {archives.firstObject.fileSystemRepresentation,
                                archives.count == 2 ? archives.lastObject.fileSystemRepresentation : NULL};
        SkyrimMeshPack job = {0};
        job.archives = paths;
        job.narchives = archives.count;
        job.out_dir = data.fileSystemRepresentation;
        job.nif_targets = MeshTargets(level, [package[@"meshoptMerge"] boolValue]);
        job.bto_targets = SKYRIM_MESHOPT_SHAPES;
        job.progress = MeshProgress;
        int verified = skyrim_meshpack_verify_existing(&job, [package[@"files"] unsignedLongLongValue],
                                                       [package[@"bytes"] unsignedLongLongValue]);
        dispatch_async(dispatch_get_main_queue(), ^{
            NSString *endInputs = MeshInputs(NULL, NULL, NULL, NULL);
            NSDictionary *current = MutableJSON([NSData dataWithContentsOfFile:manifest]);
            NSDictionary *updated = MeshRecordVerifiedInputs(package, current, inputs, endInputs, verified);
            NSDictionary *selected = MeshPackageForProfile(ProfileById(profileID), YES);
            int result;
            NSString *message;
            if (!endInputs || !current || verified < 0) {
                result = 2;
                message = T(@"Could not finish checking the meshes. You can try again.",
                            @"メッシュを最後まで確認できませんでした。もう一度確認できます。");
            } else if (![endInputs isEqual:inputs] || ![current isEqual:package] || ![selected[@"id"] isEqual:pid]) {
                result = 3;
                message = T(@"The inputs changed during verification. Check the meshes again.",
                            @"確認中に元データまたは設定が変わりました。メッシュをもう一度確認してください。");
            } else if (!verified) {
                result = 0;
                message = T(@"The saved meshes do not match the game files. Rebuild them in Settings > MOD.",
                            @"作成済みメッシュと現在のゲームファイルが一致しません。設定のMODから作り直してください。");
            } else if (!updated || !WriteJSON(updated, manifest)) {
                result = 2;
                message = T(@"Could not save mesh settings.", @"メッシュの設定を保存できませんでした。");
            } else {
                InvalidatePackages();
                result = 1;
                message = T(@"Meshes verified. Fully close and reopen the app to use them.",
                            @"作成済みメッシュを確認できました。アプリを完全終了して開き直すと使えます。");
            }
            meshVerificationProfile = nil;
            UIApplication.sharedApplication.idleTimerDisabled = previousIdleTimer;
            fprintf(stderr, "IOS_MESHOPT verify result=%d\n", result);
            [NSNotificationCenter.defaultCenter postNotificationName:@"SKMeshOptChanged" object:nil];
            skyrim_mobile_show_notice(message);
        });
    });
}
- (void)confirmMeshBuild:(int)level resume:(BOOL)resume profileID:(NSString *)targetProfileID {
    NSDictionary *saved = resume ? MeshState() : nil;
    BOOL merge = level >= 2 && (resume ? [saved[@"merge"] boolValue] : MeshMergeForProfile(ProfileById(targetProfileID)));
    NSArray<NSString *> *archives;
    enum MeshArchiveStatus dataStatus, baseStatus, updateStatus;
    NSString *inputs = MeshInputs(&archives, &dataStatus, &baseStatus, &updateStatus);
    if (!inputs) {
        MeshReportSources("build", dataStatus, baseStatus, updateStatus, MeshArchiveUnchecked);
        skyrim_mobile_show_notice(dataStatus == MeshArchiveMissing || baseStatus == MeshArchiveMissing
            ? T(@"The game's mesh archive (Skyrim - Meshes.bsa) was not found.", @"ゲームのメッシュ用アーカイブ（Skyrim - Meshes.bsa）が見つかりません。")
            : T(@"The game's mesh archives could not be read.", @"ゲームのメッシュ用アーカイブを読めませんでした。"));
        return;
    }
    NSString *reused = resume ? nil : ReusableMeshPackage(inputs, level, merge);
    __block uint64_t estimate = 0;
    __block NSData *estimatedGeneration = nil;
    NSString *message;
    if (reused) {
        message = T(@"A matching copy is ready to use in this profile.", @"同じ設定で作成済みのコピーをこのプロファイルで使えます。");
    } else if (resume) {
        message = T(@"Keep the app open and the screen on while the mesh build resumes.", @"再開した処理が終わるまで、アプリを開いて画面を点けたままにしてください。");
    } else {
        message = T(@"Checking the space required for these meshes…", @"必要な空き容量を計算中…");
    }
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:resume ? T(@"Continue", @"続きから再開") : (level >= 2 ? T(@"Build \"All\"", @"「すべて」を作成") : T(@"Build \"Standard\"", @"「標準」を作成"))
        message:message preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:T(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    UIAlertAction *start = [UIAlertAction actionWithTitle:T(@"Start", @"開始") style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
        (void)a;
        MeshObserveLifecycle();
        MeshStart(level, merge, resume, targetProfileID, inputs, estimatedGeneration, estimate);
    }];
    start.enabled = reused != nil || resume;
    [alert addAction:start];
    [self presentViewController:alert animated:YES completion:nil];
    if (start.enabled) return;
    __weak UIAlertController *weakAlert = alert;
    dispatch_async(MeshQueue(), ^{
        /* MeshInputs emits the base archive, optionally followed by Update.bsa. */
        const char *paths[2];
        SkyrimFileGeneration stamps[2];
        uint64_t bytes = 0;
        int error = EINVAL;
        if (archives.count && archives.count <= 2) {
            for (NSUInteger i = 0; i < archives.count; ++i) paths[i] = archives[i].fileSystemRepresentation;
            error = skyrim_meshpack_estimate_checked(paths, archives.count, stamps, &bytes);
        }
        NSData *generation = error ? nil : [NSData dataWithBytes:stamps length:archives.count * sizeof *stamps];
        dispatch_async(dispatch_get_main_queue(), ^{
            UIAlertController *visible = weakAlert;
            if (!visible || visible.isBeingDismissed) return;
            if (error) {
                visible.message = error == EAGAIN ? MeshEstimateChanged() :
                    T(@"The game's mesh archives could not be read.", @"ゲームのメッシュ用アーカイブを読めませんでした。");
                return;
            }
            estimate = bytes;
            estimatedGeneration = generation;
            NSString *space = [NSByteCountFormatter stringFromByteCount:(long long)MeshRequiredSpace(bytes, level)
                                                             countStyle:NSByteCountFormatterCountStyleFile];
            visible.message = [NSString stringWithFormat:T(@"This reads your game's meshes and writes an optimized copy inside the app (about %@ of space, a few minutes). Keep the app open and the screen on. Your original files are not changed. It applies after you fully close and reopen the app.",
                @"お使いのゲームのメッシュを読み、アプリの中に最適化したコピーを作ります（空き容量 約%@、数分）。アプリを開いたまま、画面を点けたままにしてください。元のファイルは変更しません。アプリを完全終了して開き直すと反映されます。"), space];
            start.enabled = YES;
        });
    });
}
- (void)chooseMesh:(NSIndexPath *)p {
    if (meshVerificationProfile) {
        skyrim_mobile_show_notice(T(@"Checking existing meshes…", @"作成済みメッシュを確認中…"));
        return;
    }
    NSDictionary *profile = SelectedProfile();
    NSString *profileID = [profile[@"id"] copy];
    int phase = atomic_load(&meshPhase);
    NSDictionary *st = MeshState();
    BOOL ownWork = MeshCanResume(st) && [st[@"profile"] isEqual:profileID];
    BOOL otherWork = MeshHasWorkForAnotherProfile(st, profileID);
    NSString *message = otherWork ? T(@"A mesh build belongs to another profile. Open that profile to manage it.",
        @"別のプロファイルにメッシュの作成作業があります。そのプロファイルで操作してください。") : MeshStatusText();
    UIAlertController *sheet = [UIAlertController alertControllerWithTitle:T(@"Optimize meshes", @"メッシュの最適化")
        message:message preferredStyle:UIAlertControllerStyleActionSheet];
    if (phase == 1) {
        if (!otherWork)
            [sheet addAction:[UIAlertAction actionWithTitle:T(@"Pause", @"一時停止") style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { (void)a; atomic_store(&meshCancel, 1); }]];
    } else {
        if (ownWork) {
            int level = [st[@"level"] intValue];
            [sheet addAction:[UIAlertAction actionWithTitle:T(@"Continue", @"続きから再開") style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
                (void)a; [self confirmMeshBuild:level resume:YES profileID:profileID];
            }]];
            [sheet addAction:[UIAlertAction actionWithTitle:T(@"Discard unfinished mesh build", @"未完了のメッシュ作成を破棄") style:UIAlertActionStyleDestructive handler:^(UIAlertAction *a) {
                (void)a;
                NSDictionary *pending = MeshState();
                NSString *staging = MeshStagingPath(pending);
                if (atomic_load(&meshPhase) == 1 || !staging || ![pending[@"profile"] isEqual:profileID]) return;
                if (skyrim_remove_tree(staging.fileSystemRepresentation)) {
                    skyrim_mobile_show_notice(T(@"Could not clear the previous mesh build.", @"前回のメッシュの作業フォルダを削除できませんでした。"));
                    return;
                }
                MeshSetState(nil);
                atomic_store(&meshPhase, 0);
                [self meshChanged];
            }]];
        }
        if (!otherWork) {
            NSDictionary *enabled = MeshPackageForProfile(profile, YES);
            if (enabled && MeshCheckInputs(enabled, MeshInputs(NULL, NULL, NULL, NULL)) == MeshSourceChanged)
                [sheet addAction:[UIAlertAction actionWithTitle:T(@"Verify existing meshes", @"作成済みメッシュを確認")
                    style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
                        (void)a; [self verifyMeshPackage:enabled[@"id"] profileID:profileID];
                    }]];
            [sheet addAction:[UIAlertAction actionWithTitle:T(@"Standard — moving bodies and distant objects (about 1.3 GB)", @"標準 — 動く体と遠景の物（約1.3GB）") style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
                (void)a; [self confirmMeshBuild:1 resume:NO profileID:profileID];
            }]];
            [sheet addAction:[UIAlertAction actionWithTitle:T(@"All — also buildings and objects (about 2.6 GB)", @"すべて — 建物や物も（約2.6GB）") style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
                (void)a; [self confirmMeshBuild:2 resume:NO profileID:profileID];
            }]];
        }
        NSDictionary *installed = MeshPackageForProfile(profile, NO);
        if (installed && !MeshPackageForProfile(profile, YES)) {
            [sheet addAction:[UIAlertAction actionWithTitle:T(@"Enable in this profile", @"このプロファイルでオン") style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
                (void)a; [self setMeshEnabled:YES packageID:installed[@"id"] profileID:profileID];
            }]];
        }
        if (installed) {
            [sheet addAction:[UIAlertAction actionWithTitle:T(@"Remove from this profile", @"このプロファイルから外す") style:UIAlertActionStyleDestructive handler:^(UIAlertAction *a) {
                (void)a;
                if (atomic_load(&meshPhase) == 1) return;
                NSDictionary *target = ProfileById(profileID);
                NSSet<NSString *> *retired = MeshProfilePackageIDs(target);
                if (!MeshCommitProfiles(retired, nil, profileID)) {
                    skyrim_mobile_show_notice(T(@"Could not save mesh settings.", @"メッシュの設定を保存できませんでした。"));
                    return;
                }
                BOOL removed = MeshRetirePackages(retired);
                [NSNotificationCenter.defaultCenter postNotificationName:@"SKModsChanged" object:nil];
                skyrim_mobile_show_notice(removed
                    ? T(@"Turned off. Fully close and reopen the app to apply.", @"オフにしました。アプリを完全終了して開き直すと反映されます。")
                    : T(@"Could not delete the MOD.", @"MODを削除できませんでした。"));
            }]];
        }
    }
    [sheet addAction:[UIAlertAction actionWithTitle:T(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    sheet.popoverPresentationController.sourceView = [self.tableView cellForRowAtIndexPath:p];
    [self presentViewController:sheet animated:YES completion:nil];
}
- (void)optimizeToggled:(UISwitch *)toggle { [NSUserDefaults.standardUserDefaults setBool:!toggle.on forKey:@"mods-optimize-off"]; }
- (void)chooseLimit:(NSIndexPath *)p {
    UIAlertController *sheet = [UIAlertController alertControllerWithTitle:T(@"Texture size limit", @"テクスチャの上限")
        message:T(@"Lower is lighter and more stable; 2048 is a good balance on iPhone.", @"小さいほど軽く安定します。iPhoneでは2048がおすすめです。") preferredStyle:UIAlertControllerStyleActionSheet];
    for (NSNumber *v in @[@1024, @2048, @4096, @0])
        [sheet addAction:[UIAlertAction actionWithTitle:v.unsignedIntValue ? [NSString stringWithFormat:@"%@ px", v] : T(@"No limit", @"上限なし")
            style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
            (void)a; [NSUserDefaults.standardUserDefaults setObject:v forKey:@"mods-texture-max"]; [self.tableView reloadData];
        }]];
    [sheet addAction:[UIAlertAction actionWithTitle:T(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    sheet.popoverPresentationController.sourceView = [self.tableView cellForRowAtIndexPath:p];
    [self presentViewController:sheet animated:YES completion:nil];
}
- (void)safeToggled:(UISwitch *)toggle {
    state[@"safeNext"] = @(toggle.on);
    [self changed:nil];
    [self refreshProfileSummary];
}
#ifdef SKYRIM_IOS_CLASSIC_SKSE
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
- (void)dllTrialToggled:(UISwitch *)toggle {
    skyrim_mobile_show_notice(SaveProfileToggle(toggle, @"scalarDllTrial")
        ? T(@"Restart the app to apply the DLL setting.", @"DLLの設定はアプリの再起動後に反映されます。")
        : T(@"Could not save the DLL setting.", @"DLLの設定を保存できませんでした。"));
}
#endif
- (void)skyuiTrialToggled:(UISwitch *)toggle {
    if (!SaveProfileToggle(toggle, @"skyuiTrial")) {
        skyrim_mobile_show_notice(T(@"Could not save the SkyUI trial setting.", @"SkyUI試験の設定を保存できませんでした。"));
        return;
    }
    [self.tableView reloadData];
    skyrim_mobile_show_notice(T(@"SkyUI trial setting saved for the next launch.", @"SkyUI試験の設定を保存しました。次回起動から反映します。"));
}
#ifdef SKYRIM_IOS_SKYUI_DENSITY
- (void)chooseSkyUIDensity {
    NSMutableDictionary *profile = SelectedProfile();
    UIAlertController *sheet = [UIAlertController alertControllerWithTitle:T(@"SkyUI list layout", @"SkyUIの一覧表示")
        message:T(@"Applies to inventory and magic after restarting this profile.",
                  @"このプロファイルを再起動すると、持ち物と魔法の一覧に反映されます。")
        preferredStyle:UIAlertControllerStyleAlert];
    for (enum SkyrimSkyUIDensity mode = SKYUI_STANDARD; mode <= SKYUI_LARGE_TEXT; ++mode) {
        [sheet addAction:[UIAlertAction actionWithTitle:SkyUIDensityLabel(mode) style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
            (void)action;
            id previous = profile[@"skyuiDensity"];
            profile[@"skyuiDensity"] = mode == SKYUI_STANDARD ? nil : @(mode);
            if (SaveState()) [self.tableView reloadData];
            else {
                profile[@"skyuiDensity"] = previous;
                skyrim_mobile_show_notice(T(@"Could not save the menu fit setting.", @"メニューの表示設定を保存できませんでした。"));
            }
        }]];
    }
    [sheet addAction:[UIAlertAction actionWithTitle:T(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [self presentViewController:sheet animated:YES completion:nil];
}
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
- (void)inventoryFitToggled:(UISwitch *)toggle {
    if (SaveProfileToggle(toggle, @"inventoryFit"))
        skyrim_mobile_show_notice(T(@"Menu fit setting saved for the next launch.", @"メニューの表示設定を保存しました。次回起動から反映します。"));
    else
        skyrim_mobile_show_notice(T(@"Could not save the menu fit setting.", @"メニューの表示設定を保存できませんでした。"));
}
#endif
#endif
- (BOOL)tableView:(UITableView *)t canEditRowAtIndexPath:(NSIndexPath *)p {
    (void)t;
    return p.section == HubMods && p.row < (NSInteger)self.rows.count &&
        !IsMeshPackage(self.packages[self.rows[p.row][@"id"]]);
}
- (BOOL)tableView:(UITableView *)t canMoveRowAtIndexPath:(NSIndexPath *)p {
    return self.rows.count > 1 && [self tableView:t canEditRowAtIndexPath:p];
}
- (NSIndexPath *)tableView:(UITableView *)t targetIndexPathForMoveFromRowAtIndexPath:(NSIndexPath *)from toProposedIndexPath:(NSIndexPath *)to {
    (void)t; (void)from;
    NSInteger firstOrdinary = 0;
    for (NSDictionary *row in self.rows) {
        if (!IsMeshPackage(self.packages[row[@"id"]])) break;
        ++firstOrdinary;
    }
    NSInteger destination = to.section == HubMods ? to.row : to.section < HubMods ? 0 : (NSInteger)self.rows.count - 1;
    return [NSIndexPath indexPathForRow:MAX(firstOrdinary, destination) inSection:HubMods];
}
- (UITableViewCellEditingStyle)tableView:(UITableView *)t editingStyleForRowAtIndexPath:(NSIndexPath *)p {
    (void)t; (void)p; return self.editing ? UITableViewCellEditingStyleNone : UITableViewCellEditingStyleDelete;
}
- (BOOL)tableView:(UITableView *)t shouldIndentWhileEditingRowAtIndexPath:(NSIndexPath *)p { (void)t; (void)p; return NO; }
- (void)tableView:(UITableView *)t moveRowAtIndexPath:(NSIndexPath *)from toIndexPath:(NSIndexPath *)to {
    NSMutableDictionary *row = self.rows[from.row];
    [self.rows removeObjectAtIndex:from.row]; [self.rows insertObject:row atIndex:to.row];
    [self rememberPackageOrderIncluding:row];
    [self changed:nil];
    dispatch_async(dispatch_get_main_queue(), ^{ [t reloadData]; });
}
- (void)tableView:(UITableView *)t commitEditingStyle:(UITableViewCellEditingStyle)style forRowAtIndexPath:(NSIndexPath *)p {
    if (style != UITableViewCellEditingStyleDelete) return;
    NSDictionary *row = self.rows[p.row];
    NSString *name = self.packages[row[@"id"]][@"name"] ?: @"?";
    UIAlertController *c = [UIAlertController alertControllerWithTitle:[NSString stringWithFormat:T(@"Delete %@?", @"%@ を削除しますか？"), name]
        message:T(@"The MOD is removed from every profile. Saves that use it may need it again.", @"すべてのプロファイルから外れます。このMODを使ったセーブは、また必要になる場合があります。")
        preferredStyle:UIAlertControllerStyleAlert];
    [c addAction:[UIAlertAction actionWithTitle:T(@"Cancel", @"キャンセル") style:UIAlertActionStyleCancel handler:nil]];
    [c addAction:[UIAlertAction actionWithTitle:T(@"Delete", @"削除") style:UIAlertActionStyleDestructive handler:^(UIAlertAction *a) {
        (void)a;
        NSString *pid = row[@"id"];
        /* The running view is a clone, so deleting the package now is safe. */
        int removedTree = skyrim_remove_tree(PackageDir(pid).fileSystemRepresentation);
        InvalidatePackages();
        if (removedTree) {
            skyrim_mobile_show_notice(T(@"Could not delete the MOD.", @"MODを削除できませんでした。"));
            return;
        }
        NSMutableSet *removed = [NSMutableSet set];
        for (NSString *plugin in self.packages[pid][@"plugins"]) [removed addObject:plugin.lowercaseString];
        for (NSMutableDictionary *profile in Profiles()) {
            NSMutableArray *keep = [NSMutableArray array];
            NSMutableSet *noProvider = [removed mutableCopy];
            BOOL hadPackage = NO;
            for (NSDictionary *r in profile[@"packages"]) {
                if ([r[@"id"] isEqual:pid]) { hadPackage = YES; continue; }
                [keep addObject:r];
                if ([r[@"on"] boolValue])
                    for (NSString *plugin in LoadPackage(r[@"id"])[@"plugins"]) [noProvider removeObject:plugin.lowercaseString];
            }
            profile[@"packages"] = keep;
            if (hadPackage) for (NSMutableDictionary *choice in profile[@"plugins"])
                if ([noProvider containsObject:[choice[@"name"] lowercaseString]]) choice[@"on"] = @NO;
        }
        [self changed:[NSString stringWithFormat:T(@"Deleted %@.", @"%@ を削除しました。"), name]];
        [self reload];
    }]];
    [self presentViewController:c animated:YES completion:nil];
}
- (void)pick:(NSArray<UTType *> *)types generated:(BOOL)generated {
    self.pickingGenerated = generated;
    BOOL copyFile = ![types containsObject:UTTypeFolder];
    UIDocumentPickerViewController *picker = [[UIDocumentPickerViewController alloc]
        initForOpeningContentTypes:types asCopy:copyFile];
    picker.delegate = self;
    // Single selection avoids the extra confirmation used for marking several files.
    picker.allowsMultipleSelection = NO;
    [self presentViewController:picker animated:YES completion:nil];
}
- (void)documentPicker:(UIDocumentPickerViewController *)picker didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
    (void)picker;
    if (!urls.count) {
        Notice(T(@"Files did not provide the selected item. Try MOD Inbox.",
                 @"選んだファイルを受け取れませんでした。MOD Inboxから追加してください。"));
        return;
    }
    for (NSURL *url in urls) ImportURL(url, YES, self.pickingGenerated);
}
- (void)share:(NSURL *)file from:(NSIndexPath *)p {
    if (!file) return;
    UIActivityViewController *share = [[UIActivityViewController alloc] initWithActivityItems:@[file] applicationActivities:nil];
    share.popoverPresentationController.sourceView = [self.tableView cellForRowAtIndexPath:p];
    [self presentViewController:share animated:YES completion:nil];
}
- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)p {
    [t deselectRowAtIndexPath:p animated:YES];
    switch (p.section) {
    case HubTrialOptions:
    case HubFileOptions: {
        BOOL trials = p.section == HubTrialOptions;
        if (trials) self.showsTrials = !self.showsTrials;
        else self.showsOptimization = !self.showsOptimization;
        NSRange sections = trials ? NSMakeRange(HubTrialOptions, HubTrials - HubTrialOptions + 1) :
            NSMakeRange(HubFileOptions, HubMesh - HubFileOptions + 1);
        [t reloadSections:[NSIndexSet indexSetWithIndexesInRange:sections] withRowAnimation:UITableViewRowAnimationNone];
        UIAccessibilityPostNotification(UIAccessibilityLayoutChangedNotification, [t cellForRowAtIndexPath:p]);
        break;
    }
    case HubProfile:
        if (p.row == HubSelectProfile)
            [self.navigationController pushViewController:[[SKProfiles alloc] initWithStyle:UITableViewStyleInsetGrouped] animated:YES];
        else if (p.row == HubFolder) [self pick:@[UTTypeFolder] generated:NO];
        else {
            NSMutableArray *types = [NSMutableArray arrayWithObject:UTTypeZIP];
            for (NSString *ext in @[@"7z", @"rar", @"jslot", @"slot"]) {
                UTType *type = [UTType typeWithFilenameExtension:ext];
                if (type) [types addObject:type];
            }
            [self pick:types generated:NO];
        }
        break;
    case HubMods: {
        if (!self.rows.count) break;
        NSDictionary *pkg = self.packages[self.rows[p.row][@"id"]];
        SKListController *detail = [[SKListController alloc] initWithStyle:UITableViewStyleInsetGrouped];
        NSMutableArray *lines = [NSMutableArray arrayWithObject:[NSString stringWithFormat:T(@"File: %@", @"元のファイル：%@"), pkg[@"archive"] ?: @"?"]];
        if ([pkg[@"plugins"] count]) [lines addObject:[NSString stringWithFormat:T(@"Plugins: %@", @"プラグイン：%@"), [pkg[@"plugins"] componentsJoinedByString:@", "]]];
        NSDictionary *analysis = CurrentFileReport(pkg);
        BOOL needsCheck = !analysis && ValidId(pkg[@"id"]) && !IsMeshPackage(pkg) && !IsEnbPresetPackage(pkg);
        NSUInteger reportRow = lines.count;
        if (needsCheck)
            [lines addObject:T(@"Checking the installed files…", @"導入済みのファイルを検査中…")];
        else
            [lines addObjectsFromArray:ReportLines(pkg, analysis)];
        if (pkg[@"generatedFor"]) {
            NSDictionary *profile = SelectedProfile();
            NSString *warning = GeneratedOutputWarning(pkg, GeneratedInputFingerprint(profile, EnabledPackageIds(profile)));
            [lines addObject:warning ?: T(@"Added as generated output for this MOD setup.",
                                         @"このMOD構成の生成済み出力として追加されました。")];
        }
#ifdef SKYRIM_IOS_CLASSIC_SKSE
        for (NSString *plugin in pkg[@"plugins"])
            if ([plugin caseInsensitiveCompare:@"XPMSE.esp"] == NSOrderedSame) {
                NSDictionary *profile = SelectedProfile();
                [lines addObjectsFromArray:XpmseRequirementLines(EnabledPackageIds(profile), EffectivePlugins(profile))];
                break;
            }
#endif
        detail.lines = lines; detail.title = pkg[@"name"];
        if ([pkg[@"plugins"] count]) detail.footer=T(@"The file check describes this package. Open Plugin order to see which plugins loaded and which masters are missing.", @"ファイル検査はこのパッケージが対象です。実際に読み込まれたプラグインと不足している必須ファイルは「プラグインの並び」で確認できます。");
#ifdef SKYRIM_IOS_ENB
        if (IsEnbPresetPackage(pkg) && ValidId(pkg[@"id"])) {
            NSString *packageId = pkg[@"id"], *profileId = SelectedProfile()[@"id"];
            __weak SKListController *weakDetail = detail;
            void (^showSelection)(void) = ^{
                SKListController *screen = weakDetail;
                NSString *file = SelectedEnbColorFile(packageId, profileId);
                screen.footer = file
                    ? [NSString stringWithFormat:T(@"%@ is selected for this profile.", @"このプロファイルでは %@ を選択中です。"), file]
                    : T(@"No color table selected from this preset.", @"このプリセットの色調テーブルは選択されていません。");
                if (screen.isViewLoaded) [screen.tableView reloadData];
            };
            showSelection();
            detail.navigationItem.rightBarButtonItem = EnbColorButton(packageId, profileId, showSelection);
        }
#endif
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
        if (ValidId(pkg[@"id"]) && !IsEnbPresetPackage(pkg)) detail.callsPackage = pkg[@"id"];
#endif
#if defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI)
        BOOL raceMenuAvailable = RaceMenuSliderAvailable();
#if defined(SKYRIM_IOS_ECE_PRESET_EDIT) && (defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_TEST_RACEMENU_UI))
        if (EceTrialProfile(SelectedProfile())) {
            detail.raceMenuStockCopy = YES;
            raceMenuAvailable = (pc_guest_mod_hooks_compiled() & PC_GUEST_MOD_HOOK_ECE_NOSE_COMMIT) != 0;
        }
#endif
        if (raceMenuAvailable) {
            detail.raceMenuFiles = RaceMenuPresetFiles(pkg);
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
            if (detail.raceMenuStockCopy && detail.raceMenuFiles.count) {
                detail.footer = T(@"Copies the 18 standard face sliders to a new ECE slot. You can then confirm the change in character creation. Head parts, tint, sculpting and custom shapes are excluded.",
                                  @"顔の標準スライダー18項目を新しいECEスロットにコピーします。キャラクター作成画面で確認してから反映します。頭部パーツ・色・頂点編集・独自の変形は対象外です。");
            }
#endif
            detail.raceMenuPackage = pkg[@"id"];
            detail.raceMenuProfile = SelectedProfile()[@"id"];
        }
#endif
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
        [detail updateDllCheckForPackage:pkg[@"id"] report:analysis];
#endif
        [self.navigationController pushViewController:detail animated:YES];
        if (needsCheck) {
            __weak SKListController *weakDetail = detail;
            UpdateInstalledFileReport(pkg[@"id"], ^(NSDictionary *result) {
                SKListController *screen = weakDetail;
                if (!screen) return;
                NSArray *findings = result ? ReportLines(pkg, result) :
                    @[T(@"Could not read the installed files. Reopen this MOD to try again.",
                        @"導入済みのファイルを読み取れませんでした。このMODの詳細を開き直すと再試行します。")];
                NSMutableArray *updated = [screen.lines mutableCopy];
                [updated replaceObjectsInRange:NSMakeRange(reportRow, 1) withObjectsFromArray:findings];
                screen.lines = updated;
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
                [screen updateDllCheckForPackage:pkg[@"id"] report:result];
#endif
                [screen.tableView reloadData];
            });
        }
        break;
    }
    case HubAdd:
        if (p.row == HubNexus) [self.navigationController pushViewController:skyrim_mods_browser_controller() animated:YES];
        else if (p.row == HubGenerated) [self pick:@[UTTypeFolder] generated:YES];
        else if (ModInboxURL()) [self.navigationController pushViewController:[[SKModInbox alloc]
            initWithStyle:UITableViewStyleInsetGrouped] animated:YES];
        else Notice(T(@"Could not create MOD Inbox.", @"MOD Inboxを作成できませんでした。"));
        break;
    case HubCompatibility:
#ifdef SKYRIM_IOS_CLASSIC_SKSE
        if (p.row == HubFeaturesRow)
            [self.navigationController pushViewController:[[SKFeatures alloc] initWithStyle:UITableViewStyleInsetGrouped] animated:YES];
#endif
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
        if (p.row == HubDllProbeRow)
            [self.navigationController pushViewController:skyrim_mod_dll_probe_controller(SKCurrentUILanguage(), nil) animated:YES];
#endif
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
        if (p.row == HubEceSetupRow) [self openEceSetup];
#endif
        break;
    case HubTrials:
#ifdef SKYRIM_IOS_SKYUI_DENSITY
        if (p.row == HubSkyUIDensityRow) [self chooseSkyUIDensity];
#endif
#if defined(SKYRIM_IOS_CLASSIC_SKSE) && defined(SKYRIM_IOS_CLASSIC_PAPYRUSUTIL)
        if (p.row == HubDllTrialRow) {
            SKListController *results = [[SKListController alloc] initWithStyle:UITableViewStyleInsetGrouped];
            results.title = T(@"LE DLL trial", @"LE用DLLの試験");
            results.lines = SKDllTrialResults();
            results.footer = [NSString stringWithFormat:T(@"Running profile · %@. Up to four DLLs with matching loose scripts can participate. Registration alone does not confirm that a mod works.",
                @"起動中のプロファイル · %@。対応するスクリプトが同じMOD内に展開されたDLLを最大4個試します。関数の登録だけではMODの動作を確認できません。"), ProfileName(RunningProfile())];
            [self.navigationController pushViewController:results animated:YES];
        }
#endif
        break;
    case HubTools:
        if (p.row == HubOrderRow) [self.navigationController pushViewController:skyrim_mobile_plugin_controller() animated:YES];
        else if (p.row == HubConflictRow) [self.navigationController pushViewController:[[SKConflicts alloc] initWithStyle:UITableViewStyleInsetGrouped] animated:YES];
        else if (p.row == HubSavesRow) [self.navigationController pushViewController:[[SKSaves alloc] initWithStyle:UITableViewStyleInsetGrouped] animated:YES];
        break;
    case HubOptimize:
        if (p.row == 1) [self chooseLimit:p];
        break;
    case HubMesh:
        if (p.row == 0) [self chooseMesh:p];
        break;
    case HubShare:
        if (p.row) [self pick:@[UTTypeJSON] generated:NO];
        else [self share:ExportModList(SelectedProfile()) from:p];
        break;
    }
}
@end

#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
UIViewController *skyrim_mod_ece_setup_controller(void) {
    EnsureState();
    SKModHub *hub=[[SKModHub alloc] initWithStyle:UITableViewStyleInsetGrouped];
    hub.openEceSetupOnAppearance=YES;
    return hub;
}
#endif

UIViewController *skyrim_mods_hub_controller(void) {
    EnsureState();
    return [[SKModHub alloc] initWithStyle:UITableViewStyleInsetGrouped];
}

UIViewController *skyrim_mods_hub_controller_focusing(NSString *rowIdentifier) {
    SKModHub *hub = (SKModHub *)skyrim_mods_hub_controller();
    if (!rowIdentifier.length) return hub;
    for (NSInteger section = 0; section < HubCount; ++section) {
        NSUInteger row = [HubIdentifiers(section) indexOfObject:rowIdentifier];
        if (row == NSNotFound) continue;
        hub.showsTrials = section == HubTrials;
        hub.showsOptimization = section == HubOptimize || section == HubMesh;
        hub.initialFocus = [NSIndexPath indexPathForRow:(NSInteger)row inSection:section];
        break;
    }
    return hub;
}
